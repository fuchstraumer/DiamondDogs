implementing ContinuumSphere;
__include Sphere.Bindings;
__include Sphere.Common;
__include Sphere.Corner;

// =============================================================================
// 9. Multigrid transfers and the operator (Opus, 2026-12-06)
// =============================================================================
// A x = a x + the forces of the corner elements of x (CornerForceCS) on land cells. Each multigrid level runs the same
// kernels on its own buffers (the level prefix picks them). The design and its tests are in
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

// A frame change is almost a pure turn: two numbers, each in 16 bits. The transfers and R A P read the same ones, so the
// coarse operator stays exactly P^T A P.
internal uint PackTurn(float4 m)
{
    return f32tof16(0.5f * (m.x + m.w)) | (f32tof16(0.5f * (m.z - m.y)) << 16u);
}

internal float4 UnpackTurn(uint turn)
{
    const float c = f16tof32(turn);
    const float s = f16tof32(turn >> 16u);
    return float4(c, -s, s, c);
}

// P[fine cell, coarse cell in slot]: the base weight over the land coarse cells' weight sum; zero off land. The caller
// checks that the coarse cell is land.
internal float ProlongWeight(uint fine_cell, uint slot)
{
    const float norm = FineProlongNormIn[fine_cell];

    if (!HasLandBit(FineLandBitsIn[fine_cell >> 5u], fine_cell) || norm <= 0.0f)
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
void MgLandBitsCS(uint3 tid : SV_DispatchThreadID)
{
    const uint first = tid.x * 32u;

    if (first >= Uniforms.CellCount)
    {
        return;
    }

    const uint count = min(Uniforms.CellCount - first, 32u);
    uint bits = 0u;

    for (uint c = 0u; c < count; ++c)
    {
        bits |= (CellCoeffIn[first + c].x > 0.0f) ? (1u << c) : 0u;
    }

    LandBitsOut[tid.x] = bits;
}

// The passes of a V-cycle skip ocean cells, but read them through blocks that are zero. So they hold zeros for the
// whole solve, and never a value that is not a number. SweepXOut: MgXMid.
[shader("compute")]
[numthreads(256, 1, 1)]
void MgClearOceanCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount || IsLand(idx))
    {
        return;
    }

    MgX[idx] = float2(0.0f, 0.0f);
    SweepXOut[idx] = float2(0.0f, 0.0f);
    MgROut[idx] = float2(0.0f, 0.0f);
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
        norm += HasLandBit(CoarseLandBitsIn[src[s] >> 5u], src[s]) ? w[s] : 0.0f;
    }

    ProlongNormOut[idx] = norm;
}

// One after the other, each entry of a row waits for the loads of the one before. Together they wait once.
internal static const uint k_RestrictBatch = 8u;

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

    if (!IsLand(idx))
    {
        return;
    }

    const uint begin = RestrictStartIn[idx];
    const uint end = RestrictStartIn[idx + 1u];
    float2 acc = float2(0.0f, 0.0f);

    for (uint first = begin; first < end; first += k_RestrictBatch)
    {
        float2 parts[k_RestrictBatch];

        [unroll]
        for (uint i = 0u; i < k_RestrictBatch; ++i)
        {
            const uint entry = RestrictListIn[min(first + i, end - 1u)];
            const float2 part = BlockMulVec(BlockTranspose(UnpackTurn(FineGalFrameWIn[entry / 4u][entry & 3u])), FineMgRIn[entry / 4u]);
            parts[i] = (first + i < end) ? part : float2(0.0f, 0.0f);
        }

        [unroll]
        for (uint j = 0u; j < k_RestrictBatch; ++j)
        {
            acc += parts[j];
        }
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

    if (!IsLand(idx))
    {
        return;
    }

    const uint4 src = ProlongIdxIn[idx];
    const uint4 turns = GalFrameWIn[idx];
    float2 e = float2(0.0f, 0.0f);

    [unroll]
    for (uint s = 0u; s < 4u; ++s)
    {
        e += BlockMulVec(UnpackTurn(turns[s]), CoarseMgXIn[src[s]]);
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

// A x at one cell. The forces of x come from CornerForceCS, before this pass.
internal float3 OperatorAt(uint idx)
{
    const float4 coeff = CellCoeffIn[idx];

    if (coeff.x <= 0.0f)
    {
        return float3(0.0f, 0.0f, 0.0f);
    }

    const float2 force = CornerForceOn(idx);
    float3 b1;
    float3 b2;
    BuildTangentBasis(CellPosIn[idx].xyz, b1, b2);
    return (coeff.y * OpXIn[idx].xyz) + (force.x * b1) + (force.y * b2);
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
