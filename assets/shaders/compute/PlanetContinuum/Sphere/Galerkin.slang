implementing ContinuumSphere;
__include Sphere.Bindings;
__include Sphere.Common;
__include Sphere.Multigrid;

// =============================================================================
// 10. Galerkin coarse operators (Opus, 2026-12-07)
// =============================================================================
// Level 0 stays matrix-free; its 2x2 blocks are built once per step for the smoother's diagonal and for R A P, by
// GalAssembleL0CS (the default) or by probes (GalProbeSetCS, the operator, GalProbeScatterCS). Coarse levels use the
// assembled blocks. The design and its tests are in applications/PlanetGen/continuum/README.md.

// Rows of the 2x2 block packed (m00, m01, m10, m11)
internal float2 BlockMulVec(float4 m, float2 v)
{
    return float2(m.x * v.x + m.y * v.y, m.z * v.x + m.w * v.y);
}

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

// One edge's stress map, M v = n (alpha n.v + gamma t.v) + t (beta t.v + delta n.v), with n and t in the row cell's
// frame (rowN, rowT) for the output side
struct GalEdgeMap
{
    float3 n;
    float3 t;
    float2 rowN;
    float2 rowT;
    float alpha;
    float beta;
    float gamma;
    float delta;
};

internal float2 GalEdgeMapApply(GalEdgeMap m, float nv, float tv)
{
    return m.rowN * (m.alpha * nv + m.gamma * tv) + m.rowT * (m.beta * tv + m.delta * nv);
}

// Adds scale * B_row^T M (P B_col) to block (row, col). nIn and tIn are n and t after the input projection P (the
// identity for the chord term, the gradient cell's tangent projection for the gradient term). An ocean column stays
// zero, as a probe vector is zero there.
internal void GalAddColumn(uint begin, uint end, uint col, GalEdgeMap m, float3 nIn, float3 tIn, float scale)
{
    if (!LandSelf(CellLandIn[col]))
    {
        return;
    }

    float3 b1;
    float3 b2;
    BuildTangentBasis(CellPosIn[col].xyz, b1, b2);
    const float2 c0 = scale * GalEdgeMapApply(m, dot(nIn, b1), dot(tIn, b1));
    const float2 c1 = scale * GalEdgeMapApply(m, dot(nIn, b2), dot(tIn, b2));

    for (uint s = begin; s < end; ++s)
    {
        if (GalColsIn[s] == col)
        {
            GalBlocksRW[s] += float4(c0.x, c1.x, c0.y, c1.y);
            return;
        }
    }
}

// Adds the terms of scale * M EvalCellGradAlong(c, t): the cell gradient of land cell c, along t, is
// P_c sum_k h_k (x_nb - x_c) with h_k = 0.5 invArea_c len_k (n_out_k . P_c t) (PtCellGradCS)
internal void GalAddGradTerms(uint begin, uint end, uint c, GalEdgeMap m, float scale)
{
    const float4 cellPos = CellPosIn[c];
    float3 b1;
    float3 b2;
    BuildTangentBasis(cellPos.xyz, b1, b2);
    const float3 tc = b1 * dot(m.t, b1) + b2 * dot(m.t, b2);
    const float3 nc = b1 * dot(m.n, b1) + b2 * dot(m.n, b2);
    const uint4 packedEdges = CellEdgesIn[c];
    const uint4 nbrs = CellNbrsIn[c];
    const uint land = CellLandIn[c];
    float hSum = 0.0f;

    [unroll]
    for (uint k = 0u; k < 4u; ++k)
    {
        if (!LandNbr(land, k))
        {
            continue;
        }

        const uint packed = packedEdges[k];
        const uint eIdx = UnpackEdgeIdx(packed);
        const uint nb = nbrs[k];
        const float4 nLen = EdgeNormalLenIn[eIdx];
        const float h = 0.5f * cellPos.w * nLen.w * dot(nLen.xyz * UnpackEdgeSign(packed), tc);
        GalAddColumn(begin, end, nb, m, nc, tc, scale * h);
        hSum += h;
    }

    GalAddColumn(begin, end, c, m, nc, tc, -scale * hSum);
}

// The level 0 blocks assembled directly, one thread per row: the same operator as PtCellGradCS, PtEdgeTractionCS and
// ApplyOpCS, differentiated by hand (applications/PlanetGen/continuum/README.md, "Direct assembly"). It replaces the
// probes.
[shader("compute")]
[numthreads(256, 1, 1)]
void GalAssembleL0CS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const uint begin = GalRowStartIn[idx];
    const uint end = GalRowStartIn[idx + 1u];

    for (uint s = begin; s < end; ++s)
    {
        GalBlocksRW[s] = float4(0.0f, 0.0f, 0.0f, 0.0f);
    }

    const float4 coeff = CellCoeffIn[idx];

    if (coeff.x <= 0.0f)
    {
        return;
    }

    for (uint s = begin; s < end; ++s)
    {
        if (GalColsIn[s] == idx)
        {
            GalBlocksRW[s] += float4(coeff.y, 0.0f, 0.0f, coeff.y);
        }
    }

    const float4 cellPos = CellPosIn[idx];
    float3 rowB1;
    float3 rowB2;
    BuildTangentBasis(cellPos.xyz, rowB1, rowB2);
    const uint4 packedEdges = CellEdgesIn[idx];

    [unroll]
    for (uint k = 0u; k < 4u; ++k)
    {
        const uint packed = packedEdges[k];
        const uint eIdx = UnpackEdgeIdx(packed);
        const uint2 cells = EdgeCellsIn[eIdx];
        const float4 coeffA = CellCoeffIn[cells.x];
        const float4 coeffB = CellCoeffIn[cells.y];

        if (coeffA.x <= 0.0f || coeffB.x <= 0.0f)
        {
            continue;
        }

        // The edge geometry of PtEdgeTractionCS
        const float cEdge = HarmonicEdgeCoeff(coeffA.z, coeffB.z);
        const float4 nLen = EdgeNormalLenIn[eIdx];
        const float4 midDist = EdgeMidDistIn[eIdx];
        const float3 nVec = nLen.xyz;
        const float3 mVec = midDist.xyz;
        const float3 tVec = cross(mVec, nVec);
        const float3 rA = CellPosIn[cells.x].xyz;
        const float3 rB = CellPosIn[cells.y].xyz;
        const float3 chordTang = ProjectTangent(rB - rA, mVec);
        const float3 eAB = chordTang / max(length(chordTang), k_SmallEps);
        const float cN = max(dot(eAB, nVec), 0.5f);
        const float cT = dot(eAB, tVec);
        const float lc = nLen.w * cEdge;

        // Row term: -invArea * sgn * traction
        const float scale = -cellPos.w * UnpackEdgeSign(packed);

        GalEdgeMap m;
        m.n = nVec;
        m.t = tVec;
        m.rowN = float2(dot(nVec, rowB1), dot(nVec, rowB2));
        m.rowT = float2(dot(tVec, rowB1), dot(tVec, rowB2));

        // Chord term: traction = lc ((4 / cN) n n^T + (1 / cN) t t^T) (x_B - x_A) / dist
        m.alpha = 4.0f * lc / cN;
        m.beta = lc / cN;
        m.gamma = 0.0f;
        m.delta = 0.0f;
        const float chordScale = scale / max(midDist.w, k_SmallEps);
        GalAddColumn(begin, end, cells.y, m, nVec, tVec, chordScale);
        GalAddColumn(begin, end, cells.x, m, nVec, tVec, -chordScale);

        // Tangential term: traction = lc (-(4 cT / cN) n n^T + 2 n t^T - (cT / cN) t t^T + t n^T) dV/dt, with
        // dV/dt = 0.5 (grad_A t + grad_B t)
        m.alpha = -4.0f * lc * cT / cN;
        m.beta = -lc * cT / cN;
        m.gamma = 2.0f * lc;
        m.delta = lc;
        GalAddGradTerms(begin, end, cells.x, m, 0.5f * scale);
        GalAddGradTerms(begin, end, cells.y, m, 0.5f * scale);
    }
}

internal float4 BlockTranspose(float4 m)
{
    return float4(m.x, m.z, m.y, m.w);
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

    [unroll]
    for (uint q = 0u; q < 4u; ++q)
    {
        const uint col = src[q];
        const float w = (CoarseCellCoeffIn[col].x > 0.0f) ? ProlongWeight(idx, q) : 0.0f;
        GalFrameWOut[idx * 4u + q] = (w > 0.0f) ? FrameChange(ra, CoarseCellPosIn[col].xyz) * w : float4(0.0f, 0.0f, 0.0f, 0.0f);
    }
}

// One block of A P per thread, bound on the fine level: (A P)[a, J] = sum over the blocks (a, b) of row a and the
// prolongation slots q of b whose target is J, of A[a, b] W[b, q]. The thread owns its block, so the sum order is fixed.
[shader("compute")]
[numthreads(64, 1, 1)]
void GalApCS(uint3 tid : SV_DispatchThreadID)
{
    const uint s = tid.x;

    if (s >= ApRowStartIn[Uniforms.CellCount])
    {
        return;
    }

    const uint a = ApRowOfIn[s];
    const uint col = ApColsIn[s];
    const uint begin = GalRowStartIn[a];
    const uint end = GalRowStartIn[a + 1u];
    float4 acc = float4(0.0f, 0.0f, 0.0f, 0.0f);

    for (uint fs = begin; fs < end; ++fs)
    {
        const uint b = GalColsIn[fs];
        const uint4 src = ProlongIdxIn[b];

        [unroll]
        for (uint q = 0u; q < 4u; ++q)
        {
            if (src[q] == col)
            {
                acc += BlockMul(GalBlocksIn[fs], GalFrameWIn[b * 4u + q]);
            }
        }
    }

    ApBlocksOut[s] = acc;
}

// One block of the coarse operator per thread: A_c[I, J] = sum over the restriction entries (a, q) of row I of
// W[a, q]^T (A P)[a, J]. Bound on the coarse level; the Fine* slots are the level below. Each thread owns its block,
// so the sum order is fixed.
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
    const uint col = GalColsIn[s];
    float4 acc = float4(0.0f, 0.0f, 0.0f, 0.0f);

    if (CellCoeffIn[row].x > 0.0f)
    {
        const uint rBegin = RestrictStartIn[row];
        const uint rEnd = RestrictStartIn[row + 1u];

        for (uint e = rBegin; e < rEnd; ++e)
        {
            const uint2 entry = RestrictListIn[e];
            const uint a = entry.x;
            const float4 left = BlockTranspose(FineGalFrameWIn[a * 4u + entry.y]);

            if (all(left == float4(0.0f, 0.0f, 0.0f, 0.0f)))
            {
                continue;
            }

            // The columns of a row of A P ascend; stop at the first one past col
            const uint aBegin = FineApRowStartIn[a];
            const uint aEnd = FineApRowStartIn[a + 1u];

            for (uint t = aBegin; t < aEnd; ++t)
            {
                const uint apCol = FineApColsIn[t];

                if (apCol >= col)
                {
                    if (apCol == col)
                    {
                        acc += BlockMul(left, FineApBlocksIn[t]);
                    }

                    break;
                }
            }
        }
    }

    GalBlocksRW[s] = acc;
}

// The l1 smoother block of each row, once per setup: the inverse of D + diag(sum over the off-diagonal blocks of the
// row of |a_ij|, per scalar row), D the diagonal block (Baker, Falgout, Kolev and Yang 2011). README, "Smoother".
[shader("compute")]
[numthreads(256, 1, 1)]
void GalSmoothInvCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    if (CellCoeffIn[idx].x <= 0.0f)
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
        const float land = (CellCoeffIn[GalColsIn[s]].x > 0.0f) ? 1.0f : 0.0f;
        rowAbs += land * float2(abs(m.x) + abs(m.y), abs(m.z) + abs(m.w));
    }

    const float4 d = GalBlocksIn[begin];
    GalSmoothInvOut[idx] = BlockInverse(float4(d.x + rowAbs.x, d.y, d.z, d.w + rowAbs.y));
}

// Level 0 smoother: x += omega B S^-1 B^T (b - A x), S the l1 smoother block (GalSmoothInvCS). The edge tractions of x
// come from the two passes before this one.
[shader("compute")]
[numthreads(256, 1, 1)]
void GalJacobiFineCS(uint3 tid : SV_DispatchThreadID, uniform float omega)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float4 coeff = CellCoeffIn[idx];

    if (coeff.x <= 0.0f)
    {
        MgX[idx] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    const float4 cellPos = CellPosIn[idx];
    const float3 x = MgX[idx].xyz;
    const float3 ax = coeff.y * x - CellDivTau(idx, cellPos.xyz, cellPos.w);
    const float2 r = ToFrame(cellPos.xyz, MgBIn[idx].xyz - ax);
    const float2 dx = BlockMulVec(GalSmoothInvIn[idx], r);
    MgX[idx] = float4(ProjectTangent(x + omega * FromFrame(cellPos.xyz, dx), cellPos.xyz), 0.0f);
}

// Lanes per row in GalResidualCS (SphereConstants.hpp k_GalRowLanes); a power of two that divides the subgroup size
static const uint k_GalRowLanes = 8u;

// Coarse levels: x in each cell's frame, so that GalResidualCS gathers 8 bytes per column and builds no basis
[shader("compute")]
[numthreads(256, 1, 1)]
void GalToFrameCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    GalXFOut[idx] = ToFrame(CellPosIn[idx].xyz, MgXIn[idx].xyz);
}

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
            ax += BlockMulVec(block, GalXFIn[GalColsIn[s]]);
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
    const bool valid = idx < Uniforms.CellCount;
    const bool land = valid && (CellCoeffIn[idx].x > 0.0f);
    const float2 ax = GalRowProduct(idx, lane, land);

    if (!valid || lane != 0u)
    {
        return;
    }

    if (!land)
    {
        MgROut[idx] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    const float3 r = CellPosIn[idx].xyz;
    MgROut[idx] = float4(FromFrame(r, ToFrame(r, MgBIn[idx].xyz) - GalRowScaleIn[idx] * ax), 0.0f);
}

// One smoother sweep, x += omega B S^-1 (b - A x) in the frame, S the l1 smoother block (k_GalRowLanes lanes per row).
// A x reads the frame copy GalXF of the old x, so writing MgX in the same pass is safe.
[shader("compute")]
[numthreads(256, 1, 1)]
void GalSweepCS(uint3 tid : SV_DispatchThreadID, uniform float omega)
{
    const uint idx = tid.x / k_GalRowLanes;
    const uint lane = tid.x % k_GalRowLanes;
    const bool valid = idx < Uniforms.CellCount;
    const bool land = valid && (CellCoeffIn[idx].x > 0.0f);
    const float2 ax = GalRowProduct(idx, lane, land);

    if (!valid || lane != 0u)
    {
        return;
    }

    if (!land)
    {
        MgX[idx] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    const float3 r = CellPosIn[idx].xyz;
    const float2 resid = ToFrame(r, MgBIn[idx].xyz) - GalRowScaleIn[idx] * ax;
    const float2 dx = BlockMulVec(GalSmoothInvIn[idx], resid);
    MgX[idx] = float4(MgX[idx].xyz + omega * FromFrame(r, dx), 0.0f);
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
static const uint k_GalDirectCells = 48u;
static const uint k_GalDirectN = 2u * k_GalDirectCells;
static const uint k_GalDirectThreads = 256u;
groupshared float g_Dense[k_GalDirectN * k_GalDirectN];
groupshared uint g_PivotRow[k_GalDirectN];
groupshared float g_DirectB[k_GalDirectN];

// Gauss-Jordan inversion in place with partial pivoting (one workgroup); the row swaps are undone as column swaps at
// the end, in reverse order
[shader("compute")]
[numthreads(256, 1, 1)]
void GalInvertCS(uint3 gtid : SV_GroupThreadID)
{
    const uint lane = gtid.x;
    const uint n = k_GalDirectN;

    for (uint e = lane; e < n * n; e += k_GalDirectThreads)
    {
        g_Dense[e] = 0.0f;
    }

    GroupMemoryBarrierWithGroupSync();

    for (uint cell = lane; cell < k_GalDirectCells; cell += k_GalDirectThreads)
    {
        const uint r0 = 2u * cell;

        if (CellCoeffIn[cell].x <= 0.0f)
        {
            g_Dense[r0 * n + r0] = 1.0f;
            g_Dense[(r0 + 1u) * n + r0 + 1u] = 1.0f;
            continue;
        }

        for (uint s = GalRowStartIn[cell]; s < GalRowStartIn[cell + 1u]; ++s)
        {
            const uint c0 = 2u * GalColsIn[s];
            const float4 m = GalBlocksIn[s];
            g_Dense[r0 * n + c0] += m.x;
            g_Dense[r0 * n + c0 + 1u] += m.y;
            g_Dense[(r0 + 1u) * n + c0] += m.z;
            g_Dense[(r0 + 1u) * n + c0 + 1u] += m.w;
        }
    }

    GroupMemoryBarrierWithGroupSync();

    for (uint k = 0u; k < n; ++k)
    {
        if (lane == 0u)
        {
            uint best = k;
            float bestAbs = abs(g_Dense[k * n + k]);

            for (uint i = k + 1u; i < n; ++i)
            {
                const float v = abs(g_Dense[i * n + k]);

                if (v > bestAbs)
                {
                    bestAbs = v;
                    best = i;
                }
            }

            g_PivotRow[k] = best;
        }

        GroupMemoryBarrierWithGroupSync();
        const uint pivot = g_PivotRow[k];

        if (pivot != k)
        {
            for (uint j = lane; j < n; j += k_GalDirectThreads)
            {
                const float t = g_Dense[k * n + j];
                g_Dense[k * n + j] = g_Dense[pivot * n + j];
                g_Dense[pivot * n + j] = t;
            }
        }

        GroupMemoryBarrierWithGroupSync();
        const float diag = g_Dense[k * n + k];
        const float invDiag = (abs(diag) > k_TinyEps) ? 1.0f / diag : 0.0f;
        GroupMemoryBarrierWithGroupSync();

        // the pivot row: scaled, with the pivot replaced by its inverse
        for (uint j = lane; j < n; j += k_GalDirectThreads)
        {
            g_Dense[k * n + j] = (j == k) ? invDiag : g_Dense[k * n + j] * invDiag;
        }

        GroupMemoryBarrierWithGroupSync();

        // the other rows, outside column k: a[i][j] -= a[i][k] a[k][j]
        for (uint e = lane; e < n * n; e += k_GalDirectThreads)
        {
            const uint i = e / n;
            const uint j = e % n;

            if (i != k && j != k)
            {
                g_Dense[e] -= g_Dense[i * n + k] * g_Dense[k * n + j];
            }
        }

        GroupMemoryBarrierWithGroupSync();

        // column k of the other rows: -a[i][k] / pivot
        for (uint i = lane; i < n; i += k_GalDirectThreads)
        {
            if (i != k)
            {
                g_Dense[i * n + k] = -g_Dense[i * n + k] * invDiag;
            }
        }

        GroupMemoryBarrierWithGroupSync();
    }

    for (uint step = 0u; step < n; ++step)
    {
        const uint l = n - 1u - step;
        const uint p = g_PivotRow[l];

        if (p != l)
        {
            for (uint i = lane; i < n; i += k_GalDirectThreads)
            {
                const float t = g_Dense[i * n + l];
                g_Dense[i * n + l] = g_Dense[i * n + p];
                g_Dense[i * n + p] = t;
            }
        }

        GroupMemoryBarrierWithGroupSync();
    }

    for (uint e = lane; e < n * n; e += k_GalDirectThreads)
    {
        GalInverseOut[e] = g_Dense[e];
    }
}

// x = A^-1 b on the coarsest level, in the cells' tangent frames
[shader("compute")]
[numthreads(256, 1, 1)]
void GalDirectCS(uint3 gtid : SV_GroupThreadID)
{
    const uint lane = gtid.x;
    const uint n = k_GalDirectN;

    if (lane < k_GalDirectCells)
    {
        const float2 b = (CellCoeffIn[lane].x > 0.0f) ? ToFrame(CellPosIn[lane].xyz, MgBIn[lane].xyz) : float2(0.0f, 0.0f);
        g_DirectB[2u * lane] = b.x;
        g_DirectB[2u * lane + 1u] = b.y;
    }

    GroupMemoryBarrierWithGroupSync();

    if (lane < k_GalDirectCells)
    {
        float2 x = float2(0.0f, 0.0f);

        for (uint j = 0u; j < n; ++j)
        {
            x.x += GalInverseIn[(2u * lane) * n + j] * g_DirectB[j];
            x.y += GalInverseIn[(2u * lane + 1u) * n + j] * g_DirectB[j];
        }

        const float3 v = (CellCoeffIn[lane].x > 0.0f) ? FromFrame(CellPosIn[lane].xyz, x) : float3(0.0f, 0.0f, 0.0f);
        MgX[lane] = float4(v, 0.0f);
    }
}
