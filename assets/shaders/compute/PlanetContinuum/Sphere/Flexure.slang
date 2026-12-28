implementing ContinuumSphere;
__include Sphere.Bindings;
__include Sphere.Common;

// =============================================================================
// 12. Elastic Lithospheric Flexural Isostasy (Turcotte & Schubert Ch. 3; Watts)
// =============================================================================
// Solves (1 + ell^4 nabla^4) w = h_base on the spherical HEALPix FVM mesh via the
// coupled 2nd-order splitting with lambda = ell^2:
//     w - lambda * nabla^2 u = h_base
//     u + lambda * nabla^2 w = 0
// Each FlexureStepCS sweep inverts the exact 2x2 diagonal block per cell:
//     [ 1   +c ] [ w ] = [ h_base + lambda * sum(t_e u_nb) ]
//     [ -c   1 ] [ u ] = [         -lambda * sum(t_e w_nb) ]
// where c = lambda * sum(t_e) and t_e = L_e * invArea / d_AB. The spectral radius
// is strictly < 1 for every lambda > 0. The flexural surface anomaly is:
//     dh_flex = FlexureGain * (h_base - w)
// which automatically lifts narrow mountain belts above Airy equilibrium, depresses
// adjacent foreland basins, and uplifts steep rifted margins with zero global mean shift.

internal float BaseElevationKm(float tVal, float oceanElevKm)
{
    const float elevPerT = Uniforms.CrustBuoyancy;
    const float airyElev = (tVal - Uniforms.T0Km) * elevPerT;
    const float seamountElev = oceanElevKm + tVal * elevPerT;
    return lerp(seamountElev, airyElev, smoothstep(0.0f, 20.0f, tVal));
}

[shader("compute")]
[numthreads(256, 1, 1)]
void FlexureInitCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= Uniforms.CellCount)
    {
        return;
    }

    const float hBase = BaseElevationKm(ThicknessIn[i], OceanElevIn[i]) - RockSinkKm(MaficIn[i], ThicknessIn[i]);
    // Pure subaerial topographic load above sea level (-0.5 km). Continuous and zero at the coastline
    // (ocean basins are already thermally equilibrated), preventing artificial raised rims around coasts
    // while giving full elastic support to mountain belts and depressing adjacent foreland basins.
    const float hLoad = max(hBase + 0.5f, 0.0f);
    FlexBaseOut[i] = hLoad;
    FlexStateOut[i] = float2(hLoad, 0.0f);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void FlexureStepCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= Uniforms.CellCount)
    {
        return;
    }

    const float invArea = CellPosIn[i].w;
    const uint4 edges = CellEdgesIn[i];
    const float lam = Uniforms.FlexureLambdaKm2;

    float sumW = 0.0f;
    float sumU = 0.0f;
    float diag = 0.0f;

    [unroll]
    for (uint k = 0u; k < 4u; ++k)
    {
        const uint packed = edges[k];
        const uint eIdx = packed & ~k_EdgeSignMask;
        const bool isB = (packed & k_EdgeSignMask) != 0u;
        const uint2 ec = EdgeCellsIn[eIdx];
        const uint nb = isB ? ec.x : ec.y;

        const float edgeLen = EdgeNormalLenIn[eIdx].w;
        const float dist = max(EdgeMidDistIn[eIdx].w, k_SmallEps);
        const float trans = edgeLen * invArea / dist;

        const float2 nbState = FlexStateIn[nb];
        sumW += trans * nbState.x;
        sumU += trans * nbState.y;
        diag += trans;
    }

    const float c = lam * diag;
    const float rw = FlexBaseIn[i] + lam * sumU;
    const float ru = -lam * sumW;
    const float invDet = 1.0f / (1.0f + c * c);

    const float wNew = (rw - c * ru) * invDet;
    const float uNew = (c * rw + ru) * invDet;
    FlexStateOut[i] = float2(wNew, uNew);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void FlexureCommitCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= Uniforms.CellCount)
    {
        return;
    }

    float dh = (Uniforms.FlexureLambdaKm2 > 0.0f)
        ? Uniforms.FlexureGain * (FlexBaseIn[i] - FlexStateIn[i].x)
        : 0.0f;

    // Until L0 routes sediment into foreland basins, fill subaerial flexural moats to alluvial base level
    // so inland ranges are bordered by low plains rather than open-water rings.
    const float hLoad = FlexBaseIn[i];

    if (hLoad > 0.0f && dh < 0.0f)
    {
        dh = max(dh, min(0.0f, 0.05f - hLoad));
    }

    // Every height law adds this offset, so the weight of the rock goes in with the bending.
    FlexureOffsetOut[i] = dh - RockSinkKm(MaficIn[i], ThicknessIn[i]);
}
