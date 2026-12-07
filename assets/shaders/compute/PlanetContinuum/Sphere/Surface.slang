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

    const float srcFrac = clamp((tHi - Uniforms.ChannelOnsetKm) / Uniforms.ChannelHMaxKm, 0.0f, 1.0f);
    const float src = srcFrac * srcFrac * srcFrac;
    const float dst = smoothstep(Uniforms.ChannelRecvLoKm, Uniforms.ChannelRecvHiKm, tLo);

    const float edgeLen = EdgeNormalLenIn[eIdx].w;
    const float dist = EdgeMidDistIn[eIdx].w;

    // Uniforms.ChannelKSub = dt_sub * k_full (km^2). Flux in km^3, positive from A to B.
    const float volFlux = Uniforms.ChannelKSub * src * dst * (tA - tB) * (edgeLen / max(dist, k_SmallEps));
    EdgeFluxOut[eIdx] = volFlux;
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
    }

    ThicknessOut[idx] = max(ThicknessIn[idx] + dT * invArea, 0.0f);
    VolcOut[idx] = max(VolcIn[idx] + dVolc * invArea, 0.0f);
    TraitOut[idx] = TraitIn[idx] + dTrait * invArea;
}

// =============================================================================
// 7. Pulsed Plume Deposit & State Copy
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
}

[shader("compute")]
[numthreads(256, 1, 1)]
void PlumeDepositCS(uint3 tid : SV_DispatchThreadID, uniform float4 plumeWeights)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float tVal = ThicknessRW[idx];
    const float ramp = clamp((tVal - Uniforms.PlumeRampLoKm) / Uniforms.PlumeRampWidthKm, 0.0f, 1.0f);

    if (ramp <= 0.0f || Uniforms.PlumeCount == 0u)
    {
        return;
    }

    const float3 r = CellPosIn[idx].xyz;
    const float r2 = Uniforms.PlanetRadiusKm * Uniforms.PlanetRadiusKm;
    float addT = 0.0f;

    for (uint p = 0u; p < Uniforms.PlumeCount && p < 4u; ++p)
    {
        const float weight = plumeWeights[p];

        if (weight <= 0.0f)
        {
            continue;
        }

        const float4 pl = Uniforms.Plumes[p];
        const float3 d = r - pl.xyz;
        const float chordSqKm2 = dot(d, d) * r2;
        addT += weight * exp(-chordSqKm2 * pl.w) * ramp;
    }

    if (addT > 0.0f)
    {
        ThicknessRW[idx] = tVal + addT;
        VolcRW[idx] = VolcRW[idx] + addT;
    }
}

