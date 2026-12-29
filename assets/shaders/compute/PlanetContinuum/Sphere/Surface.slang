implementing ContinuumSphere;
__include Sphere.Bindings;
__include Sphere.Common;

// =============================================================================
// 6. Clark & Royden (2000) Lower-Crustal Channel Flow (Explicit Conservative)
// =============================================================================

[shader("compute")]
[numthreads(256, 1, 1)]
void ChannelFluxCS(uint3 tid : SV_DispatchThreadID)
{
    const uint eIdx = tid.x;

    if (eIdx >= Uniforms.EdgeCount)
    {
        return;
    }

    const uint2 cells = EdgeCellsIn[eIdx];
    const float tA = ThicknessIn[cells.x];
    const float tB = ThicknessIn[cells.y];
    const float tHi = max(tA, tB);
    const float tLo = min(tA, tB);

    const uint thicker = (tA >= tB) ? cells.x : cells.y;
    // The hot layer is full in crust that thickened from the onset to the full channel within its own cooling time.
    const float fullHeat = log(1.0f + (Uniforms.ChannelHMaxKm / Uniforms.ChannelOnsetKm));
    const float hot = clamp(CrustHeatIn[thicker] / (max(tHi, k_SmallEps) * fullHeat), 0.0f, 1.0f);
    // The flow goes with the cube of the thickness of that layer, and the layer thins as the crust cools.
    const float srcFrac = hot * clamp((tHi - Uniforms.ChannelOnsetKm) / Uniforms.ChannelHMaxKm, 0.0f, 1.0f);
    const float src = srcFrac * srcFrac * srcFrac;
    const float dst = smoothstep(Uniforms.ChannelRecvLoKm, Uniforms.ChannelRecvHiKm, tLo);

    const float edgeLen = EdgeNormalLenIn[eIdx].w;
    const float dist = EdgeMidDistIn[eIdx].w;

    const float geom = edgeLen / max(dist, k_SmallEps);

    // Uniforms.ChannelKSub = dt_sub * k_full (km^2). Flux in km^3, positive from A to B.
    EdgeFluxOut[eIdx] = Uniforms.ChannelKSub * src * dst * (tA - tB) * geom;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void ChannelApplyCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float invArea = CellPosIn[idx].w;
    const uint4 packedEdges = CellEdgesIn[idx];

    float dT = 0.0f;
    float dVolc = 0.0f;
    float dTrait = 0.0f;
    float dDamage = 0.0f;
    float dHeat = 0.0f;
    float dMafic = 0.0f;
    float dLip = 0.0f;
    float dBasinFill = 0.0f;

    [unroll]
    for (uint k = 0u; k < 4u; ++k)
    {
        const uint packed = packedEdges[k];
        const uint eIdx = UnpackEdgeIdx(packed);
        const float sgn = UnpackEdgeSign(packed);
        const float flux = EdgeFluxIn[eIdx];

        if (flux == 0.0f)
        {
            continue;
        }

        const uint2 cells = EdgeCellsIn[eIdx];
        const uint up = (flux >= 0.0f) ? cells.x : cells.y;
        const float tUp = ThicknessIn[up];
        // Hot basalt is stiffer than hot granite. Both cells of an edge get the same factor, so no rock is lost.
        const float rockFlow = exp2(-Uniforms.RockFlowLog2 * MaficExcess(MaficIn[up], tUp));
        const float signedDelta = -sgn * flux * rockFlow;
        const float invTUp = (tUp > k_TracerFloor) ? (1.0f / tUp) : 0.0f;

        dT += signedDelta;
        dVolc += signedDelta * (VolcIn[up] * invTUp);
        dTrait += signedDelta * (TraitIn[up] * invTUp);
        dDamage += signedDelta * (DamageIn[up] * invTUp);
        dHeat += signedDelta * (CrustHeatIn[up] * invTUp);
        dMafic += signedDelta * (MaficIn[up] * invTUp);
        dLip += signedDelta * (LipIn[up] * invTUp);
        dBasinFill += signedDelta * (BasinFillIn[up] * invTUp);
    }

    ThicknessOut[idx] = max(ThicknessIn[idx] + dT * invArea, 0.0f);
    VolcOut[idx] = max(VolcIn[idx] + dVolc * invArea, 0.0f);
    TraitOut[idx] = TraitIn[idx] + dTrait * invArea;
    DamageOut[idx] = max(DamageIn[idx] + dDamage * invArea, 0.0f);
    CrustHeatOut[idx] = max(CrustHeatIn[idx] + dHeat * invArea, 0.0f);
    MaficOut[idx] = max(MaficIn[idx] + dMafic * invArea, 0.0f);
    LipOut[idx] = max(LipIn[idx] + dLip * invArea, 0.0f);
    BasinFillOut[idx] = max(BasinFillIn[idx] + dBasinFill * invArea, 0.0f);
}

// =============================================================================
// 7. State Copy (the mantle deposit is in Mantle.slang)
// =============================================================================

[shader("compute")]
[numthreads(256, 1, 1)]
void CopyStateCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    ThicknessRW[idx] = ThicknessIn[idx];
    VolcRW[idx] = VolcIn[idx];
    TraitRW[idx] = TraitIn[idx];
    DamageRW[idx] = DamageIn[idx];
    CrustHeatRW[idx] = CrustHeatIn[idx];
    MaficRW[idx] = MaficIn[idx];
    LipRW[idx] = LipIn[idx];
    BasinFillRW[idx] = BasinFillIn[idx];
}

