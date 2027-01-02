implementing ContinuumSphere;
__include Sphere.Bindings;
__include Sphere.Common;

// =============================================================================
// 2. The velocity gradient of a cell (3D Tangent). The solver's operator is in Corner.slang.
// =============================================================================

[shader("compute")]
[numthreads(256, 1, 1)]
void PtCellGradCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const uint land = CellLandIn[idx];

    if (!LandSelf(land))
    {
        CellGradOut[idx] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    const float4 cellPos = CellPosIn[idx];
    const float3 r = cellPos.xyz;
    const float invArea = cellPos.w;
    const float3 vSelf = VelIn[idx].xyz;
    const uint4 packedEdges = CellEdgesIn[idx];
    const uint4 nbrs = CellNbrsIn[idx];

    float3 b1, b2;
    BuildTangentBasis(r, b1, b2);

    // 2x2 tangent velocity gradient: g_ab = e_a . (grad_s v . e_b)
    float g11 = 0.0f;
    float g12 = 0.0f;
    float g21 = 0.0f;
    float g22 = 0.0f;

    [unroll]
    for (uint k = 0u; k < 4u; ++k)
    {
        if (!LandNbr(land, k))
        {
            continue;
        }

        const uint packed = packedEdges[k];
        const uint eIdx = UnpackEdgeIdx(packed);
        const float sgn = UnpackEdgeSign(packed);
        const float3 dv = 0.5f * (VelIn[nbrs[k]].xyz - vSelf);
        const float4 nLen = EdgeNormalLenIn[eIdx];
        const float3 nOut = nLen.xyz * sgn;
        const float edgeLen = nLen.w;

        const float dv1 = dot(dv, b1);
        const float dv2 = dot(dv, b2);
        const float n1 = dot(nOut, b1) * edgeLen;
        const float n2 = dot(nOut, b2) * edgeLen;

        g11 += dv1 * n1;
        g12 += dv1 * n2;
        g21 += dv2 * n1;
        g22 += dv2 * n2;
    }

    CellGradOut[idx] = float4(g11, g12, g21, g22) * invArea;
}

internal float3 EvalCellGradAlong(uint cellIdx, float3 dir)
{
    const float3 r = CellPosIn[cellIdx].xyz;
    float3 b1, b2;
    BuildTangentBasis(r, b1, b2);
    const float4 g = CellGradIn[cellIdx];
    const float d1 = dot(dir, b1);
    const float d2 = dot(dir, b2);
    return b1 * (g.x * d1 + g.y * d2) + b2 * (g.z * d1 + g.w * d2);
}
