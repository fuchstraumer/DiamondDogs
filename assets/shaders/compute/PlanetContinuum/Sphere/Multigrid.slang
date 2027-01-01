implementing ContinuumSphere;
__include Sphere.Bindings;
__include Sphere.Common;
__include Sphere.Corner;

// =============================================================================
// 9. Multigrid transfers and the operator (Opus, 2026-12-06)
// =============================================================================
// The operator is in Operator.slang: PtCellGradCS and PtEdgeTractionCS give the edge tractions of the
// operator input, and A x = a x - div(tau(x)) on land cells. Each multigrid level runs the same kernels on its own
// buffers (the level prefix picks them). The design and its tests are in
// applications/PlanetGen/scripts/continuum/mg_sphere_proto.py.

// Rows of the 2x2 block packed (m00, m01, m10, m11)
internal float2 BlockMulVec(float4 m, float2 v)
{
    return float2(m.x * v.x + m.y * v.y, m.z * v.x + m.w * v.y);
}

internal float4 BlockTranspose(float4 m)
{
    return float4(m.x, m.z, m.y, m.w);
}

internal float3 CellDivTau(uint idx, float3 r, float invArea)
{
    const uint4 packedEdges = CellEdgesIn[idx];
    float3 divTau = float3(0.0f, 0.0f, 0.0f);

    [unroll]
    for (uint k = 0u; k < 4u; ++k)
    {
        const uint packed = packedEdges[k];
        divTau += UnpackEdgeSign(packed) * EdgeTractionIn[UnpackEdgeIdx(packed)].xyz;
    }

    return ProjectTangent(divTau * invArea, r);
}

// P[fine cell, coarse cell in slot]: the base weight over the land coarse cells' weight sum; zero off land. The caller
// checks that the coarse cell is land.
internal float ProlongWeight(uint fine_cell, uint slot)
{
    const float norm = FineProlongNormIn[fine_cell];

    if (FineCellCoeffIn[fine_cell].x <= 0.0f || norm <= 0.0f)
    {
        return 0.0f;
    }

    return FineProlongWIn[fine_cell][slot] / norm;
}

// Coarse coefficients from the 4 children (nested HEALPix: children of J are 4J..4J+3). A coarse cell is land when any
// child is land, so no island or sliver is invisible to the coarse grid; its drag and viscosity are the means over its
// land children.
[shader("compute")]
[numthreads(256, 1, 1)]
void MgCoarsenCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    float landCount = 0.0f;
    float aSum = 0.0f;
    float cSum = 0.0f;

    [unroll]
    for (uint c = 0u; c < 4u; ++c)
    {
        const float4 child = FineCellCoeffIn[idx * 4u + c];

        if (child.x > 0.0f)
        {
            landCount += 1.0f;
            aSum += child.y;
            cSum += child.z;
        }
    }

    const float m = (landCount >= 1.0f) ? 1.0f : 0.0f;
    const float inv = m / max(landCount, 1.0f);
    CellCoeffOut[idx] = float4(m, aSum * inv, cSum * inv, 0.0f);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void MgProlongNormCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const uint4 src = ProlongIdxIn[idx];
    const float4 w = ProlongWIn[idx];
    float norm = 0.0f;

    [unroll]
    for (uint s = 0u; s < 4u; ++s)
    {
        norm += (CoarseCellCoeffIn[src[s]].x > 0.0f) ? w[s] : 0.0f;
    }

    ProlongNormOut[idx] = norm;
}

// b_coarse = the transpose of the prolongation applied to the fine residual. GalRapCS uses the same weights, so the
// coarse operator is R A P with R = P^T.
[shader("compute")]
[numthreads(256, 1, 1)]
void MgRestrictCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    if (CellCoeffIn[idx].x <= 0.0f)
    {
        MgBOut[idx] = float2(0.0f, 0.0f);
        return;
    }

    const uint begin = RestrictStartIn[idx];
    const uint end = RestrictStartIn[idx + 1u];
    float2 acc = float2(0.0f, 0.0f);

    for (uint e = begin; e < end; ++e)
    {
        const uint2 entry = RestrictListIn[e];
        acc += BlockMulVec(BlockTranspose(FineGalFrameWIn[(entry.x * 4u) + entry.y]), FineMgRIn[entry.x]);
    }

    MgBOut[idx] = acc;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void MgProlongAddCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    if (CellCoeffIn[idx].x <= 0.0f)
    {
        return;
    }

    const uint4 src = ProlongIdxIn[idx];
    float2 e = float2(0.0f, 0.0f);

    [unroll]
    for (uint s = 0u; s < 4u; ++s)
    {
        e += BlockMulVec(GalFrameWIn[(idx * 4u) + s], CoarseMgXIn[src[s]]);
    }

    MgX[idx] += e;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void VecCopyCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x < Uniforms.CellCount)
    {
        VecDstOut[tid.x] = VecSrcIn[tid.x];
    }
}

// A x at one cell. The edge tractions of x come from the two passes before this one.
internal float3 OperatorAt(uint idx)
{
    const float4 coeff = CellCoeffIn[idx];

    if (coeff.x <= 0.0f)
    {
        return float3(0.0f, 0.0f, 0.0f);
    }

    const float4 cellPos = CellPosIn[idx];

    if (Uniforms.UsesCorners != 0u)
    {
        const float2 force = CornerForceOn(idx);
        float3 b1;
        float3 b2;
        BuildTangentBasis(cellPos.xyz, b1, b2);
        return (coeff.y * OpXIn[idx].xyz) + (force.x * b1) + (force.y * b2);
    }

    return ProjectTangent(coeff.y * OpXIn[idx].xyz - CellDivTau(idx, cellPos.xyz, cellPos.w), cellPos.xyz);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void ApplyOpCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x < Uniforms.CellCount)
    {
        OpOut[tid.x] = float4(OperatorAt(tid.x), 0.0f);
    }
}
