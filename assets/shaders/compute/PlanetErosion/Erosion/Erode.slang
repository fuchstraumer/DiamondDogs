implementing ErosionPatch;

// Unconditionally stable local-implicit stream power incision (Braun & Willett 2013 form for n=1,
// lagged S^(n-1) for general n) with optional Yuan 2019 deposition factor DepositionG.
// Strips SedimentH first, then erodes BedrockH and accumulates WearH.
[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionStreamPowerCS(uint3 tid : SV_DispatchThreadID)
{
    const uint x = tid.x;
    const uint y = tid.y;

    if (x >= Uniforms.Width || y >= Uniforms.Height)
    {
        return;
    }

    const uint idx = CellIndex(x, y, Uniforms.Width);
    float bed = BedrockSrcIn[idx];
    float sed = SedimentSrcIn[idx];
    float wear = WearHRW[idx];
    const float ice = IceHIn[idx];
    const int recv = ReceiverIn[idx];

    if (recv >= 0 && !IsOceanCell(OceanBaseIn[idx]) && !IsBorderCell(x, y, Uniforms.Width, Uniforms.Height))
    {
        const uint rx = uint(recv) % Uniforms.Width;
        const uint ry = uint(recv) / Uniforms.Width;
        const int dxCell = abs(int(rx) - int(x));
        const int dyCell = abs(int(ry) - int(y));
        const float distM = ((dxCell + dyCell) == 2) ? (Uniforms.DxM * k_Sqrt2) : Uniforms.DxM;

        const float hSelf = bed + sed + ice;
        const float hRecv = BedrockSrcIn[uint(recv)] + SedimentSrcIn[uint(recv)] + IceHIn[uint(recv)];
        const float drop = hSelf - hRecv;

        if (drop > 0.0)
        {
            const float area = max(DrainAreaIn[idx], Uniforms.CellAreaM2);
            const float kEff = RockPropsIn[idx].x;
            // Sediment erodes 2x faster than exposed bedrock when present
            const float kUse = (sed > 0.01) ? (kEff * 2.0) : kEff;
            const float slope = drop / distM;
            const float slopePow = (abs(Uniforms.StreamN - 1.0) < 1.0e-4) ? 1.0 : pow(max(slope, 1.0e-6), Uniforms.StreamN - 1.0);
            const float alpha = kUse * pow(area, Uniforms.StreamM) * slopePow / distM;

            // Optional Yuan 2019 deposition damping (1 / (1 + G))
            const float depScale = 1.0 / (1.0 + max(Uniforms.DepositionG, 0.0));
            const float stepFactor = (alpha * Uniforms.DtYr * depScale) / (1.0 + (alpha * Uniforms.DtYr * depScale));
            const float dh = drop * stepFactor;

            const float sedCut = min(sed, dh);
            sed -= sedCut;
            const float bedCut = dh - sedCut;
            bed -= bedCut;
            wear += bedCut;
        }
    }

    BedrockDstRW[idx] = bed;
    SedimentDstRW[idx] = sed;
    WearHRW[idx] = wear;
    TotalHRW[idx] = bed + sed + ice;
}

// Explicit 2D hillslope diffusion (CFL-clamped) using per-layer diffusivity from RockProps.y.
// Diffusion lowers convex crests (stripping sediment first, then bedrock) and fills concave hollows (into sediment).
[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionDiffuseCS(uint3 tid : SV_DispatchThreadID)
{
    const uint x = tid.x;
    const uint y = tid.y;

    if (x >= Uniforms.Width || y >= Uniforms.Height)
    {
        return;
    }

    const uint idx = CellIndex(x, y, Uniforms.Width);
    float bed = BedrockSrcIn[idx];
    float sed = SedimentSrcIn[idx];
    float wear = WearHRW[idx];
    const float ice = IceHIn[idx];

    if (!IsOceanCell(OceanBaseIn[idx]) && !IsBorderCell(x, y, Uniforms.Width, Uniforms.Height))
    {
        const float hC = TotalHIn[idx];
        const float hL = TotalHIn[CellIndex(x - 1u, y, Uniforms.Width)];
        const float hR = TotalHIn[CellIndex(x + 1u, y, Uniforms.Width)];
        const float hD = TotalHIn[CellIndex(x, y - 1u, Uniforms.Width)];
        const float hU = TotalHIn[CellIndex(x, y + 1u, Uniforms.Width)];

        const float dEff = RockPropsIn[idx].y;
        const float cfl = min(dEff * Uniforms.DtYr * Uniforms.InvDxM * Uniforms.InvDxM, 0.20);
        const float dh = cfl * ((hL + hR + hD + hU) - (4.0 * hC));

        if (dh >= 0.0)
        {
            sed += dh;
        }
        else
        {
            const float loss = -dh;
            const float sedLoss = min(sed, loss);
            sed -= sedLoss;
            const float bedLoss = loss - sedLoss;
            bed -= bedLoss;
            wear += bedLoss;
        }
    }

    BedrockDstRW[idx] = bed;
    SedimentDstRW[idx] = sed;
    WearHRW[idx] = wear;
    TotalHRW[idx] = bed + sed + ice;
}
