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
        SmoothOut[idx] = 0.0f;
        return;
    }

    const float4 g = CellGradIn[idx];
    const float e11 = g.x;
    const float e22 = g.w;
    // Signed areal divergence, d ln(beta) / dt: the damage source (README, "Rift damage")
    SmoothOut[idx] = e11 + e22;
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
        SmoothOut[idx] = 0.0f;
        return;
    }

    const float fSelf = SmoothIn[idx];
    const float invArea = CellPosIn[idx].w;
    const uint4 packedEdges = CellEdgesIn[idx];

    float lap = 0.0f;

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

    // Uniforms.SmoothK = L_W^2 / (2 * n_sweeps) in km^2
    SmoothOut[idx] = fSelf + Uniforms.SmoothK * invArea * lap;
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
    const float smoothed = SmoothIn[idx];
    EdotRW[idx] = Uniforms.EdotDecayW * prev + (1.0f - Uniforms.EdotDecayW) * abs(smoothed);

    // Exact exponential step for dD/dt = div(v)_smooth - D / tau_heal, stored T-weighted as T * D.
    // Compression removes thinning damage; D stays at zero or above.
    const float prevD = max(DamageRW[idx] / tVal, 0.0f);
    const float nextD = max(prevD * Uniforms.DamageHealDecayW + smoothed * Uniforms.DamageGainMy, 0.0f);
    DamageRW[idx] = nextD * tVal;
}

