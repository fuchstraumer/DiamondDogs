implementing PlanetLab;
__include Buffers;
__include HEALPix;

// Disconnected plate-shard absorption and tiny-plate retirement (T4 slice 3a + island-wake fix).
//
// Runs after RefreshOwnersAfterCollisionCS and before CountLiveCellsCS (skipped when FrozenReferenceCrust is set).
// Uses 16x16 Morton tile-local union-find + seam stitching on the 4-connected world-grid Owners map to find every
// connected component of every plate simultaneously, picks at most one eligible component deterministically per step:
//   - priority 0: tiny whole oceanic plates (< 1.0 % of sphere) or tiny whole microplates (< 0.4 % of sphere)
//   - priority 1: detached continental-bearing shards (< 0.5 % of sphere, or < 1.0 % when >= 50 % continental)
//   - priority 2: detached oceanic shards (< 0.5 % of sphere)
// and welds it into the strictly larger neighboring plate with the longest shared cardinal border, invalidating both
// plates' bounding caps so CountLiveCellsCS rebuilds them and frees retired plate slots in the same step.

static const uint NoShardRoot = 0xFFFFFFFFu;
static const uint NoShardKey = 0xFFFFFFFFu;
static const uint ShardKeyRootMask = 0x0FFFFFFFu;

// ShardJob word indices (16 uints total).
static const uint ShardJobWinningKey = 0u;
static const uint ShardJobActive = 1u;
static const uint ShardJobWinningRoot = 2u;
static const uint ShardJobSourcePlate = 3u;
static const uint ShardJobTargetPlate = 4u;
static const uint ShardJobWholePlate = 5u;

// Groupshared storage for 16x16 world-grid tile union-find (256 Morton entries).
groupshared int SharedShardPlate[256];
groupshared uint SharedShardParent[256];

internal uint ShardLocalMorton(uint localX, uint localY)
{
    return SpreadBits16(localX) | (SpreadBits16(localY) << 1u);
}

internal uint FindShardRootShared(uint mortonIndex)
{
    uint current = mortonIndex;

    while (SharedShardParent[current] != current)
    {
        current = SharedShardParent[current];
    }

    return current;
}

internal void UnionShardShared(uint indexA, uint indexB)
{
    uint rootA = FindShardRootShared(indexA);
    uint rootB = FindShardRootShared(indexB);

    while (rootA != rootB)
    {
        if (rootA < rootB)
        {
            uint previous;
            InterlockedMin(SharedShardParent[rootB], rootA, previous);

            if (previous == rootB)
            {
                break;
            }

            rootB = previous;
        }
        else
        {
            uint previous;
            InterlockedMin(SharedShardParent[rootA], rootB, previous);

            if (previous == rootA)
            {
                break;
            }

            rootA = previous;
        }

        rootA = FindShardRootShared(rootA);
        rootB = FindShardRootShared(rootB);
    }
}

internal uint FindShardRootGlobal(uint pixelIndex)
{
    uint current = pixelIndex;

    while (true)
    {
        const uint parent = ShardParent.Load(current);

        if (parent == current)
        {
            return current;
        }

        current = parent;
    }
}

internal void UnionShardGlobal(uint pixelA, uint pixelB)
{
    uint rootA = FindShardRootGlobal(pixelA);
    uint rootB = FindShardRootGlobal(pixelB);

    while (rootA != rootB)
    {
        if (rootA < rootB)
        {
            const uint previous = ShardParent.Min(rootB, rootA);

            if (previous == rootB)
            {
                break;
            }

            rootB = previous;
        }
        else
        {
            const uint previous = ShardParent.Min(rootA, rootB);

            if (previous == rootA)
            {
                break;
            }

            rootA = previous;
        }

        rootA = FindShardRootGlobal(rootA);
        rootB = FindShardRootGlobal(rootB);
    }
}

internal uint ShardSmallLimit(uint pointCount)
{
    return max(pointCount / 200u, 16u);
}

internal uint ShardTinyOceanLimit(uint pointCount)
{
    return max(pointCount / 100u, 32u);
}

internal uint ShardTinyMicroplateLimit(uint pointCount)
{
    return max(pointCount / 250u, 16u);
}

internal uint ShardBareContLimit(uint pointCount)
{
    return max(pointCount / 100u, 32u);
}

// Stage 1: 16x16 tile-local 4-connected union-find on world Owners and scratch buffer initialization.
[shader("compute")]
[numthreads(256, 1, 1)]
void ShardTileUnionCS(uint3 groupId : SV_GroupID, uint3 localId : SV_GroupThreadID)
{
    const uint localMorton = localId.x;
    const uint localX = CompactBits16(localMorton);
    const uint localY = CompactBits16(localMorton >> 1u);
    const uint pixel = (groupId.x << 8u) | localMorton;
    const bool inBounds = pixel < StepParams.PointCount;
    const int plate = inBounds ? LoadOwnersIn(pixel).GetBestPlate() : -1;
    SharedShardPlate[localMorton] = plate;
    SharedShardParent[localMorton] = (plate >= 0) ? localMorton : NoShardRoot;

    if (inBounds)
    {
        // Clear per-step scratch buffers in place so no separate transfer fill pass is needed.
        ShardSize.Store(pixel, 0u);
        ShardContCount.Store(pixel, 0u);

        if (pixel < 64u)
        {
            ShardPlateTotals.Store(pixel, 0u);
        }

        if (pixel < StepParams.PlateCount)
        {
            ShardBorderVotes.Store(pixel, 0u);
        }

        if (pixel < 16u)
        {
            ShardJob.Store(pixel, (pixel == ShardJobWinningKey) ? NoShardKey : 0u);
        }
    }

    GroupMemoryBarrierWithGroupSync();

    if (plate >= 0)
    {
        if (localX > 0u)
        {
            const uint westMorton = ShardLocalMorton(localX - 1u, localY);

            if (SharedShardPlate[westMorton] == plate)
            {
                UnionShardShared(localMorton, westMorton);
            }
        }

        if (localY > 0u)
        {
            const uint southMorton = ShardLocalMorton(localX, localY - 1u);

            if (SharedShardPlate[southMorton] == plate)
            {
                UnionShardShared(localMorton, southMorton);
            }
        }
    }

    GroupMemoryBarrierWithGroupSync();

    if (inBounds)
    {
        if (plate >= 0)
        {
            const uint localRoot = FindShardRootShared(localMorton);
            ShardParent.Store(pixel, (groupId.x << 8u) | localRoot);
        }
        else
        {
            ShardParent.Store(pixel, NoShardRoot);
        }
    }
}

// Stage 2: stitch 16x16 tile borders and HEALPix base-face seams across the 4 cardinal neighbors.
[shader("compute")]
[numthreads(256, 1, 1)]
void ShardStitchSeamsCS(uint3 groupId : SV_GroupID, uint3 localId : SV_GroupThreadID)
{
    const uint localMorton = localId.x;
    const uint localX = CompactBits16(localMorton);
    const uint localY = CompactBits16(localMorton >> 1u);

    if (localX > 0u && localX < 15u && localY > 0u && localY < 15u)
    {
        return;
    }

    const uint pixel = (groupId.x << 8u) | localMorton;

    if (pixel >= StepParams.PointCount)
    {
        return;
    }

    const int plate = LoadOwnersIn(pixel).GetBestPlate();

    if (plate < 0)
    {
        return;
    }

    const uint order = StepParams.HealpixOrder;
    const uint sideLength = 1u << order;
    uint baseFace;
    uint pixelX;
    uint pixelY;
    HealpixDecode(pixel, order, baseFace, pixelX, pixelY);

    if (localX == 0u && pixelX > 0u)
    {
        const uint westPixel = HealpixEncode(baseFace, pixelX - 1u, pixelY, order);

        if (LoadOwnersIn(westPixel).GetBestPlate() == plate)
        {
            UnionShardGlobal(pixel, westPixel);
        }
    }

    if (localY == 0u && pixelY > 0u)
    {
        const uint southPixel = HealpixEncode(baseFace, pixelX, pixelY - 1u, order);

        if (LoadOwnersIn(southPixel).GetBestPlate() == plate)
        {
            UnionShardGlobal(pixel, southPixel);
        }
    }

    const bool onBaseFaceEdge =
        (pixelX == 0u) || (pixelY == 0u) ||
        (pixelX + 1u == sideLength) || (pixelY + 1u == sideLength);

    if (!onBaseFaceEdge)
    {
        return;
    }

    const int sideLengthInt = int(sideLength);

    [unroll]
    for (uint cardinal = 0u; cardinal < 4u; ++cardinal)
    {
        const uint dirIndex = k_CardinalNeighborIndices[cardinal];
        const int deltaX = k_NeighborDeltaX[dirIndex];
        const int deltaY = k_NeighborDeltaY[dirIndex];
        const int steppedX = int(pixelX) + deltaX;
        const int steppedY = int(pixelY) + deltaY;
        const bool crossesFaceSeam =
            (steppedX < 0) || (steppedX >= sideLengthInt) ||
            (steppedY < 0) || (steppedY >= sideLengthInt);

        if (!crossesFaceSeam)
        {
            continue;
        }

        const int neighborPixel = HealpixNeighbor(baseFace, int(pixelX), int(pixelY), deltaX, deltaY, order);

        if (neighborPixel >= 0 && LoadOwnersIn(uint(neighborPixel)).GetBestPlate() == plate)
        {
            UnionShardGlobal(pixel, uint(neighborPixel));
        }
    }
}

// Stage 3: flatten union-find roots and count per-component and per-plate cell/continental totals.
[shader("compute")]
[numthreads(64, 1, 1)]
void ShardFlattenAndCountCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint pixel = threadId.x;

    if (pixel >= StepParams.PointCount)
    {
        return;
    }

    const OwnersData owners = LoadOwnersIn(pixel);
    const int plate = owners.GetBestPlate();
    const int cell = owners.GetBestCell();

    if (plate < 0 || cell < 0)
    {
        return;
    }

    const uint root = FindShardRootGlobal(pixel);
    ShardParent.Store(pixel, root);

    const CrustFlagBits flags = LoadCrustFlagsIn(PlateCellIndex(uint(plate), uint(cell), StepParams.PointCount));
    const uint isCont = flags.IsContinental() ? 1u : 0u;

    if (WaveActiveAllEqual(root))
    {
        const uint waveCount = WaveActiveCountBits(true);
        const uint waveCont = WaveActiveSum(isCont);

        if (WaveIsFirstLane())
        {
            ShardSize.Add(root, waveCount);

            if (waveCont > 0u)
            {
                ShardContCount.Add(root, waveCont);
            }
        }
    }
    else
    {
        ShardSize.Add(root, 1u);

        if (isCont != 0u)
        {
            ShardContCount.Add(root, 1u);
        }
    }

    const uint plateUint = uint(plate);

    if (WaveActiveAllEqual(plateUint))
    {
        const uint waveCount = WaveActiveCountBits(true);
        const uint waveCont = WaveActiveSum(isCont);

        if (WaveIsFirstLane())
        {
            ShardPlateTotals.Add(plateUint, waveCount);

            if (waveCont > 0u)
            {
                ShardPlateTotals.Add(32u + plateUint, waveCont);
            }
        }
    }
    else
    {
        ShardPlateTotals.Add(plateUint, 1u);

        if (isCont != 0u)
        {
            ShardPlateTotals.Add(32u + plateUint, 1u);
        }
    }
}

// Stage 4: pick one eligible shard or tiny plate that touches at least one strictly larger stable host plate.
[shader("compute")]
[numthreads(64, 1, 1)]
void ShardPickCandidateCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint pixel = threadId.x;
    uint localKey = NoShardKey;

    if (pixel < StepParams.PointCount)
    {
        const int plate = LoadOwnersIn(pixel).GetBestPlate();

        if (plate >= 0)
        {
            const uint root = ShardParentIn.Load(pixel);
            const uint compSize = ShardSizeIn.Load(root);
            const uint compCont = ShardContCountIn.Load(root);
            const uint plateTotal = ShardPlateTotalsIn.Load(uint(plate));
            const uint plateCont = ShardPlateTotalsIn.Load(32u + uint(plate));

            const uint smallLimit = ShardSmallLimit(StepParams.PointCount);
            const uint tinyOceanLimit = ShardTinyOceanLimit(StepParams.PointCount);
            const uint tinyMicroLimit = ShardTinyMicroplateLimit(StepParams.PointCount);
            const uint bareContLimit = ShardBareContLimit(StepParams.PointCount);

            const bool isDisconnected = compSize < plateTotal;
            const bool isTinyWholeOcean = !isDisconnected && (plateCont == 0u) && (plateTotal < tinyOceanLimit);
            const bool isTinyWholeMicro = !isDisconnected && (plateTotal < tinyMicroLimit);
            const bool isSmallShard = isDisconnected && (compSize < smallLimit);
            const bool isBareContShard = isDisconnected && (compSize < bareContLimit) && (compCont * 2u >= compSize);

            if (isTinyWholeOcean || isTinyWholeMicro || isSmallShard || isBareContShard)
            {
                uint baseFace;
                uint pixelX;
                uint pixelY;
                HealpixDecode(pixel, StepParams.HealpixOrder, baseFace, pixelX, pixelY);

                bool touchesStableHost = false;

                [unroll]
                for (uint cardinal = 0u; cardinal < 4u; ++cardinal)
                {
                    const uint dirIndex = k_CardinalNeighborIndices[cardinal];
                    const int nbPixel = HealpixNeighbor(baseFace,
                                                        int(pixelX),
                                                        int(pixelY),
                                                        k_NeighborDeltaX[dirIndex],
                                                        k_NeighborDeltaY[dirIndex],
                                                        StepParams.HealpixOrder);

                    if (nbPixel < 0)
                    {
                        continue;
                    }

                    const int nbPlate = LoadOwnersIn(uint(nbPixel)).GetBestPlate();

                    if (nbPlate < 0 || nbPlate == plate)
                    {
                        continue;
                    }

                    const uint nbRoot = ShardParentIn.Load(uint(nbPixel));
                    const uint nbSize = ShardSizeIn.Load(nbRoot);

                    if (nbSize > compSize && nbSize >= smallLimit)
                    {
                        touchesStableHost = true;
                        break;
                    }
                }

                if (touchesStableHost)
                {
                    uint priority = 2u;

                    if (isTinyWholeOcean || isTinyWholeMicro)
                    {
                        priority = 0u;
                    }
                    else if (compCont > 0u)
                    {
                        priority = 1u;
                    }

                    localKey = (priority << 28u) | (root & ShardKeyRootMask);
                }
            }
        }
    }

    const uint waveBest = WaveActiveMin(localKey);

    if (WaveIsFirstLane() && waveBest != NoShardKey)
    {
        ShardJob.Min(ShardJobWinningKey, waveBest);
    }
}

// Stage 5: count cardinal border edges from the winning component to each strictly larger stable host plate.
[shader("compute")]
[numthreads(64, 1, 1)]
void ShardCountHostBorderCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint winningKey = ShardJobIn.Load(ShardJobWinningKey);

    if (winningKey == NoShardKey)
    {
        return;
    }

    const uint pixel = threadId.x;

    if (pixel >= StepParams.PointCount)
    {
        return;
    }

    const uint winningRoot = winningKey & ShardKeyRootMask;

    if (ShardParentIn.Load(pixel) != winningRoot)
    {
        return;
    }

    const int sourcePlate = LoadOwnersIn(pixel).GetBestPlate();
    const uint compSize = ShardSizeIn.Load(winningRoot);
    const uint smallLimit = ShardSmallLimit(StepParams.PointCount);

    uint baseFace;
    uint pixelX;
    uint pixelY;
    HealpixDecode(pixel, StepParams.HealpixOrder, baseFace, pixelX, pixelY);

    [unroll]
    for (uint cardinal = 0u; cardinal < 4u; ++cardinal)
    {
        const uint dirIndex = k_CardinalNeighborIndices[cardinal];
        const int nbPixel = HealpixNeighbor(baseFace,
                                            int(pixelX),
                                            int(pixelY),
                                            k_NeighborDeltaX[dirIndex],
                                            k_NeighborDeltaY[dirIndex],
                                            StepParams.HealpixOrder);

        if (nbPixel < 0)
        {
            continue;
        }

        const int nbPlate = LoadOwnersIn(uint(nbPixel)).GetBestPlate();

        if (nbPlate < 0 || nbPlate == sourcePlate)
        {
            continue;
        }

        const uint nbRoot = ShardParentIn.Load(uint(nbPixel));
        const uint nbSize = ShardSizeIn.Load(nbRoot);

        if (nbSize > compSize && nbSize >= smallLimit)
        {
            ShardBorderVotes.Add(uint(nbPlate), 1u);
        }
    }
}

// Stage 6: pick the winning host plate by longest shared border (lowest ID on tie), write indirect dispatch,
// and invalidate modified plates' bounding caps.
[shader("compute")]
[numthreads(32, 1, 1)]
void ShardFinalizeJobCS(uint3 laneInGroup : SV_GroupThreadID)
{
    if (laneInGroup.x != 0u)
    {
        return;
    }

    const uint winningKey = ShardJob.Load(ShardJobWinningKey);

    if (winningKey == NoShardKey)
    {
        ShardJob.Store(ShardJobActive, 0u);
        ShardDispatch.Store(0u, 0u);
        ShardDispatch.Store(1u, 1u);
        ShardDispatch.Store(2u, 1u);
        return;
    }

    const uint winningRoot = winningKey & ShardKeyRootMask;
    const uint sourcePlate = uint(LoadOwnersIn(winningRoot).GetBestPlate());
    const uint compSize = ShardSizeIn.Load(winningRoot);
    const uint plateTotal = ShardPlateTotalsIn.Load(sourcePlate);

    uint bestHost = 0u;
    uint bestVotes = 0u;

    for (uint plate = 0u; plate < StepParams.PlateCount; ++plate)
    {
        if (plate == sourcePlate)
        {
            continue;
        }

        const uint votes = ShardBorderVotesIn.Load(plate);

        if (votes > bestVotes)
        {
            bestVotes = votes;
            bestHost = plate;
        }
    }

    if (bestVotes == 0u)
    {
        ShardJob.Store(ShardJobActive, 0u);
        ShardDispatch.Store(0u, 0u);
        ShardDispatch.Store(1u, 1u);
        ShardDispatch.Store(2u, 1u);
        return;
    }

    ShardJob.Store(ShardJobActive, 1u);
    ShardJob.Store(ShardJobWinningRoot, winningRoot);
    ShardJob.Store(ShardJobSourcePlate, sourcePlate);
    ShardJob.Store(ShardJobTargetPlate, bestHost);
    ShardJob.Store(ShardJobWholePlate, (compSize >= plateTotal) ? 1u : 0u);

    PlateCapCenters.Store(sourcePlate, float4(0.0f, 0.0f, 0.0f, PlateCapNone));
    PlateCapCenters.Store(bestHost, float4(0.0f, 0.0f, 0.0f, PlateCapNone));

    ShardDispatch.Store(0u, (StepParams.PointCount + 63u) / 64u);
    ShardDispatch.Store(1u, 1u);
    ShardDispatch.Store(2u, 1u);
}

// Stage 7 (indirect): gather-transfer shard cells onto targetPlate's lattice (disjoint from sourcePlate: race-free).
// Checks worldPoint and its 8 neighbors so every world point in winningRoot that forward-maps to targetCell populates
// targetCell even when rotated HEALPix lattices round differently in the reverse direction.
[shader("compute")]
[numthreads(64, 1, 1)]
void TransferAbsorbedShardCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint targetCell = threadId.x;

    if (targetCell >= StepParams.PointCount)
    {
        return;
    }

    const uint winningRoot = ShardJobIn.Load(ShardJobWinningRoot);
    const uint sourcePlate = ShardJobIn.Load(ShardJobSourcePlate);
    const uint targetPlate = ShardJobIn.Load(ShardJobTargetPlate);

    const float3x4 targetRotation = LoadRotation(targetPlate);
    const float3 worldPos = PlateToWorld(HealpixPixToVec(targetCell, StepParams.HealpixOrder), targetRotation);
    const uint worldPoint = HealpixVecToPix(worldPos, StepParams.HealpixOrder);

    uint matchedWorldPoint = worldPoint;
    float3 matchedWorldPos = worldPos;
    bool inShard = (ShardParentIn.Load(worldPoint) == winningRoot);

    if (!inShard)
    {
        uint baseFace;
        int faceX;
        int faceY;
        HealpixDecode(worldPoint, StepParams.HealpixOrder, baseFace, faceX, faceY);

        for (uint direction = 0u; direction < 8u; ++direction)
        {
            const int nb = HealpixNeighbor(baseFace,
                                           faceX,
                                           faceY,
                                           k_NeighborDeltaX[direction],
                                           k_NeighborDeltaY[direction],
                                           StepParams.HealpixOrder);

            if (nb < 0 || ShardParentIn.Load(uint(nb)) != winningRoot)
            {
                continue;
            }

            const float3 nbWorldPos = HealpixPixToVec(uint(nb), StepParams.HealpixOrder);
            const uint nbTargetCell = HealpixVecToPix(WorldToPlate(nbWorldPos, targetRotation), StepParams.HealpixOrder);

            if (nbTargetCell == targetCell)
            {
                matchedWorldPoint = uint(nb);
                matchedWorldPos = nbWorldPos;
                inShard = true;
                break;
            }
        }
    }

    if (!inShard)
    {
        return;
    }

    const uint targetFlat = PlateCellIndex(targetPlate, targetCell, StepParams.PointCount);
    const CrustFlagBits targetFlags = LoadCrustFlags(targetFlat);

    if (targetFlags.IsAlive() && targetFlags.IsContinental())
    {
        return;
    }

    const float3x4 sourceRotation = LoadRotation(sourcePlate);
    uint sourceCell = HealpixVecToPix(WorldToPlate(matchedWorldPos, sourceRotation), StepParams.HealpixOrder);
    uint sourceFlat = PlateCellIndex(sourcePlate, sourceCell, StepParams.PointCount);
    CrustFlagBits sourceFlags = LoadCrustFlags(sourceFlat);

    if (!sourceFlags.IsAlive())
    {
        const OwnersData owners = LoadOwnersIn(matchedWorldPoint);

        if (owners.GetBestPlate() != int(sourcePlate) || owners.GetBestCell() < 0)
        {
            return;
        }

        sourceCell = uint(owners.GetBestCell());
        sourceFlat = PlateCellIndex(sourcePlate, sourceCell, StepParams.PointCount);
        sourceFlags = LoadCrustFlags(sourceFlat);

        if (!sourceFlags.IsAlive())
        {
            return;
        }
    }

    StoreCrustFlags(targetFlat, PackCrustFlags(true, sourceFlags.IsContinental()));
    StoreCrustState(targetFlat, LoadCrustState(sourceFlat));
}

// Stage 8 (indirect): clear transferred shard cells from sourcePlate (or all cells on whole-plate retirement).
[shader("compute")]
[numthreads(64, 1, 1)]
void ClearAbsorbedShardCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint sourceCell = threadId.x;

    if (sourceCell >= StepParams.PointCount)
    {
        return;
    }

    const uint sourcePlate = ShardJobIn.Load(ShardJobSourcePlate);
    const uint sourceFlat = PlateCellIndex(sourcePlate, sourceCell, StepParams.PointCount);

    if (!LoadCrustFlags(sourceFlat).IsAlive())
    {
        return;
    }

    if (ShardJobIn.Load(ShardJobWholePlate) != 0u)
    {
        StoreCrustFlags(sourceFlat, 0u);
        return;
    }

    const uint winningRoot = ShardJobIn.Load(ShardJobWinningRoot);
    const float3x4 sourceRotation = LoadRotation(sourcePlate);
    const float3 worldPos = PlateToWorld(HealpixPixToVec(sourceCell, StepParams.HealpixOrder), sourceRotation);
    const uint worldPoint = HealpixVecToPix(worldPos, StepParams.HealpixOrder);

    bool inShard = (ShardParentIn.Load(worldPoint) == winningRoot);

    if (!inShard)
    {
        uint baseFace;
        int faceX;
        int faceY;
        HealpixDecode(worldPoint, StepParams.HealpixOrder, baseFace, faceX, faceY);

        for (uint direction = 0u; direction < 8u; ++direction)
        {
            const int nb = HealpixNeighbor(baseFace,
                                           faceX,
                                           faceY,
                                           k_NeighborDeltaX[direction],
                                           k_NeighborDeltaY[direction],
                                           StepParams.HealpixOrder);

            if (nb < 0)
            {
                continue;
            }

            if (ShardParentIn.Load(uint(nb)) == winningRoot &&
                all(LoadOwnersIn(uint(nb)).Data.xy == int2(int(sourcePlate), int(sourceCell))))
            {
                inShard = true;
                break;
            }
        }
    }

    if (inShard)
    {
        StoreCrustFlags(sourceFlat, 0u);
    }
}

// Stage 9 (indirect): update world Owners and PreviousPlate so absorbed cells point at targetPlate.
[shader("compute")]
[numthreads(64, 1, 1)]
void RefreshOwnersAfterAbsorbCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint worldPoint = threadId.x;

    if (worldPoint >= StepParams.PointCount)
    {
        return;
    }

    const int sourcePlate = int(ShardJobIn.Load(ShardJobSourcePlate));
    const int targetPlate = int(ShardJobIn.Load(ShardJobTargetPlate));
    const uint winningRoot = ShardJobIn.Load(ShardJobWinningRoot);

    const OwnersData owners = LoadOwners(worldPoint);
    int bestPlate = owners.GetBestPlate();
    int bestCell = owners.GetBestCell();
    int secondPlate = owners.GetSecondPlate();
    int secondCell = owners.GetSecondCell();

    bool changed = false;

    if (secondPlate == sourcePlate && secondCell >= 0)
    {
        if (!LoadCrustFlagsIn(PlateCellIndex(uint(sourcePlate), uint(secondCell), StepParams.PointCount)).IsAlive())
        {
            secondPlate = -1;
            secondCell = -1;
            changed = true;
        }
    }

    const bool bestCleared = (ShardParentIn.Load(worldPoint) == winningRoot) ||
        (bestPlate == sourcePlate && bestCell >= 0 &&
         !LoadCrustFlagsIn(PlateCellIndex(uint(sourcePlate), uint(bestCell), StepParams.PointCount)).IsAlive());

    if (bestCleared)
    {
        const float3 worldPos = HealpixPixToVec(worldPoint, StepParams.HealpixOrder);
        const float3x4 targetRotation = LoadRotation(uint(targetPlate));
        const uint targetCell = HealpixVecToPix(WorldToPlate(worldPos, targetRotation), StepParams.HealpixOrder);
        const bool targetAlive = LoadCrustFlagsIn(PlateCellIndex(uint(targetPlate), targetCell, StepParams.PointCount)).IsAlive();

        if (targetAlive)
        {
            if (secondPlate == targetPlate)
            {
                secondPlate = -1;
                secondCell = -1;
            }

            bestPlate = targetPlate;
            bestCell = int(targetCell);
        }
        else
        {
            bestPlate = secondPlate;
            bestCell = secondCell;
            secondPlate = -1;
            secondCell = -1;
        }

        changed = true;
    }

    if (changed)
    {
        StoreOwners(worldPoint, int2(bestPlate, bestCell), int2(secondPlate, secondCell));

        if (bestCleared)
        {
            PreviousPlate.Store(worldPoint, (bestPlate >= 0) ? bestPlate : targetPlate);
        }
    }
}
