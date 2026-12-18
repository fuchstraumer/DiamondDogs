implementing ErosionPatch;

// 16x16 LDS tile Jacobi-implicit Braun & Willett (2013) stream power solver over MFD/D8 weights.
// Solves h_i = (h0_i + sum_k c_ik * h_k) / (1 + sum_k c_ik) where h0_i is the pre-incision TotalHIn.
// Running StreamLdsIters inner iterations per dispatch lets knickpoints retreat across the tile in one pass.
groupshared float s_SpA[324];
groupshared float s_SpB[324];
groupshared float s_SpH0[324];
groupshared float s_SpRate[324];
groupshared uint2 s_SpMfd[324];

[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionStreamPowerTileCS(uint3 group_id : SV_GroupID, uint3 local_tid : SV_GroupThreadID, uint linear_id : SV_GroupIndex)
{
    const int baseX = int(group_id.x) * 16 - 1;
    const int baseY = int(group_id.y) * 16 - 1;
    const int w = int(Uniforms.Width);
    const int h = int(Uniforms.Height);
    const float depScale = 1.0 / (1.0 + max(Uniforms.DepositionG, 0.0));

    for (uint slot = linear_id; slot < 324u; slot += 256u)
    {
        const int lx = int(slot % 18u);
        const int ly = int(slot / 18u);
        const int gx = baseX + lx;
        const int gy = baseY + ly;

        if (gx < 0 || gy < 0 || gx >= w || gy >= h)
        {
            s_SpA[slot] = 0.0;
            s_SpB[slot] = 0.0;
            s_SpH0[slot] = 0.0;
            s_SpRate[slot] = 0.0;
            s_SpMfd[slot] = uint2(0u, 0u);
        }
        else
        {
            const uint idx = CellIndex(uint(gx), uint(gy), Uniforms.Width);
            const float h0 = TotalHIn[idx];
            const float hCur = ScalarSrcIn[idx];
            const bool fixedCell = IsOceanCell(OceanBaseIn[idx]) || IsBorderCell(uint(gx), uint(gy), Uniforms.Width, Uniforms.Height);
            float rate = 0.0;

            if (!fixedCell)
            {
                const float area = max(DrainAreaIn[idx], Uniforms.CellAreaM2);
                const float kEff = RockPropsIn[idx].x;
                const float kUse = (SedimentSrcIn[idx] > 0.01) ? (kEff * 2.0) : kEff;
                rate = kUse * pow(area, Uniforms.StreamM) * Uniforms.DtYr * Uniforms.InvDxM * depScale;
            }

            s_SpA[slot] = hCur;
            s_SpB[slot] = hCur;
            s_SpH0[slot] = h0;
            s_SpRate[slot] = rate;
            s_SpMfd[slot] = fixedCell ? uint2(0u, 0u) : MfdWeightsIn[idx];
        }
    }

    GroupMemoryBarrierWithGroupSync();

    const uint lx = local_tid.x + 1u;
    const uint ly = local_tid.y + 1u;
    const uint selfSlot = (ly * 18u) + lx;
    const uint gx = group_id.x * 16u + local_tid.x;
    const uint gy = group_id.y * 16u + local_tid.y;
    const bool inBounds = (gx < Uniforms.Width && gy < Uniforms.Height);
    const uint iters = max(Uniforms.StreamLdsIters, 1u);
    const float h0Self = s_SpH0[selfSlot];
    const float rateSelf = s_SpRate[selfSlot];
    const uint2 mfdSelf = s_SpMfd[selfSlot];

    for (uint iter = 0u; iter < iters; ++iter)
    {
        const bool readA = (iter & 1u) == 0u;
        float hNext = h0Self;

        if (inBounds && rateSelf > 0.0)
        {
            const float hSelfCur = readA ? s_SpA[selfSlot] : s_SpB[selfSlot];
            float num = h0Self;
            float den = 1.0;

            [unroll]
            for (int k = 0; k < 8; ++k)
            {
                const uint wByte = UnpackMfdByte(mfdSelf, uint(k));

                if (wByte != 0u)
                {
                    const uint nSlot = uint((int(ly) + k_D8Offset[k].y) * 18 + (int(lx) + k_D8Offset[k].x));
                    const float hNbr = readA ? s_SpA[nSlot] : s_SpB[nSlot];

                    if (hNbr < hSelfCur)
                    {
                        const float c = rateSelf * (float(wByte) * (1.0 / 255.0)) * k_D8InvDistScale[k];
                        num += c * hNbr;
                        den += c;
                    }
                }
            }

            hNext = min(h0Self, num / den);
        }

        if (readA)
        {
            s_SpB[selfSlot] = hNext;
        }
        else
        {
            s_SpA[selfSlot] = hNext;
        }

        GroupMemoryBarrierWithGroupSync();
    }

    if (inBounds)
    {
        const uint idx = CellIndex(gx, gy, Uniforms.Width);
        const bool finalInB = (iters & 1u) == 1u;
        ScalarDstRW[idx] = finalInB ? s_SpB[selfSlot] : s_SpA[selfSlot];
    }
}

// Applies the solved implicit stream-power incision dh = max(0, TotalHIn - ScalarSrcIn):
// strips Sediment first, then erodes Bedrock and accumulates WearH.
[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionStreamPowerApplyCS(uint3 tid : SV_DispatchThreadID)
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
        const float landFloor = 0.5 + Uniforms.SeaLevelOffsetM;
        const float targetH = max(landFloor, ScalarSrcIn[idx]);
        const float dh = max(0.0, TotalHIn[idx] - targetH);
        const float sedCut = min(sed, dh);
        sed -= sedCut;
        const float bedCut = dh - sedCut;
        bed -= bedCut;
        wear += bedCut;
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
