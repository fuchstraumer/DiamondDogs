implementing ContinuumSphere;
__include Sphere.Bindings;
__include Sphere.Common;
__include Sphere.Multigrid;

// =============================================================================
// 10. Galerkin coarse operators (Opus, 2026-12-07)
// =============================================================================
// Level 0 stays matrix-free; its 2x2 blocks are built once per step for the smoother's diagonal and for R A P, by
// GalAssembleCornersCS (the default) or by probes (GalProbeSetCS, the operator, GalProbeScatterCS). Coarse levels use the
// assembled blocks. The design and its tests are in applications/PlanetGen/continuum/README.md.

internal float4 BlockMul(float4 a, float4 b)
{
    return float4(a.x * b.x + a.y * b.z, a.x * b.y + a.y * b.w, a.z * b.x + a.w * b.z, a.z * b.y + a.w * b.w);
}

internal float4 BlockInverse(float4 m)
{
    const float det = m.x * m.w - m.y * m.z;
    const float inv = (abs(det) > k_TinyEps) ? 1.0f / det : 0.0f;
    return float4(m.w * inv, -m.y * inv, -m.z * inv, m.x * inv);
}

// The frame change B_a^T B_b between two cells' tangent frames
internal float4 FrameChange(float3 ra, float3 rb)
{
    float3 a1;
    float3 a2;
    float3 b1;
    float3 b2;
    BuildTangentBasis(ra, a1, a2);
    BuildTangentBasis(rb, b1, b2);
    return float4(dot(a1, b1), dot(a1, b2), dot(a2, b1), dot(a2, b2));
}

internal float2 ToFrame(float3 r, float3 v)
{
    float3 b1;
    float3 b2;
    BuildTangentBasis(r, b1, b2);
    return float2(dot(b1, v), dot(b2, v));
}

internal float3 FromFrame(float3 r, float2 c)
{
    float3 b1;
    float3 b2;
    BuildTangentBasis(r, b1, b2);
    return b1 * c.x + b2 * c.y;
}

// Probe vector: the frame axis `comp` on every land cell of colour `colour`, zero elsewhere
[shader("compute")]
[numthreads(256, 1, 1)]
void GalProbeSetCS(uint3 tid : SV_DispatchThreadID, uniform uint colour, uniform uint comp)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    float3 v = float3(0.0f, 0.0f, 0.0f);

    if (CellCoeffIn[idx].x > 0.0f && GalColourIn[idx] == colour)
    {
        const float2 axis = (comp == 0u) ? float2(1.0f, 0.0f) : float2(0.0f, 1.0f);
        v = FromFrame(CellPosIn[idx].xyz, axis);
    }

    GalProbeOut[idx] = float4(v, 0.0f);
}

// Column `comp` of block (row j, column i) for the one cell i of colour `colour` in row j
[shader("compute")]
[numthreads(256, 1, 1)]
void GalProbeScatterCS(uint3 tid : SV_DispatchThreadID, uniform uint colour, uniform uint comp)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float2 y = ToFrame(CellPosIn[idx].xyz, GalProbeYIn[idx].xyz);
    const uint begin = GalRowStartIn[idx];
    const uint end = GalRowStartIn[idx + 1u];

    for (uint s = begin; s < end; ++s)
    {
        if (GalColourIn[GalColsIn[s]] != colour)
        {
            continue;
        }

        float4 block = GalBlocksRW[s];

        if (comp == 0u)
        {
            block.x = y.x;
            block.z = y.y;
        }
        else
        {
            block.y = y.x;
            block.w = y.y;
        }

        GalBlocksRW[s] = block;
    }
}

// R A P factors, bound on the fine level: W[a, q] = (B_a^T B_c) P[a, c] for the q-th prolongation target c of fine cell
// a, zero when a or c is not land. The restriction factor (B_c^T B_a) P[a, c] is its transpose.
[shader("compute")]
[numthreads(256, 1, 1)]
void GalFrameWeightsCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float3 ra = CellPosIn[idx].xyz;
    const uint4 src = ProlongIdxIn[idx];
    uint4 turns = uint4(0u, 0u, 0u, 0u);

    [unroll]
    for (uint q = 0u; q < 4u; ++q)
    {
        const uint col = src[q];
        const float w = HasLandBit(CoarseLandBitsIn[col >> 5u], col) ? ProlongWeight(idx, q) : 0.0f;
        turns[q] = (w > 0.0f) ? PackTurn(FrameChange(ra, CoarseCellPosIn[col].xyz) * w) : 0u;
    }

    GalFrameWOut[idx] = turns;
}

// The terms of a product block that load together: one after the other, each term waits for the one before
internal static const uint k_ProductBatch = 4u;

// One block of A P per thread, bound on the fine level: (A P)[a, J] = sum over the blocks (a, b) of row a and the
// prolongation slots q of b whose target is J, of A[a, b] W[b, q]. The host lists these terms in the order of the row, so
// the sum order is fixed.
[shader("compute")]
[numthreads(64, 1, 1)]
void GalApCS(uint3 tid : SV_DispatchThreadID)
{
    const uint s = tid.x;

    if (s >= ApRowStartIn[Uniforms.CellCount])
    {
        return;
    }

    const uint entry = ApEntryIn[s];
    const uint a = entry >> 8u;

    if (!IsLand(a))
    {
        return;
    }

    const uint next = ApEntryIn[s + 1u];
    const uint rowBegin = GalRowStartIn[a];
    const uint rowTerms = 4u * (GalRowStartIn[a + 1u] - rowBegin);
    const uint begin = entry & 255u;
    const uint end = ((next >> 8u) == a) ? (next & 255u) : rowTerms;
    float4 acc = float4(0.0f, 0.0f, 0.0f, 0.0f);

    for (uint first = begin; first < end; first += k_ProductBatch)
    {
        float4 parts[k_ProductBatch];

        [unroll]
        for (uint i = 0u; i < k_ProductBatch; ++i)
        {
            const uint at = (4u * rowBegin) + min(first + i, end - 1u);
            const uint term = (ApTermsIn[at >> 2u] >> (8u * (at & 3u))) & 255u;
            const uint fs = rowBegin + (term >> 2u);
            const float4 part = BlockMul(GalBlocksIn[fs], UnpackTurn(GalFrameWIn[GalColsIn[fs]][term & 3u]));
            parts[i] = (first + i < end) ? part : float4(0.0f, 0.0f, 0.0f, 0.0f);
        }

        [unroll]
        for (uint j = 0u; j < k_ProductBatch; ++j)
        {
            acc += parts[j];
        }
    }

    ApBlocksOut[s] = acc;
}

// One block of the coarse operator per thread: A_c[I, J] = sum over the restriction entries (a, q) of row I of
// W[a, q]^T (A P)[a, J]. Bound on the coarse level; the Fine* slots are the level below. The host lists the terms in the
// order of the restriction row, so the sum order is fixed.
[shader("compute")]
[numthreads(64, 1, 1)]
void GalRapCS(uint3 tid : SV_DispatchThreadID)
{
    const uint s = tid.x;

    if (s >= GalRowStartIn[Uniforms.CellCount])
    {
        return;
    }

    const uint row = GalRowOfIn[s];
    float4 acc = float4(0.0f, 0.0f, 0.0f, 0.0f);

    if (IsLand(row))
    {
        const uint gatherBegin = RestrictStartIn[row];
        const uint begin = RapTermStartIn[s];
        const uint end = RapTermStartIn[s + 1u];

        for (uint first = begin; first < end; first += k_ProductBatch)
        {
            float4 parts[k_ProductBatch];

            [unroll]
            for (uint i = 0u; i < k_ProductBatch; ++i)
            {
                const uint at = min(first + i, end - 1u);
                const uint term = (RapTermsIn[at >> 1u] >> (16u * (at & 1u))) & 65535u;
                const uint entry = RestrictListIn[gatherBegin + (term >> 8u)];
                const uint a = entry / 4u;
                const uint turn = FineGalFrameWIn[a][entry & 3u];
                const float4 part = BlockMul(BlockTranspose(UnpackTurn(turn)), FineApBlocksIn[FineApRowStartIn[a] + (term & 255u)]);
                // a block of an ocean row of A P is never written
                parts[i] = (first + i < end && turn != 0u) ? part : float4(0.0f, 0.0f, 0.0f, 0.0f);
            }

            [unroll]
            for (uint j = 0u; j < k_ProductBatch; ++j)
            {
                acc += parts[j];
            }
        }
    }

    GalBlocksRW[s] = acc;
}

// The l1 smoother block of each row, once per setup: the inverse of D + diag(sum over the off-diagonal blocks of the
// row of |a_ij|, per scalar row), D the diagonal block (Baker, Falgout, Kolev and Yang 2011). README,
// "Velocity Solver".
// On a coarse level the own block of a tiny stiff island can be negative. It then cancels the sum, and the smoother
// divides by almost zero. Such a row takes its sums alone. The share is the determinant over the product of the two row
// sums: 0.57 and more in healthy rows, 0.25 and less in rows that stop the solver (continuum HISTORY.md, C-MG-12).
internal static const float k_GalMinSmoothShare = 0.4f;

[shader("compute")]
[numthreads(256, 1, 1)]
void GalSmoothInvCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    if (!IsLand(idx))
    {
        GalSmoothInvOut[idx] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    const uint begin = GalRowStartIn[idx];
    const uint end = GalRowStartIn[idx + 1u];
    float2 rowAbs = float2(0.0f, 0.0f);

    for (uint s = begin + 1u; s < end; ++s)
    {
        const float4 m = GalBlocksIn[s];
        const float land = IsLand(GalColsIn[s]) ? 1.0f : 0.0f;
        rowAbs += land * float2(abs(m.x) + abs(m.y), abs(m.z) + abs(m.w));
    }

    const float4 d = GalBlocksIn[begin];
    const float4 withOwn = float4(d.x + rowAbs.x, d.y, d.z, d.w + rowAbs.y);
    const float2 rowSum = rowAbs + float2(abs(d.x) + abs(d.y), abs(d.z) + abs(d.w));
    const bool isSound = withOwn.x * withOwn.w - withOwn.y * withOwn.z > k_GalMinSmoothShare * rowSum.x * rowSum.y;
    GalSmoothInvOut[idx] = BlockInverse(isSound ? withOwn : float4(rowSum.x, 0.0f, 0.0f, rowSum.y));
}

// Lanes per row in GalResidualCS (SphereConstants.hpp k_GalRowLanes); a power of two that divides the subgroup size
static const uint k_GalRowLanes = 8u;

// (A x)_idx in idx's frame from the 16-bit blocks, without the row scale, summed over the k_GalRowLanes lanes of the
// row: lane j takes slots begin + j, begin + j + k_GalRowLanes, ..., so that a wave reads consecutive blocks. Every
// lane of the wave must call it (the shuffles), with land false for an invalid or ocean row.
internal float2 GalRowProduct(uint idx, uint lane, bool land)
{
    float2 ax = float2(0.0f, 0.0f);

    if (land)
    {
        const uint end = GalRowStartIn[idx + 1u];

        for (uint s = GalRowStartIn[idx] + lane; s < end; s += k_GalRowLanes)
        {
            const uint2 packed = GalBlocksHIn[s];
            const float4 block = float4(f16tof32(packed.x), f16tof32(packed.x >> 16u), f16tof32(packed.y), f16tof32(packed.y >> 16u));
            ax += BlockMulVec(block, SweepXIn[GalColsIn[s]]);
        }
    }

    [unroll]
    for (uint offset = k_GalRowLanes / 2u; offset > 0u; offset /= 2u)
    {
        ax += WaveReadLaneAt(ax, WaveGetLaneIndex() ^ offset);
    }

    return ax;
}

// r = b - A x with the assembled blocks, before the restriction (k_GalRowLanes lanes per row)
[shader("compute")]
[numthreads(256, 1, 1)]
void GalResidualCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x / k_GalRowLanes;
    const uint lane = tid.x % k_GalRowLanes;
    const bool land = idx < Uniforms.CellCount && IsLand(idx);
    const float2 ax = GalRowProduct(idx, lane, land);

    if (!land || lane != 0u)
    {
        return;
    }

    MgROut[idx] = MgBIn[idx] - GalRowScaleIn[idx] * ax;
}

// One smoother sweep, x + omega S^-1 (b - A x), S the l1 smoother block (k_GalRowLanes lanes per row)
[shader("compute")]
[numthreads(256, 1, 1)]
void GalSweepCS(uint3 tid : SV_DispatchThreadID, uniform float omega)
{
    const uint idx = tid.x / k_GalRowLanes;
    const uint lane = tid.x % k_GalRowLanes;
    const bool land = idx < Uniforms.CellCount && IsLand(idx);
    const float2 ax = GalRowProduct(idx, lane, land);

    if (!land || lane != 0u)
    {
        return;
    }

    const float2 resid = MgBIn[idx] - GalRowScaleIn[idx] * ax;
    SweepXOut[idx] = SweepXIn[idx] + omega * BlockMulVec(GalSmoothInvIn[idx], resid);
}

// The first sweep of a V-cycle level. It starts from x = 0, so A x is zero and it reads no matrix: x = omega S^-1 b.
[shader("compute")]
[numthreads(256, 1, 1)]
void GalFirstSweepCS(uint3 tid : SV_DispatchThreadID, uniform float omega)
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

    SweepXOut[idx] = omega * BlockMulVec(GalSmoothInvIn[idx], MgBIn[idx]);
}

// The 16-bit copy of one row's blocks for GalResidualCS: each block divided by the row's largest magnitude. This
// copy only preconditions; R A P and the smoother blocks read the float blocks.
[shader("compute")]
[numthreads(256, 1, 1)]
void GalPackHalfCS(uint3 tid : SV_DispatchThreadID)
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

    const uint begin = GalRowStartIn[idx];
    const uint end = GalRowStartIn[idx + 1u];
    float rowMax = 0.0f;

    for (uint s = begin; s < end; ++s)
    {
        const float4 m = abs(GalBlocksIn[s]);
        rowMax = max(rowMax, max(max(m.x, m.y), max(m.z, m.w)));
    }

    const float scale = (rowMax > 0.0f) ? rowMax : 1.0f;
    const float invScale = 1.0f / scale;
    GalRowScaleOut[idx] = scale;

    for (uint s = begin; s < end; ++s)
    {
        const float4 m = GalBlocksIn[s] * invScale;
        GalBlocksHOut[s] = uint2(f32tof16(m.x) | (f32tof16(m.y) << 16u), f32tof16(m.z) | (f32tof16(m.w) << 16u));
    }
}

// Coarsest level (order 1, 48 cells, 96 unknowns). The setup inverts the matrix once (GalInvertCS); each V-cycle then
// applies the inverse (GalDirectCS). Rows of ocean cells are the identity.
// Gauss-Jordan inversion in place with partial pivoting (one workgroup) via shared SolverDirectInvert.
[shader("compute")]
[numthreads(256, 1, 1)]
void GalInvertCS(uint3 gtid : SV_GroupThreadID)
{
    const uint lane = gtid.x;
    SolverDirectZero96(lane);

    for (uint cell = lane; cell < k_SolverDirectCells; cell += k_SolverDirectThreads)
    {
        const uint r0 = 2u * cell;

        if (!IsLand(cell))
        {
            SolverDirectSet96(r0, r0, 1.0f);
            SolverDirectSet96(r0 + 1u, r0 + 1u, 1.0f);
            continue;
        }

        for (uint s = GalRowStartIn[cell]; s < GalRowStartIn[cell + 1u]; ++s)
        {
            const uint c0 = 2u * GalColsIn[s];
            const float4 m = GalBlocksIn[s];
            SolverDirectAdd96(r0, c0, m.x);
            SolverDirectAdd96(r0, c0 + 1u, m.y);
            SolverDirectAdd96(r0 + 1u, c0, m.z);
            SolverDirectAdd96(r0 + 1u, c0 + 1u, m.w);
        }
    }

    SolverDirectInvertAndStore96(GalInverseOut, lane);
}

// x = A^-1 b on the coarsest level, in the cells' tangent frames
[shader("compute")]
[numthreads(256, 1, 1)]
void GalDirectCS(uint3 gtid : SV_GroupThreadID)
{
    const uint lane = gtid.x;

    if (lane < k_SolverDirectCells)
    {
        const float2 b = IsLand(lane) ? MgBIn[lane] : float2(0.0f, 0.0f);
        SolverDirectSetRhs96(2u * lane, b.x);
        SolverDirectSetRhs96(2u * lane + 1u, b.y);
    }

    GroupMemoryBarrierWithGroupSync();

    if (lane < k_SolverDirectCells)
    {
        const float2 x = float2(SolverDirectApplyRow96(GalInverseIn, 2u * lane),
                                SolverDirectApplyRow96(GalInverseIn, 2u * lane + 1u));
        MgX[lane] = IsLand(lane) ? x : float2(0.0f, 0.0f);
    }
}
