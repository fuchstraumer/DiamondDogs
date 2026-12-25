implementing ContinuumSphere;
__include Sphere.Bindings;
__include Sphere.Common;

// Credits: Clark and Royden (2000), lower-crustal channel flow; Culling (1960), hillslope diffusion.
// References: applications/PlanetGen/continuum/REFERENCES.md

// =============================================================================
// 6. Clark & Royden (2000) Lower-Crustal Channel Flow (Explicit Conservative)
//    plus subaerial denudation (hillslope transport, Culling 1960), in the same edge flux
// =============================================================================

// Airy freeboard of a column above the reference sea level (km).
internal float DenudationFreeboard(float tKm)
{
    return (tKm - Uniforms.T0Km) * Uniforms.CrustBuoyancy - Uniforms.ErosionSeaKm;
}

// Rock volume (km^3) carried downhill from A to B in one substep: q = D w dh / dist * edgeLen * dt.
// dh is capped at the freeboard of the higher cell, so a coast feeds the shelf by its own height, not by the
// 4-5 km step to the seafloor. w = freeboard / h_ref, clamped to [0, w_max]: high ground wears fast, plains barely.
internal float DenudationFlux(float tA, float tB, float geom)
{
    const float hA = DenudationFreeboard(tA);
    const float hB = DenudationFreeboard(tB);
    const float hHi = max(hA, hB);

    if (hHi <= 0.0f)
    {
        return 0.0f;
    }

    const float dh = clamp(hA - hB, -hHi, hHi);
    const float w = clamp(hHi / Uniforms.ErosionHRefKm, 0.0f, Uniforms.ErosionWMax);
    return Uniforms.ErosionKSub * w * dh * geom;
}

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

    const float srcFrac = clamp((tHi - Uniforms.ChannelOnsetKm) / Uniforms.ChannelHMaxKm, 0.0f, 1.0f);
    const float src = srcFrac * srcFrac * srcFrac;
    const float dst = smoothstep(Uniforms.ChannelRecvLoKm, Uniforms.ChannelRecvHiKm, tLo);

    const float edgeLen = EdgeNormalLenIn[eIdx].w;
    const float dist = EdgeMidDistIn[eIdx].w;

    const float geom = edgeLen / max(dist, k_SmallEps);

    // Uniforms.ChannelKSub = dt_sub * k_full (km^2). Flux in km^3, positive from A to B.
    const float channelFlux = Uniforms.ChannelKSub * src * dst * (tA - tB) * geom;
    const float denudationFlux = (Uniforms.ErosionKSub > 0.0f) ? DenudationFlux(tA, tB, geom) : 0.0f;
    EdgeFluxOut[eIdx] = channelFlux + denudationFlux;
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
        const float signedDelta = -sgn * flux;
        const float tUp = ThicknessIn[up];
        const float invTUp = (tUp > k_TracerFloor) ? (1.0f / tUp) : 0.0f;

        dT += signedDelta;
        dVolc += signedDelta * (VolcIn[up] * invTUp);
        dTrait += signedDelta * (TraitIn[up] * invTUp);
        dDamage += signedDelta * (DamageIn[up] * invTUp);
        dLip += signedDelta * (LipIn[up] * invTUp);
        dBasinFill += signedDelta * (BasinFillIn[up] * invTUp);
    }

    ThicknessOut[idx] = max(ThicknessIn[idx] + dT * invArea, 0.0f);
    VolcOut[idx] = max(VolcIn[idx] + dVolc * invArea, 0.0f);
    TraitOut[idx] = TraitIn[idx] + dTrait * invArea;
    DamageOut[idx] = max(DamageIn[idx] + dDamage * invArea, 0.0f);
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
    LipRW[idx] = LipIn[idx];
    BasinFillRW[idx] = BasinFillIn[idx];
}

