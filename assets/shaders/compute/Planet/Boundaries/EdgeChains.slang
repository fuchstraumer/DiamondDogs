implementing PlanetLab;
__include Core.Bindings;
__include Core.Types;
__include Core.HEALPix;
__include Boundaries.Classify;

// Edge chains (track E2a): the boundary cells of one plate pair, split where the opening speed changes sign, with an
// ID that persists across steps and a kind with hysteresis. Nothing in the simulation reads them yet; RenderMapCS
// draws them in the boundaries mode. The PlanetGen README ("Edge chains") explains the passes.

// EdgeChainWork: three words per world point
internal static const uint ChainWorkStride = 3u;
internal static const uint ChainWorkParent = 0u;
internal static const uint ChainWorkKey = 1u;
internal static const uint ChainWorkCount = 2u;
internal static const uint ChainNoParent = 0xFFFFFFFFu;

// The key word: low plate (bits 0-4), high plate (bits 5-9), motion class (bits 10-11: 0=transform, 1=opening,
// 2=closing), valid bit (12), low side bit (13: the point's own plate is the low plate), normal speed (bits 16-31)
internal static const uint ChainKeyPairMask = 0x3FFu;
internal static const uint ChainKeyMotionShift = 10u;
internal static const uint ChainKeyMotionMask = 3u << ChainKeyMotionShift;
internal static const uint ChainMotionTransform = 0u;
internal static const uint ChainMotionOpening = 1u;
internal static const uint ChainMotionClosing = 2u;
internal static const uint ChainKeyValidBit = 1u << 12u;
internal static const uint ChainKeyLowSideBit = 1u << 13u;
internal static const uint ChainKeySpeedShift = 16u;
// the normal speed is stored in 1/8 km/My, signed 16 bits
internal static const float ChainSpeedScale = 8.0f;
internal static const int ChainSpeedLimit = 32767;

// EdgeChainScratch: header, sorted roots, rank to slot, accumulators per rank, overlap matrix (rank x slot)
internal static const uint MaxChainRoots = 1024u;
internal static const uint EdgeChainSlots = 256u;
internal static const uint ChainScratchCursor = 0u;
internal static const uint ChainScratchListed = 1u;
internal static const uint ChainScratchRootOverflow = 2u;
internal static const uint ChainScratchSlotted = 3u;
internal static const uint ChainScratchBirths = 4u;
internal static const uint ChainScratchDeaths = 5u;
internal static const uint ChainScratchSplits = 6u;
internal static const uint ChainScratchSlotOverflow = 7u;
internal static const uint ChainScratchKindChanges = 8u;
internal static const uint ChainScratchBoundaryCount = 9u;
internal static const uint ChainRootBase = 16u;
internal static const uint ChainRankSlotBase = ChainRootBase + MaxChainRoots;
internal static const uint ChainAccumBase = ChainRankSlotBase + MaxChainRoots;
internal static const uint ChainAccumStride = 8u;
internal static const uint ChainAccumCells = 0u;
internal static const uint ChainAccumSpeedSum = 1u;
internal static const uint ChainAccumCellsLow = 2u;
internal static const uint ChainAccumOceanLow = 3u;
internal static const uint ChainAccumOceanHigh = 4u;
internal static const uint ChainAccumAgeLow = 5u;
internal static const uint ChainAccumAgeHigh = 6u;
internal static const uint ChainAccumPair = 7u;
internal static const uint ChainMatrixBase = ChainAccumBase + MaxChainRoots * ChainAccumStride;

// EdgeChainState: 16 words per slot
internal static const uint ChainStateStride = 16u;
internal static const uint ChainStateKind = 0u;
internal static const uint ChainStatePair = 1u;
internal static const uint ChainStateCandidateKind = 2u;
internal static const uint ChainStateCandidateSinceMy = 3u;
internal static const uint ChainStateKindSinceMy = 4u;
internal static const uint ChainStateBornMy = 5u;
internal static const uint ChainStateCells = 6u;
internal static const uint ChainStateMeanSpeed = 7u;
internal static const uint ChainStatePolarity = 8u;
internal static const uint ChainStateRoot = 9u;
internal static const uint ChainStateParentSlot = 10u;

internal static const uint ChainKindFree = 0u;
internal static const uint ChainKindNew = 1u;
internal static const uint ChainKindRidge = 2u;
internal static const uint ChainKindTrench = 3u;
internal static const uint ChainKindTransform = 4u;

// Polarity: which side goes down at a trench (recorded for E3, not read yet)
internal static const uint ChainPolarityUnknown = 0u;
internal static const uint ChainPolarityLowDown = 1u;
internal static const uint ChainPolarityHighDown = 2u;
// one side must have this much more ocean (as a fraction of its cells) to win the polarity without the age test
internal static const float ChainPolarityOceanMargin = 0.1f;

internal static const uint ChainNoSlot = 0xFFFFu;
// EdgeChainSlot and the rank slot table: slot + 1 in the low 16 bits (0 = no slot), the chain kind in the high 16
internal static const uint ChainSlotMask = 0xFFFFu;
internal static const uint ChainSlotKindShift = 16u;
internal static const uint ChainDecideThreads = 256u;

groupshared uint ChainSortKeys[MaxChainRoots];
groupshared uint ChainBestSlot[MaxChainRoots];
groupshared uint ChainBestCount[MaxChainRoots];
groupshared uint ChainRankSlot[MaxChainRoots];
groupshared uint ChainSlotOwner[EdgeChainSlots];
groupshared uint ChainSlotPair[EdgeChainSlots];
groupshared uint ChainInitGroupCount;
groupshared uint ChainInitGroupBase;

internal static const uint ChainSlotOwnerNone = 0u;
internal static const uint ChainSlotOwnerBirth = 0xFFFFFFFFu;
internal static const uint ChainSlotPairFree = 0xFFFFFFFFu;


bool IsChainKey(uint key)
{
    return (key & ChainKeyValidBit) != 0u;
}

int ChainKeySpeed(uint key)
{
    return int(key) >> int(ChainKeySpeedShift);
}

// The opening speed (km/My) of the pair (low, high) at a boundary point: the relative velocity of high against low,
// along the normal of the chain. The normal comes from the chain's own shape (the principal axis of the same-pair
// boundary points in the 5 x 5 square), and points from the low plate's side to the high plate's side.
float ChainOpeningSpeed(uint point, uint low, uint high)
{
    const uint order = Globals.StepFrame.HealpixOrder;
    const float3 position = HealpixPixToVec(point, order);
    uint baseFace;
    int faceX;
    int faceY;
    HealpixDecode(point, order, baseFace, faceX, faceY);

    const float3 axis = (abs(position.z) < 0.9f) ? float3(0.0f, 0.0f, 1.0f) : float3(1.0f, 0.0f, 0.0f);
    const float3 east = normalize(cross(axis, position));
    const float3 north = cross(position, east);

    float3 sumLow = float3(0.0f, 0.0f, 0.0f);
    float3 sumHigh = float3(0.0f, 0.0f, 0.0f);
    uint countLow = 0u;
    uint countHigh = 0u;
    float sumX = 0.0f;
    float sumY = 0.0f;
    float sumXX = 0.0f;
    float sumXY = 0.0f;
    float sumYY = 0.0f;
    uint countChain = 0u;

    for (int deltaY = -k_BoundaryNormalRadius; deltaY <= k_BoundaryNormalRadius; ++deltaY)
    {
        for (int deltaX = -k_BoundaryNormalRadius; deltaX <= k_BoundaryNormalRadius; ++deltaX)
        {
            const int neighbor = HealpixNeighbor(baseFace, faceX, faceY, deltaX, deltaY, order);

            if (neighbor < 0)
            {
                continue;
            }

            const int neighborPlate = LoadBoundaryPlate(uint(neighbor));
            const float3 neighborPosition = HealpixPixToVec(uint(neighbor), order);

            if (neighborPlate == int(low))
            {
                sumLow += neighborPosition;
                countLow += 1u;
            }
            else if (neighborPlate == int(high))
            {
                sumHigh += neighborPosition;
                countHigh += 1u;
            }
            else
            {
                continue;
            }

            const uint raw = uint(BoundaryClassRawIn.Load(uint(neighbor)));
            const int neighborOther = int((raw >> k_BoundaryOtherPlateShift) & 31u);
            const bool onPair = (raw & k_BoundaryClassMask) != k_BoundaryNone &&
                                (neighborOther == int(low) || neighborOther == int(high));

            if (onPair)
            {
                const float3 offset = neighborPosition - position;
                const float x = dot(offset, east);
                const float y = dot(offset, north);
                sumX += x;
                sumY += y;
                sumXX += x * x;
                sumXY += x * y;
                sumYY += y * y;
                countChain += 1u;
            }
        }
    }

    // with one side missing there is no boundary to read here: count the point as neither opening nor closing
    if (countLow == 0u || countHigh == 0u)
    {
        return 0.0f;
    }

    const float3 across = sumHigh / float(countHigh) - sumLow / float(countLow);
    const float3 acrossTangent = across - dot(across, position) * position;
    const float acrossLength = length(acrossTangent);

    if (acrossLength < 1.0e-9f)
    {
        return 0.0f;
    }

    float3 normal = acrossTangent / acrossLength;

    // a line of boundary points gives the tangent; a round blob of them (no main axis) keeps the centroid normal
    if (countChain >= 3u)
    {
        const float invCount = 1.0f / float(countChain);
        const float meanX = sumX * invCount;
        const float meanY = sumY * invCount;
        const float covXX = sumXX * invCount - meanX * meanX;
        const float covXY = sumXY * invCount - meanX * meanY;
        const float covYY = sumYY * invCount - meanY * meanY;
        const float spread = covXX + covYY;
        const float elongation = sqrt((covXX - covYY) * (covXX - covYY) + 4.0f * covXY * covXY);

        if (spread > 0.0f && elongation > 0.2f * spread)
        {
            const float angle = 0.5f * atan2(2.0f * covXY, covXX - covYY);
            const float3 tangent = cos(angle) * east + sin(angle) * north;
            const float3 chainNormal = cross(position, tangent);
            normal = (dot(chainNormal, acrossTangent) >= 0.0f) ? chainNormal : -chainNormal;
        }
    }

    const float4 poleLow = LoadPoleRates(low);
    const float4 poleHigh = LoadPoleRates(high);
    const float3 velocityLow = cross(poleLow.xyz * poleLow.w, position);
    const float3 velocityHigh = cross(poleHigh.xyz * poleHigh.w, position);
    return dot(velocityHigh - velocityLow, normal) * Globals.PlanetConfig.PlanetRadiusKm;
}

uint FindChainRoot(uint point)
{
    uint current = point;

    while (true)
    {
        const uint parent = EdgeChainWork.Load(current * ChainWorkStride + ChainWorkParent);

        if (parent == current)
        {
            return current;
        }

        current = parent;
    }
}

// Union by the lower root, with atomic min: the root of a component is its lowest world point, in any thread order
void UnionChainCells(uint pointA, uint pointB)
{
    uint rootA = FindChainRoot(pointA);
    uint rootB = FindChainRoot(pointB);

    while (rootA != rootB)
    {
        if (rootA < rootB)
        {
            const uint previous = EdgeChainWork.Min(rootB * ChainWorkStride + ChainWorkParent, rootA);

            if (previous == rootB)
            {
                break;
            }

            rootB = previous;
        }
        else
        {
            const uint previous = EdgeChainWork.Min(rootA * ChainWorkStride + ChainWorkParent, rootB);

            if (previous == rootA)
            {
                break;
            }

            rootA = previous;
        }

        rootA = FindChainRoot(rootA);
        rootB = FindChainRoot(rootB);
    }
}

// The first-pass root of point (after EdgeChainFlattenCountCS). Second-pass unions move only root parents, so a
// non-root point still points at its first root, and a first root has a non-zero count.
uint ChainPieceRoot(uint point)
{
    if (EdgeChainWork.Load(point * ChainWorkStride + ChainWorkCount) != 0u)
    {
        return point;
    }

    return EdgeChainWork.Load(point * ChainWorkStride + ChainWorkParent);
}

uint ChainPieceCells(uint point)
{
    return EdgeChainWork.Load(ChainPieceRoot(point) * ChainWorkStride + ChainWorkCount);
}

// The rank of root in the sorted root list, or -1
int FindChainRank(uint root, uint listed)
{
    uint lowIndex = 0u;
    uint highIndex = listed;

    while (lowIndex < highIndex)
    {
        const uint middle = (lowIndex + highIndex) >> 1u;

        if (EdgeChainScratch.Load(ChainRootBase + middle) < root)
        {
            lowIndex = middle + 1u;
        }
        else
        {
            highIndex = middle;
        }
    }

    const bool found = lowIndex < listed && EdgeChainScratch.Load(ChainRootBase + lowIndex) == root;
    return found ? int(lowIndex) : -1;
}

uint ChainEvidenceKind(float meanSpeed)
{
    const float deadband = Globals.PlanetConfig.ChainDeadbandKmPerMy;

    if (meanSpeed > deadband)
    {
        return ChainKindRidge;
    }

    if (meanSpeed < -deadband)
    {
        return ChainKindTrench;
    }

    return ChainKindTransform;
}

// Step 1: each boundary point (BoundaryClassRaw names its other plate) starts as its own chain, with the key of its
// plate pair and its deadband-aware motion class, and appends itself to EdgeChainBoundaryCells so follow-up passes
// dispatch only over boundary cells. Non-boundary points write only ChainWorkKey = 0.
[shader("compute")]
[numthreads(64, 1, 1)]
void EdgeChainInitCS(uint3 threadId : SV_DispatchThreadID, uint3 groupThreadId : SV_GroupThreadID)
{
    const uint point = threadId.x;
    const uint lane = groupThreadId.x;
    const bool inRange = point < Globals.StepFrame.PointCount;
    bool isBoundary = false;

    if (inRange)
    {
        const uint work = point * ChainWorkStride;
        const uint raw = uint(BoundaryClassRawIn.Load(point));

        if ((raw & k_BoundaryClassMask) == k_BoundaryNone)
        {
            EdgeChainWork.Store(work + ChainWorkKey, 0u);
        }
        else
        {
            const int plate = LoadBoundaryPlate(point);
            const int other = int((raw >> k_BoundaryOtherPlateShift) & 31u);

            if (plate < 0 || other == plate)
            {
                EdgeChainWork.Store(work + ChainWorkKey, 0u);
            }
            else
            {
                const uint low = uint(min(plate, other));
                const uint high = uint(max(plate, other));
                const float speed = ChainOpeningSpeed(point, low, high);
                const float deadband = Globals.PlanetConfig.ChainDeadbandKmPerMy;
                const int speedFixed = clamp(int(round(speed * ChainSpeedScale)), -ChainSpeedLimit, ChainSpeedLimit);
                const uint motion = (speed > deadband) ? ChainMotionOpening
                                                       : ((speed < -deadband) ? ChainMotionClosing : ChainMotionTransform);
                const uint lowSideBit = (uint(plate) == low) ? ChainKeyLowSideBit : 0u;
                const uint key = low | (high << 5u) | (motion << ChainKeyMotionShift) | ChainKeyValidBit | lowSideBit |
                                 ((uint(speedFixed) & 0xFFFFu) << ChainKeySpeedShift);

                EdgeChainWork.Store(work + ChainWorkParent, point);
                EdgeChainWork.Store(work + ChainWorkKey, key);
                EdgeChainWork.Store(work + ChainWorkCount, 0u);
                isBoundary = true;
            }
        }
    }

    if (SUBGROUP_CAP >= 1u)
    {
        const uint waveCount = WaveActiveCountBits(isBoundary);
        const uint waveOffset = WavePrefixCountBits(isBoundary);
        uint waveBase = 0u;

        if (WaveIsFirstLane() && waveCount > 0u)
        {
            waveBase = EdgeChainScratch.Add(ChainScratchBoundaryCount, waveCount);
        }

        const uint base = WaveReadLaneFirst(waveBase);

        if (isBoundary)
        {
            EdgeChainBoundaryCells.Store(base + waveOffset, point);
        }
    }
    else
    {
        if (lane == 0u)
        {
            ChainInitGroupCount = 0u;
        }

        GroupMemoryBarrierWithGroupSync();

        uint localOffset = 0u;

        if (isBoundary)
        {
            InterlockedAdd(ChainInitGroupCount, 1u, localOffset);
        }

        GroupMemoryBarrierWithGroupSync();

        if (lane == 0u && ChainInitGroupCount > 0u)
        {
            ChainInitGroupBase = EdgeChainScratch.Add(ChainScratchBoundaryCount, ChainInitGroupCount);
        }

        GroupMemoryBarrierWithGroupSync();

        if (isBoundary)
        {
            EdgeChainBoundaryCells.Store(ChainInitGroupBase + localOffset, point);
        }
    }
}

// Step 1b (one thread): build the indirect dispatch arguments for the compacted boundary passes.
[shader("compute")]
[numthreads(1, 1, 1)]
void EdgeChainPrepareDispatchCS()
{
    const uint boundaryCount = EdgeChainScratch.Load(ChainScratchBoundaryCount);
    const uint groups = (boundaryCount + 63u) / 64u;
    EdgeChainDispatch.Store(0u, groups);
    EdgeChainDispatch.Store(1u, 1u);
    EdgeChainDispatch.Store(2u, 1u);
    EdgeChainDispatch.Store(3u, 0u);
    EdgeChainDispatch.Store(4u, 1u);
    EdgeChainDispatch.Store(5u, 1u);
}

// Step 2: join 4-connected boundary points of the same plate pair and motion class (indirect over boundary cells)
[shader("compute")]
[numthreads(64, 1, 1)]
void EdgeChainUnionCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint idx = threadId.x;

    if (idx >= EdgeChainScratch.Load(ChainScratchBoundaryCount))
    {
        return;
    }

    const uint point = EdgeChainBoundaryCellsIn.Load(idx);
    const uint key = EdgeChainWork.Load(point * ChainWorkStride + ChainWorkKey);

    const uint order = Globals.StepFrame.HealpixOrder;
    uint baseFace;
    int faceX;
    int faceY;
    HealpixDecode(point, order, baseFace, faceX, faceY);

    for (uint i = 0u; i < 4u; ++i)
    {
        const uint direction = k_CardinalNeighborIndices[i];
        const int neighbor = HealpixNeighbor(baseFace, faceX, faceY, k_NeighborDeltaX[direction],
                                             k_NeighborDeltaY[direction], order);

        if (neighbor < 0)
        {
            continue;
        }

        const uint neighborKey = EdgeChainWork.Load(uint(neighbor) * ChainWorkStride + ChainWorkKey);
        const bool samePiece = IsChainKey(neighborKey) &&
                               (neighborKey & (ChainKeyPairMask | ChainKeyMotionMask)) ==
                               (key & (ChainKeyPairMask | ChainKeyMotionMask));

        if (samePiece)
        {
            UnionChainCells(point, uint(neighbor));
        }
    }
}

// Step 3: point every boundary point at its root, and count the cells of each piece at its root
[shader("compute")]
[numthreads(64, 1, 1)]
void EdgeChainFlattenCountCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint idx = threadId.x;

    if (idx >= EdgeChainScratch.Load(ChainScratchBoundaryCount))
    {
        return;
    }

    const uint point = EdgeChainBoundaryCellsIn.Load(idx);
    const uint work = point * ChainWorkStride;
    const uint root = FindChainRoot(point);
    EdgeChainWork.Store(work + ChainWorkParent, root);
    EdgeChainWork.Add(root * ChainWorkStride + ChainWorkCount, 1u);
}

// Step 4: a piece below ChainHingeMinCells is not a hinge split; join it to its same-pair neighbours of other motion
[shader("compute")]
[numthreads(64, 1, 1)]
void EdgeChainUnionSmallCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint idx = threadId.x;

    if (idx >= EdgeChainScratch.Load(ChainScratchBoundaryCount))
    {
        return;
    }

    const uint point = EdgeChainBoundaryCellsIn.Load(idx);
    const uint key = EdgeChainWork.Load(point * ChainWorkStride + ChainWorkKey);

    const uint order = Globals.StepFrame.HealpixOrder;
    const uint minCells = Globals.PlanetConfig.ChainHingeMinCells;
    const uint ownMotion = (key & ChainKeyMotionMask) >> ChainKeyMotionShift;
    const bool ownSmall = ChainPieceCells(point) < minCells;
    uint baseFace;
    int faceX;
    int faceY;
    HealpixDecode(point, order, baseFace, faceX, faceY);

    for (uint i = 0u; i < 4u; ++i)
    {
        const uint direction = k_CardinalNeighborIndices[i];
        const int neighbor = HealpixNeighbor(baseFace, faceX, faceY, k_NeighborDeltaX[direction],
                                             k_NeighborDeltaY[direction], order);

        if (neighbor < 0)
        {
            continue;
        }

        const uint neighborKey = EdgeChainWork.Load(uint(neighbor) * ChainWorkStride + ChainWorkKey);
        const uint neighborMotion = (neighborKey & ChainKeyMotionMask) >> ChainKeyMotionShift;
        const bool otherMotion = IsChainKey(neighborKey) &&
                                 (neighborKey & ChainKeyPairMask) == (key & ChainKeyPairMask) &&
                                 neighborMotion != ownMotion;

        if (otherMotion && (ownSmall || ChainPieceCells(uint(neighbor)) < minCells))
        {
            UnionChainCells(point, uint(neighbor));
        }
    }
}

// Step 5: point every boundary point at its final root, and list the roots (in any order; the sort comes next)
[shader("compute")]
[numthreads(64, 1, 1)]
void EdgeChainFlattenListCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint idx = threadId.x;

    if (idx >= EdgeChainScratch.Load(ChainScratchBoundaryCount))
    {
        return;
    }

    const uint point = EdgeChainBoundaryCellsIn.Load(idx);
    const uint work = point * ChainWorkStride;

    if (EdgeChainWork.Load(work + ChainWorkParent) == point)
    {
        const uint index = EdgeChainScratch.Add(ChainScratchCursor, 1u);

        if (index < MaxChainRoots)
        {
            EdgeChainScratch.Store(ChainRootBase + index, point);
        }

        return;
    }

    EdgeChainWork.Store(work + ChainWorkParent, FindChainRoot(point));
}

// Step 6 (one group): sort the root list, so that a chain's rank does not depend on the atomic order of step 5.
// Bounds the bitonic network to the next power of two >= listed, and runs intra-wave stages in registers when
// SUBGROUP_CAP >= 1.
[shader("compute")]
[numthreads(256, 1, 1)]
void EdgeChainSortRootsCS(uint3 laneInGroup : SV_GroupThreadID)
{
    const uint lane = laneInGroup.x;
    const uint count = EdgeChainScratch.Load(ChainScratchCursor);
    const uint listed = min(count, MaxChainRoots);

    uint sortSize = 32u;

    while (sortSize < listed && sortSize < MaxChainRoots)
    {
        sortSize <<= 1u;
    }

    if (SUBGROUP_CAP >= 1u && WaveGetLaneCount() >= 32u && sortSize <= ChainDecideThreads)
    {
        uint val = (lane < listed) ? EdgeChainScratch.Load(ChainRootBase + lane) : 0xFFFFFFFFu;
        const uint waveLane = WaveGetLaneIndex();

        // Sizes 2..32 stay entirely inside a 32-lane sub-wave with zero shared-memory barriers.
        for (uint size = 2u; size <= 32u; size <<= 1u)
        {
            for (uint stride = size >> 1u; stride > 0u; stride >>= 1u)
            {
                const uint other = WaveReadLaneAt(val, waveLane ^ stride);
                const bool ascending = (lane & size) == 0u;
                const bool isLower = (lane & stride) == 0u;
                val = (isLower == ascending) ? min(val, other) : max(val, other);
            }
        }

        if (sortSize > 32u)
        {
            if (lane < sortSize)
            {
                ChainSortKeys[lane] = val;
            }

            GroupMemoryBarrierWithGroupSync();

            for (uint size = 64u; size <= sortSize; size <<= 1u)
            {
                for (uint stride = size >> 1u; stride >= 32u; stride >>= 1u)
                {
                    if (lane < sortSize)
                    {
                        const uint partner = lane ^ stride;

                        if (partner > lane)
                        {
                            const bool ascending = (lane & size) == 0u;
                            const uint first = ChainSortKeys[lane];
                            const uint second = ChainSortKeys[partner];

                            if ((first > second) == ascending)
                            {
                                ChainSortKeys[lane] = second;
                                ChainSortKeys[partner] = first;
                            }
                        }
                    }

                    GroupMemoryBarrierWithGroupSync();
                }

                val = (lane < sortSize) ? ChainSortKeys[lane] : 0xFFFFFFFFu;

                for (uint stride = 16u; stride > 0u; stride >>= 1u)
                {
                    const uint other = WaveReadLaneAt(val, waveLane ^ stride);
                    const bool ascending = (lane & size) == 0u;
                    const bool isLower = (lane & stride) == 0u;
                    val = (isLower == ascending) ? min(val, other) : max(val, other);
                }

                if (size < sortSize)
                {
                    if (lane < sortSize)
                    {
                        ChainSortKeys[lane] = val;
                    }

                    GroupMemoryBarrierWithGroupSync();
                }
            }
        }

        if (lane < listed)
        {
            EdgeChainScratch.Store(ChainRootBase + lane, val);
        }
    }
    else
    {
        for (uint i = lane; i < sortSize; i += ChainDecideThreads)
        {
            ChainSortKeys[i] = (i < listed) ? EdgeChainScratch.Load(ChainRootBase + i) : 0xFFFFFFFFu;
        }

        GroupMemoryBarrierWithGroupSync();

        for (uint size = 2u; size <= sortSize; size <<= 1u)
        {
            for (uint stride = size >> 1u; stride > 0u; stride >>= 1u)
            {
                for (uint i = lane; i < sortSize; i += ChainDecideThreads)
                {
                    const uint partner = i ^ stride;

                    if (partner > i)
                    {
                        const bool ascending = (i & size) == 0u;
                        const uint first = ChainSortKeys[i];
                        const uint second = ChainSortKeys[partner];

                        if ((first > second) == ascending)
                        {
                            ChainSortKeys[i] = second;
                            ChainSortKeys[partner] = first;
                        }
                    }
                }

                GroupMemoryBarrierWithGroupSync();
            }
        }

        for (uint i = lane; i < listed; i += ChainDecideThreads)
        {
            EdgeChainScratch.Store(ChainRootBase + i, ChainSortKeys[i]);
        }
    }

    if (lane == 0u)
    {
        EdgeChainScratch.Store(ChainScratchListed, listed);
        EdgeChainScratch.Store(ChainScratchRootOverflow, count - listed);
    }
}

// Step 7: per chain, the cell count, the summed opening speed, the ocean on each side (for polarity), and the overlap
// with each chain slot of the step before (indirect over boundary cells)
[shader("compute")]
[numthreads(64, 1, 1)]
void EdgeChainAccumulateCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint idx = threadId.x;

    if (idx >= EdgeChainScratch.Load(ChainScratchBoundaryCount))
    {
        return;
    }

    const uint point = EdgeChainBoundaryCellsIn.Load(idx);
    const uint work = point * ChainWorkStride;
    const uint key = EdgeChainWork.Load(work + ChainWorkKey);

    const uint listed = EdgeChainScratch.Load(ChainScratchListed);
    const int rank = FindChainRank(EdgeChainWork.Load(work + ChainWorkParent), listed);

    if (rank < 0)
    {
        return;
    }

    const uint accum = ChainAccumBase + uint(rank) * ChainAccumStride;
    const uint low = key & 31u;
    EdgeChainScratch.Add(accum + ChainAccumCells, 1u);
    EdgeChainScratch.Add(accum + ChainAccumSpeedSum, uint(ChainKeySpeed(key)));
    EdgeChainScratch.Store(accum + ChainAccumPair, key & ChainKeyPairMask);

    if ((key & ChainKeyLowSideBit) != 0u)
    {
        EdgeChainScratch.Add(accum + ChainAccumCellsLow, 1u);
    }

    const OwnersData owners = LoadOwnersIn(point);
    const int bestPlate = owners.GetBestPlate();

    if (bestPlate >= 0)
    {
        const uint address = PlateCellReadAddress(uint(bestPlate), uint(owners.GetBestCell()), Globals.StepFrame.PointCount);

        if (address != NoCell)
        {
            const CrustFlagBits flags = LoadCrustFlagsIn(address);

            if (flags.IsAlive() && !flags.IsContinental())
            {
                const float age = max(Globals.StepFrame.Time - LoadCrustStateIn(address).GetBirth(), 0.0f);
                const bool lowSide = bestPlate == int(low);
                EdgeChainScratch.Add(accum + (lowSide ? ChainAccumOceanLow : ChainAccumOceanHigh), 1u);
                EdgeChainScratch.Add(accum + (lowSide ? ChainAccumAgeLow : ChainAccumAgeHigh), uint(age));
            }
        }
    }

    const uint previousSlot = uint(EdgeChainSlotIn.Load(point)) & ChainSlotMask;

    if (previousSlot > 0u)
    {
        EdgeChainScratch.Add(ChainMatrixBase + uint(rank) * EdgeChainSlots + previousSlot - 1u, 1u);
    }
}

uint ChainPolarity(uint accum, uint cells)
{
    const uint cellsLow = EdgeChainScratch.Load(accum + ChainAccumCellsLow);
    const uint cellsHigh = cells - cellsLow;
    const uint oceanLow = EdgeChainScratch.Load(accum + ChainAccumOceanLow);
    const uint oceanHigh = EdgeChainScratch.Load(accum + ChainAccumOceanHigh);

    if (oceanLow + oceanHigh == 0u)
    {
        return ChainPolarityUnknown;
    }

    const float fractionLow = float(oceanLow) / float(max(cellsLow, 1u));
    const float fractionHigh = float(oceanHigh) / float(max(cellsHigh, 1u));

    if (fractionLow > fractionHigh + ChainPolarityOceanMargin)
    {
        return ChainPolarityLowDown;
    }

    if (fractionHigh > fractionLow + ChainPolarityOceanMargin)
    {
        return ChainPolarityHighDown;
    }

    // both sides ocean: the older side goes down
    const float ageLow = float(EdgeChainScratch.Load(accum + ChainAccumAgeLow)) / float(max(oceanLow, 1u));
    const float ageHigh = float(EdgeChainScratch.Load(accum + ChainAccumAgeHigh)) / float(max(oceanHigh, 1u));
    return (ageLow >= ageHigh) ? ChainPolarityLowDown : ChainPolarityHighDown;
}

// Step 8 (one group): match each chain to a slot, and update the slot state.
//   A. Each chain of ChainMinCells or more picks the slot of the same pair that it overlaps most (tie: lowest slot).
//   B. Each slot keeps the chain that overlaps it most (tie: lowest rank). That covers splits (the largest child
//      keeps the slot) and merges (the chain keeps the parent that it overlaps most; the other parent dies).
//   C. In rank order, every other chain gets the lowest free slot: a split child starts from its parent's state, a
//      chain with no parent is born as New.
//   D. The kind follows the chain-mean opening speed, and changes only after the evidence holds ChainKindHoldMy.
[shader("compute")]
[numthreads(256, 1, 1)]
void EdgeChainDecideCS(uint3 laneInGroup : SV_GroupThreadID)
{
    const uint lane = laneInGroup.x;
    const uint listed = EdgeChainScratch.Load(ChainScratchListed);
    const float time = Globals.StepFrame.Time;

    // Preload live slot pairs into LDS so Step A skips non-matching slots without touching the overlap matrix.
    {
        const uint stateBase = lane * ChainStateStride;
        const bool alive = EdgeChainState.Load(stateBase + ChainStateKind) != ChainKindFree;
        ChainSlotPair[lane] = alive ? EdgeChainState.Load(stateBase + ChainStatePair) : ChainSlotPairFree;
    }

    GroupMemoryBarrierWithGroupSync();

    // A
    for (uint rank = lane; rank < listed; rank += ChainDecideThreads)
    {
        const uint accum = ChainAccumBase + rank * ChainAccumStride;
        const uint cells = EdgeChainScratch.Load(accum + ChainAccumCells);
        const uint pair = EdgeChainScratch.Load(accum + ChainAccumPair);
        uint bestSlot = ChainNoSlot;
        uint bestCount = 0u;

        if (cells >= Globals.PlanetConfig.ChainMinCells)
        {
            for (uint slot = 0u; slot < EdgeChainSlots; ++slot)
            {
                if (ChainSlotPair[slot] != pair)
                {
                    continue;
                }

                const uint overlap = EdgeChainScratch.Load(ChainMatrixBase + rank * EdgeChainSlots + slot);

                if (overlap > bestCount)
                {
                    bestCount = overlap;
                    bestSlot = slot;
                }
            }
        }

        ChainBestSlot[rank] = bestSlot;
        ChainBestCount[rank] = (cells >= Globals.PlanetConfig.ChainMinCells) ? bestCount + 1u : 0u;
    }

    GroupMemoryBarrierWithGroupSync();

    // B
    {
        const uint slot = lane;
        uint owner = ChainSlotOwnerNone;
        uint ownerCount = 0u;

        for (uint rank = 0u; rank < listed; ++rank)
        {
            if (ChainBestSlot[rank] == slot && ChainBestCount[rank] > ownerCount)
            {
                ownerCount = ChainBestCount[rank];
                owner = rank + 1u;
            }
        }

        ChainSlotOwner[slot] = owner;
    }

    GroupMemoryBarrierWithGroupSync();

    // C
    if (lane == 0u)
    {
        // Count dead slots before Step C reuses freed slots for births and splits, so births + splits - deaths closes.
        uint deaths = 0u;

        for (uint slot = 0u; slot < EdgeChainSlots; ++slot)
        {
            const bool died = ChainSlotOwner[slot] == ChainSlotOwnerNone && ChainSlotPair[slot] != ChainSlotPairFree;
            deaths += died ? 1u : 0u;
        }

        uint nextFree = 0u;
        uint slotted = 0u;
        uint births = 0u;
        uint splits = 0u;
        uint overflow = 0u;

        for (uint rank = 0u; rank < listed; ++rank)
        {
            const uint bestSlot = ChainBestSlot[rank];
            ChainRankSlot[rank] = 0u;

            // ChainBestCount is 0 only for a chain below ChainMinCells: it gets no slot
            if (ChainBestCount[rank] == 0u)
            {
                continue;
            }

            if (bestSlot != ChainNoSlot && ChainSlotOwner[bestSlot] == rank + 1u)
            {
                ChainRankSlot[rank] = bestSlot + 1u;
                slotted += 1u;
                continue;
            }

            while (nextFree < EdgeChainSlots && ChainSlotOwner[nextFree] != ChainSlotOwnerNone)
            {
                nextFree += 1u;
            }

            if (nextFree == EdgeChainSlots)
            {
                overflow += 1u;
                continue;
            }

            ChainSlotOwner[nextFree] = ChainSlotOwnerBirth;
            ChainRankSlot[rank] = nextFree + 1u;
            slotted += 1u;
            births += (bestSlot == ChainNoSlot) ? 1u : 0u;
            splits += (bestSlot != ChainNoSlot) ? 1u : 0u;
            nextFree += 1u;
        }

        EdgeChainScratch.Store(ChainScratchSlotted, slotted);
        EdgeChainScratch.Store(ChainScratchDeaths, deaths);
        EdgeChainScratch.Store(ChainScratchBirths, births);
        EdgeChainScratch.Store(ChainScratchSplits, splits);
        EdgeChainScratch.Store(ChainScratchSlotOverflow, overflow);
        EdgeChainScratch.Store(ChainScratchKindChanges, 0u);
    }

    GroupMemoryBarrierWithGroupSync();

    // D: read every source state first; a split child reads its parent's slot, which its sibling writes below
    const uint maxRanksPerLane = MaxChainRoots / ChainDecideThreads;
    uint sourceWords[maxRanksPerLane][6];

    for (uint k = 0u; k < maxRanksPerLane; ++k)
    {
        const uint rank = lane + k * ChainDecideThreads;
        const bool hasSlot = rank < listed && ChainRankSlot[rank] != 0u;
        const uint bestSlot = hasSlot ? ChainBestSlot[rank] : ChainNoSlot;

        for (uint w = 0u; w < 6u; ++w)
        {
            sourceWords[k][w] = 0u;
        }

        if (bestSlot != ChainNoSlot)
        {
            const uint stateBase = bestSlot * ChainStateStride;
            sourceWords[k][0] = EdgeChainState.Load(stateBase + ChainStateKind);
            sourceWords[k][1] = EdgeChainState.Load(stateBase + ChainStateCandidateKind);
            sourceWords[k][2] = EdgeChainState.Load(stateBase + ChainStateCandidateSinceMy);
            sourceWords[k][3] = EdgeChainState.Load(stateBase + ChainStateKindSinceMy);
            sourceWords[k][4] = EdgeChainState.Load(stateBase + ChainStateBornMy);
            sourceWords[k][5] = bestSlot + 1u;
        }
    }

    const bool slotDied = ChainSlotOwner[lane] == ChainSlotOwnerNone && ChainSlotPair[lane] != ChainSlotPairFree;

    GroupMemoryBarrierWithGroupSync();

    for (uint k = 0u; k < maxRanksPerLane; ++k)
    {
        const uint rank = lane + k * ChainDecideThreads;

        if (rank >= listed || ChainRankSlot[rank] == 0u)
        {
            continue;
        }

        const uint accum = ChainAccumBase + rank * ChainAccumStride;
        const uint cells = EdgeChainScratch.Load(accum + ChainAccumCells);
        const int speedSum = int(EdgeChainScratch.Load(accum + ChainAccumSpeedSum));
        const float meanSpeed = float(speedSum) / (ChainSpeedScale * float(cells));
        const uint evidence = ChainEvidenceKind(meanSpeed);
        const bool born = sourceWords[k][5] == 0u;

        uint kind = sourceWords[k][0];
        uint candidate = sourceWords[k][1];
        float candidateSince = asfloat(sourceWords[k][2]);
        float kindSince = asfloat(sourceWords[k][3]);
        float bornMy = asfloat(sourceWords[k][4]);

        if (born)
        {
            kind = ChainKindNew;
            candidate = evidence;
            candidateSince = time;
            kindSince = time;
            bornMy = time;
        }
        else if (evidence != candidate)
        {
            candidate = evidence;
            candidateSince = time;
        }

        if (kind != candidate && time - candidateSince >= Globals.PlanetConfig.ChainKindHoldMy)
        {
            // a New chain taking its first kind is not a change
            const bool changed = kind != ChainKindNew;
            kind = candidate;
            kindSince = time;

            if (changed)
            {
                EdgeChainScratch.Add(ChainScratchKindChanges, 1u);
            }
        }

        const uint stateBase = (ChainRankSlot[rank] - 1u) * ChainStateStride;
        EdgeChainState.Store(stateBase + ChainStateKind, kind);
        EdgeChainState.Store(stateBase + ChainStatePair, EdgeChainScratch.Load(accum + ChainAccumPair));
        EdgeChainState.Store(stateBase + ChainStateCandidateKind, candidate);
        EdgeChainState.Store(stateBase + ChainStateCandidateSinceMy, asuint(candidateSince));
        EdgeChainState.Store(stateBase + ChainStateKindSinceMy, asuint(kindSince));
        EdgeChainState.Store(stateBase + ChainStateBornMy, asuint(bornMy));
        EdgeChainState.Store(stateBase + ChainStateCells, cells);
        EdgeChainState.Store(stateBase + ChainStateMeanSpeed, asuint(meanSpeed));
        EdgeChainState.Store(stateBase + ChainStatePolarity, ChainPolarity(accum, cells));
        EdgeChainState.Store(stateBase + ChainStateRoot, EdgeChainScratch.Load(ChainRootBase + rank));
        EdgeChainState.Store(stateBase + ChainStateParentSlot, sourceWords[k][5]);
        ChainRankSlot[rank] = ChainRankSlot[rank] | (kind << ChainSlotKindShift);
    }

    if (slotDied)
    {
        for (uint w = 0u; w < ChainStateStride; ++w)
        {
            EdgeChainState.Store(lane * ChainStateStride + w, 0u);
        }
    }

    // E: publish rank -> slot, clear this step's accumulators, and schedule multi-CTA clear of the overlap matrix.
    for (uint rank = lane; rank < listed; rank += ChainDecideThreads)
    {
        EdgeChainScratch.Store(ChainRankSlotBase + rank, ChainRankSlot[rank]);

        for (uint w = 0u; w < ChainAccumStride; ++w)
        {
            EdgeChainScratch.Store(ChainAccumBase + rank * ChainAccumStride + w, 0u);
        }
    }

    if (lane == 0u)
    {
        EdgeChainScratch.Store(ChainScratchCursor, 0u);
        EdgeChainScratch.Store(ChainScratchBoundaryCount, 0u);
        EdgeChainDispatch.Store(3u, (listed * EdgeChainSlots + 255u) / 256u);
        EdgeChainDispatch.Store(4u, 1u);
        EdgeChainDispatch.Store(5u, 1u);
    }
}

// Step 8b: clear this step's overlap matrix across all SMs (indirect from EdgeChainDecideCS)
[shader("compute")]
[numthreads(256, 1, 1)]
void EdgeChainClearScratchCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint index = threadId.x;
    const uint totalWords = EdgeChainScratch.Load(ChainScratchListed) * EdgeChainSlots;

    if (index >= totalWords)
    {
        return;
    }

    EdgeChainScratch.Store(ChainMatrixBase + index, 0u);
}

// Step 9: each boundary point stores its chain slot (slot + 1; 0 = no slot) and the chain kind, for the next step's
// match and the map. Non-boundary cells early-out on 4-byte BoundaryClassRawIn instead of 12-byte EdgeChainWork.
[shader("compute")]
[numthreads(64, 1, 1)]
void EdgeChainWriteSlotsCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint point = threadId.x;

    if (point >= Globals.StepFrame.PointCount)
    {
        return;
    }

    const uint raw = uint(BoundaryClassRawIn.Load(point));

    if ((raw & k_BoundaryClassMask) == k_BoundaryNone)
    {
        EdgeChainSlot.Store(point, 0);
        return;
    }

    const uint work = point * ChainWorkStride;

    if (!IsChainKey(EdgeChainWork.Load(work + ChainWorkKey)))
    {
        EdgeChainSlot.Store(point, 0);
        return;
    }

    const uint listed = EdgeChainScratch.Load(ChainScratchListed);
    const int rank = FindChainRank(EdgeChainWork.Load(work + ChainWorkParent), listed);
    const uint slot = (rank >= 0) ? EdgeChainScratch.Load(ChainRankSlotBase + uint(rank)) : 0u;
    EdgeChainSlot.Store(point, int(slot));
}
