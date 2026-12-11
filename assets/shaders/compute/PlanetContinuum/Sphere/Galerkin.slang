implementing ContinuumSphere;
__include Sphere.Bindings;
__include Sphere.Common;
__include Sphere.Multigrid;

// =============================================================================
// 10. Galerkin coarse operators (Opus, 2026-12-07)
// =============================================================================
// Level 0 stays matrix-free; its 2x2 blocks are probed once per step (GalProbeSetCS, the operator, GalProbeScatterCS)
// for the smoother's diagonal and for R A P. Coarse levels use the assembled blocks. The design and its tests are in
// applications/PlanetGen/continuum/README.md.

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
        const float w = (CoarseCoeffIn[col].x > 0.0f) ? ProlongWeight(idx, q) : 0.0f;
        GalFrameWOut[idx * 4u + q] = (w > 0.0f) ? FrameChange(ra, CoarseCellPosIn[col].xyz) * w : float4(0.0f, 0.0f, 0.0f, 0.0f);
    }
}

// One block of the coarse operator per thread: A_c[I, J] = sum over the restriction entries (a, q) of row I, the fine
// blocks (a, b) and the prolongation slots q' of b whose target is J, of W[a, q]^T A[a, b] W[b, q']. Bound on the coarse
// level; the Fine* slots are the level below. Each thread owns its block, so the sum order is fixed.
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

            const uint aBegin = FineGalRowStartIn[a];
            const uint aEnd = FineGalRowStartIn[a + 1u];

            for (uint fs = aBegin; fs < aEnd; ++fs)
            {
                const uint b = FineGalColsIn[fs];
                const uint4 src = FineProlongIdxIn[b];

                [unroll]
                for (uint q = 0u; q < 4u; ++q)
                {
                    if (src[q] == col)
                    {
                        acc += BlockMul(BlockMul(left, FineGalBlocksIn[fs]), FineGalFrameWIn[b * 4u + q]);
                    }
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

// Coarse levels: r = b - A x with the assembled blocks
[shader("compute")]
[numthreads(256, 1, 1)]
void GalResidualCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    if (CellCoeffIn[idx].x <= 0.0f)
    {
        MgROut[idx] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    const float3 r = CellPosIn[idx].xyz;
    float2 acc = ToFrame(r, MgBIn[idx].xyz);
    const uint begin = GalRowStartIn[idx];
    const uint end = GalRowStartIn[idx + 1u];

    for (uint s = begin; s < end; ++s)
    {
        const uint col = GalColsIn[s];
        acc -= BlockMulVec(GalBlocksIn[s], ToFrame(CellPosIn[col].xyz, MgXIn[col].xyz));
    }

    MgROut[idx] = float4(FromFrame(r, acc), 0.0f);
}

// Coarse levels: x += omega B S^-1 B^T r, S the l1 smoother block
[shader("compute")]
[numthreads(256, 1, 1)]
void GalUpdateCS(uint3 tid : SV_DispatchThreadID, uniform float omega)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    if (CellCoeffIn[idx].x <= 0.0f)
    {
        MgX[idx] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    const float3 r = CellPosIn[idx].xyz;
    const float2 dx = BlockMulVec(GalSmoothInvIn[idx], ToFrame(r, MgRIn[idx].xyz));
    MgX[idx] = float4(MgX[idx].xyz + omega * FromFrame(r, dx), 0.0f);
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
