implementing ContinuumSphere;
__include Sphere.Bindings;
__include Sphere.Common;

// =============================================================================
// 4. Post-Solve Strain Rate, Ocean Drive Fill, and Connected-Crust Edot Smoothing
// =============================================================================

[shader("compute")]
[numthreads(256, 1, 1)]
void PostSolveStrainCS(uint3 tid : SV_DispatchThreadID, uniform float driveAlpha)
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
        const float3 drive = lerp(DriveAIn[idx].xyz, DriveBIn[idx].xyz, driveAlpha);
        VelRW[idx] = float4(ProjectTangent(drive, CellPosIn[idx].xyz), 0.0f);
        SmoothOut[idx] = 0.0f;
        return;
    }

    const float4 g = CellGradIn[idx];
    const float e11 = g.x;
    const float e22 = g.w;
    const float e12 = 0.5f * (g.y + g.z);
    SmoothOut[idx] = sqrt(e11 * e11 + e22 * e22 + 2.0f * e12 * e12);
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

    if (CellCoeffIn[idx].x <= 0.0f)
    {
        EdotRW[idx] = 0.0f;
        return;
    }

    const float prev = EdotRW[idx];
    const float smoothed = SmoothIn[idx];
    EdotRW[idx] = Uniforms.EdotDecayW * prev + (1.0f - Uniforms.EdotDecayW) * smoothed;
}

