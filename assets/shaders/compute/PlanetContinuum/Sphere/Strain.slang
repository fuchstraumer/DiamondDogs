implementing ContinuumSphere;
__include Sphere.Bindings;
__include Sphere.Common;

// =============================================================================
// 4. Post-Solve Strain Rate, Ocean Drive Fill, and Connected-Crust Edot Smoothing
// =============================================================================

[shader("compute")]
[numthreads(256, 1, 1)]
void PostSolveStrainCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float m = CellCoeffIn[idx].x;

    if (m <= 0.0f)
    {
        // D5: ocean and passive thin crust move with the mantle drive
        VelRW[idx] = float4(DriveIn[idx].xyz, 0.0f);
        SmoothOut[idx] = float2(0.0f, 0.0f);
        return;
    }

    const float4 g = CellGradIn[idx];
    const float e11 = g.x;
    const float e22 = g.w;
    const float e12 = 0.5f * (g.y + g.z);
    // x: signed areal divergence d ln(beta) / dt (M1 damage source);
    // y: England & McKenzie (1982) 2nd invariant of 3D incompressible strain rate (e_zz = -(e11 + e22)).
    const float divV = e11 + e22;
    const float edotE = sqrt(max(e11 * e11 + e22 * e22 + e11 * e22 + e12 * e12, 0.0f));
    SmoothOut[idx] = float2(divV, edotE);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void SmoothEdotCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    if (CellCoeffIn[idx].x <= 0.0f)
    {
        SmoothOut[idx] = float2(0.0f, 0.0f);
        return;
    }

    const float2 fSelf = SmoothIn[idx];
    const float invArea = CellPosIn[idx].w;
    const uint4 packedEdges = CellEdgesIn[idx];

    float2 lap = float2(0.0f, 0.0f);

    [unroll]
    for (uint k = 0u; k < 4u; ++k)
    {
        const uint eIdx = UnpackEdgeIdx(packedEdges[k]);
        const uint nb = OtherCell(EdgeCellsIn[eIdx], idx);

        if (CellCoeffIn[nb].x > 0.0f)
        {
            const float edgeLen = EdgeNormalLenIn[eIdx].w;
            const float dist = EdgeMidDistIn[eIdx].w;
            lap += (edgeLen / max(dist, k_SmallEps)) * (SmoothIn[nb] - fSelf);
        }
    }

    // Uniforms.SmoothK = L_W^2 / (2 * n_sweeps) in km^2.
    // Keep full 200 km blur on .x (M1 rift divergence), but tighten .y (E&M strain-rate invariant) to ~70 km
    // so power-law shear bands can localize without smearing across 8 cells.
    SmoothOut[idx] = fSelf + Uniforms.SmoothK * invArea * float2(lap.x, 0.12f * lap.y);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void UpdateEdotCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float tVal = ThicknessIn[idx];

    if (CellCoeffIn[idx].x <= 0.0f || tVal <= k_TracerFloor)
    {
        EdotRW[idx] = 0.0f;
        DamageRW[idx] = 0.0f;
        return;
    }

    const float prev = EdotRW[idx];
    const float2 smoothed = SmoothIn[idx];
    EdotRW[idx] = Uniforms.EdotDecayW * prev + (1.0f - Uniforms.EdotDecayW) * smoothed.y;

    // Exact exponential step for dD/dt = div(v)_smooth - D / tau_heal, stored T-weighted as T * D.
    // Compression removes thinning damage; D stays at zero or above.
    const float prevD = max(DamageRW[idx] / tVal, 0.0f);
    const float nextD = max(prevD * Uniforms.DamageHealDecayW + smoothed.x * Uniforms.DamageGainMy, 0.0f);
    DamageRW[idx] = nextD * tVal;
}

