implementing ContinuumSphere;
__include Sphere.Bindings;
__include Sphere.Common;
__include Sphere.Multigrid;
__include Sphere.Galerkin;

// The bottom of the V-cycle in one workgroup: the restriction to order 2 (192 cells), its sweeps, the direct solve of
// order 1 (48 cells) and the way back. As one pass per step these levels take longer to start than to compute. The sums
// run in the same order as in MgRestrictCS, GalSweepCS, GalResidualCS, GalDirectCS and MgProlongAddCS, to the bit.

internal static const uint k_BottomCells = 192u;
internal static const uint k_BottomThreads = 1024u;
internal static const uint k_BottomRounds = ((k_BottomCells * k_GalRowLanes) + k_BottomThreads - 1u) / k_BottomThreads;

groupshared float2 gs_BottomB[k_BottomCells];
groupshared float2 gs_BottomR[k_BottomCells];
groupshared float2 gs_BottomX[2][k_BottomCells]; // the two vectors of a pair of sweeps
groupshared float2 gs_BottomCoarseX[k_SolverDirectCells];

internal float2 BottomRestrictFromFine(uint cell)
{
    const uint end = RestrictStartIn[cell + 1u];
    float2 acc = float2(0.0f, 0.0f);

    for (uint first = RestrictStartIn[cell]; first < end; first += k_RestrictBatch)
    {
        float2 parts[k_RestrictBatch];

        [unroll]
        for (uint i = 0u; i < k_RestrictBatch; ++i)
        {
            const uint entry = RestrictListIn[min(first + i, end - 1u)];
            const float4 turn = UnpackTurn(FineGalFrameWIn[entry / 4u][entry & 3u]);
            const float2 part = BlockMulVec(BlockTranspose(turn), FineMgRIn[entry / 4u]);
            parts[i] = (first + i < end) ? part : float2(0.0f, 0.0f);
        }

        [unroll]
        for (uint j = 0u; j < k_RestrictBatch; ++j)
        {
            acc += parts[j];
        }
    }

    return acc;
}

internal float2 BottomRestrictToCoarse(uint cell)
{
    const uint end = CoarseRestrictStartIn[cell + 1u];
    float2 acc = float2(0.0f, 0.0f);

    for (uint e = CoarseRestrictStartIn[cell]; e < end; ++e)
    {
        const uint entry = CoarseRestrictListIn[e];
        const float4 turn = UnpackTurn(GalFrameWIn[entry / 4u][entry & 3u]);
        acc += BlockMulVec(BlockTranspose(turn), gs_BottomR[entry / 4u]);
    }

    return acc;
}

// GalRowProduct on a groupshared vector
internal float2 BottomRowProduct(uint idx, uint lane, bool land, uint source)
{
    float2 ax = float2(0.0f, 0.0f);

    if (land)
    {
        const uint end = GalRowStartIn[idx + 1u];

        for (uint s = GalRowStartIn[idx] + lane; s < end; s += k_GalRowLanes)
        {
            const uint2 packed = GalBlocksHIn[s];
            const float4 block = float4(f16tof32(packed.x), f16tof32(packed.x >> 16u), f16tof32(packed.y), f16tof32(packed.y >> 16u));
            ax += BlockMulVec(block, gs_BottomX[source][GalColsIn[s]]);
        }
    }

    [unroll]
    for (uint offset = k_GalRowLanes / 2u; offset > 0u; offset /= 2u)
    {
        ax += WaveReadLaneAt(ax, WaveGetLaneIndex() ^ offset);
    }

    return ax;
}

internal void BottomSweep(uint thread, uint source, float omega)
{
    for (uint round = 0u; round < k_BottomRounds; ++round)
    {
        const uint t = (round * k_BottomThreads) + thread;
        const uint idx = t / k_GalRowLanes;
        const uint lane = t % k_GalRowLanes;
        const bool land = idx < k_BottomCells && IsLand(idx);
        const float2 ax = BottomRowProduct(idx, lane, land, source);

        if (land && lane == 0u)
        {
            const float2 resid = gs_BottomB[idx] - GalRowScaleIn[idx] * ax;
            gs_BottomX[1u - source][idx] = gs_BottomX[source][idx] + omega * BlockMulVec(GalSmoothInvIn[idx], resid);
        }
    }

    GroupMemoryBarrierWithGroupSync();
}

internal void BottomResidual(uint thread)
{
    for (uint round = 0u; round < k_BottomRounds; ++round)
    {
        const uint t = (round * k_BottomThreads) + thread;
        const uint idx = t / k_GalRowLanes;
        const uint lane = t % k_GalRowLanes;
        const bool land = idx < k_BottomCells && IsLand(idx);
        const float2 ax = BottomRowProduct(idx, lane, land, 0u);

        if (lane == 0u && idx < k_BottomCells)
        {
            gs_BottomR[idx] = land ? (gs_BottomB[idx] - GalRowScaleIn[idx] * ax) : float2(0.0f, 0.0f);
        }
    }

    GroupMemoryBarrierWithGroupSync();
}

internal void BottomDirectSolve(uint thread)
{
    if (thread < k_SolverDirectCells)
    {
        const bool land = HasLandBit(CoarseLandBitsIn[thread >> 5u], thread);
        const float2 b = land ? BottomRestrictToCoarse(thread) : float2(0.0f, 0.0f);
        SolverDirectSetRhs96(2u * thread, b.x);
        SolverDirectSetRhs96(2u * thread + 1u, b.y);
    }

    GroupMemoryBarrierWithGroupSync();

    if (thread < k_SolverDirectBlock2N)
    {
        const uint cell = thread / 2u;
        const float x = SolverDirectApplyRow96(CoarseGalInverseIn, thread);
        gs_BottomCoarseX[cell][thread & 1u] = HasLandBit(CoarseLandBitsIn[cell >> 5u], cell) ? x : 0.0f;
    }

    GroupMemoryBarrierWithGroupSync();
}

[shader("compute")]
[numthreads(1024, 1, 1)]
void GalBottomCS(uint3 gtid : SV_GroupThreadID, uniform float firstOmega, uniform float secondOmega)
{
    const uint thread = gtid.x;
    const bool isCell = thread < k_BottomCells;
    const bool isLandCell = isCell && IsLand(thread);

    // the restriction, and the first sweep from zero
    if (isCell)
    {
        const float2 b = isLandCell ? BottomRestrictFromFine(thread) : float2(0.0f, 0.0f);
        gs_BottomB[thread] = b;
        gs_BottomX[0][thread] = float2(0.0f, 0.0f);
        gs_BottomX[1][thread] = isLandCell ? firstOmega * BlockMulVec(GalSmoothInvIn[thread], b) : float2(0.0f, 0.0f);
    }

    GroupMemoryBarrierWithGroupSync();
    BottomSweep(thread, 1u, secondOmega);
    BottomResidual(thread);
    BottomDirectSolve(thread);

    if (isLandCell)
    {
        const uint4 src = ProlongIdxIn[thread];
        const uint4 turns = GalFrameWIn[thread];
        float2 e = float2(0.0f, 0.0f);

        [unroll]
        for (uint s = 0u; s < 4u; ++s)
        {
            e += BlockMulVec(UnpackTurn(turns[s]), gs_BottomCoarseX[src[s]]);
        }

        gs_BottomX[0][thread] += e;
    }

    GroupMemoryBarrierWithGroupSync();
    BottomSweep(thread, 0u, firstOmega);
    BottomSweep(thread, 1u, secondOmega);

    if (isLandCell)
    {
        MgX[thread] = gs_BottomX[0][thread];
    }
}
