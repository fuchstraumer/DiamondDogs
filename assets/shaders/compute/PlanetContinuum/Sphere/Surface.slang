implementing ContinuumSphere;
__include Sphere.Bindings;
__include Sphere.Common;

// =============================================================================
// 6. Clark & Royden (2000) Lower-Crustal Channel Flow (Explicit Conservative)
// =============================================================================

// How much crust leaves cell `self` through one side in a substep (km of thickness; negative: it arrives). Both cells of
// a side find the same number with the other sign, because all cells have the same area.
internal float ChannelOutflowKm(uint self, uint other, float tSelf, float tOther, float weight)
{
    const float tHi = max(tSelf, tOther);
    const float tLo = min(tSelf, tOther);
    const uint thicker = (tSelf >= tOther) ? self : other;
    // The hot layer is full in crust that thickened from the onset to the full channel within its own cooling time.
    const float fullHeat = log(1.0f + (Uniforms.ChannelHMaxKm / Uniforms.ChannelOnsetKm));
    const float hot = clamp(CrustHeatIn[thicker] / (max(tHi, k_SmallEps) * fullHeat), 0.0f, 1.0f);
    // The flow goes with the cube of the thickness of that layer, and the layer thins as the crust cools.
    const float srcFrac = hot * clamp((tHi - Uniforms.ChannelOnsetKm) / Uniforms.ChannelHMaxKm, 0.0f, 1.0f);
    const float src = srcFrac * srcFrac * srcFrac;
    const float dst = smoothstep(Uniforms.ChannelRecvLoKm, Uniforms.ChannelRecvHiKm, tLo);

    // Uniforms.ChannelKSub = dt_sub * k_full (km^2)
    return Uniforms.ChannelKSub * src * dst * (tSelf - tOther) * weight;
}

// One substep. Substeps swap two sets of buffers, so a cell without flow in this substep and in the one before has its
// values in both sets already, and does nothing. `first` = 1: the sets differ, every cell writes.
[shader("compute")]
[numthreads(256, 1, 1)]
void ChannelStepCS(uint3 tid : SV_DispatchThreadID, uniform uint first)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float tSelf = ThicknessIn[idx];
    float4 outflow = float4(0.0f, 0.0f, 0.0f, 0.0f);
    uint4 nbrs = uint4(idx, idx, idx, idx);

    if (tSelf > Uniforms.ChannelRecvLoKm)
    {
        nbrs = CellNbrsIn[idx];
        const float4 tNbr = float4(ThicknessIn[nbrs.x], ThicknessIn[nbrs.y], ThicknessIn[nbrs.z], ThicknessIn[nbrs.w]);

        if (max(tSelf, max(max(tNbr.x, tNbr.y), max(tNbr.z, tNbr.w))) > Uniforms.ChannelOnsetKm)
        {
            const float4 weights = CellNbrWIn[idx];

            [unroll]
            for (uint k = 0u; k < 4u; ++k)
            {
                outflow[k] = ChannelOutflowKm(idx, nbrs[k], tSelf, tNbr[k], weights[k]);
            }
        }
    }

    const bool flows = any(outflow != float4(0.0f, 0.0f, 0.0f, 0.0f));
    const bool flowedBefore = first != 0u || ChannelMoved[idx] != 0u;

    if (!flows && !flowedBefore)
    {
        return;
    }

    ChannelMoved[idx] = (flows || first != 0u) ? 1u : 0u;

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
        if (outflow[k] == 0.0f)
        {
            continue;
        }

        const uint up = (outflow[k] > 0.0f) ? idx : nbrs[k];
        const float tUp = ThicknessIn[up];
        // Hot basalt is stiffer than hot granite. Both cells of a side get the same factor, so no rock is lost.
        const float rockFlow = exp2(-Uniforms.RockFlowLog2 * MaficExcess(MaficIn[up], tUp));
        const float signedDelta = -outflow[k] * rockFlow;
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

    ThicknessOut[idx] = max(tSelf + dT, 0.0f);
    VolcOut[idx] = max(VolcIn[idx] + dVolc, 0.0f);
    TraitOut[idx] = TraitIn[idx] + dTrait;
    DamageOut[idx] = max(DamageIn[idx] + dDamage, 0.0f);
    CrustHeatOut[idx] = max(CrustHeatIn[idx] + dHeat, 0.0f);
    MaficOut[idx] = max(MaficIn[idx] + dMafic, 0.0f);
    LipOut[idx] = max(LipIn[idx] + dLip, 0.0f);
    BasinFillOut[idx] = max(BasinFillIn[idx] + dBasinFill, 0.0f);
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

