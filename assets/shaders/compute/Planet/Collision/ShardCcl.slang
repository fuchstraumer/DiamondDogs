implementing PlanetLab;
__include Core.Bindings;
__include Core.SubgroupOps;
__include Core.Types;
__include Core.HEALPix;

// Disconnected plate-shard absorption and tiny-plate retirement (R1 + R4).
//
// Runs after RefreshOwnersAfterCollisionCS and before CountLiveCellsCS (skipped when FrozenReferenceCrust is set).
// Uses 16x16 Morton tile-local union-find + seam stitching on the 8-connected world-grid Owners map to find every
// connected component of every plate simultaneously, picks the largest adjacent stable host plate per eligible
// component deterministically in one pass, and welds all non-conflicting shards in one O(PointCount) batch:
//   - tiny whole oceanic plates (< 1.0 % of sphere) or tiny whole microplates (< 0.4 % of sphere)
//   - detached continental-bearing shards (< 0.5 % of sphere, or < 1.0 % when >= 50 % continental)
//   - detached oceanic shards (< 0.5 % of sphere)
// SourceMask and TargetMask are kept disjoint per step (conflicted plates flip deterministically each step) so
// TransferAbsorbedShardCS never reads and writes the same plate concurrently.

internal static const uint NoShardRoot = 0xFFFFFFFFu;
internal static const uint NoShardHost = 0u;
internal static const uint ShardHostSizeCap = 0x07FFFFFFu;

// ShardJob word indices inside ShardState (16 uints starting at ShardJobBase = 64).
internal static const uint ShardJobSourceMask = ShardJobBase + 0u;
internal static const uint ShardJobTargetMask = ShardJobBase + 1u;
internal static const uint ShardJobRetiredMask = ShardJobBase + 2u;
internal static const uint ShardJobAcceptedSourceMask = ShardJobBase + 3u;
internal static const uint ShardJobAcceptedTargetMask = ShardJobBase + 4u;
internal static const uint ShardJobAcceptedRetiredMask = ShardJobBase + 5u;
// Every plate that a whole-plate (retiring) component voted for as its host.
internal static const uint ShardJobRetireHostMask = ShardJobBase + 6u;

// Groupshared storage for 16x16 world-grid tile union-find (256 Morton entries).
groupshared int SharedShardPlate[256];
groupshared uint SharedShardParent[256];
groupshared uint SharedTileUniform;


internal uint ShardHash(uint value)
{
    value ^= value >> 16u;
    value *= 0x7feb352du;
    value ^= value >> 15u;
    value *= 0x846ca68bu;
    value ^= value >> 16u;
    return value;
}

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

// UnionShardGlobal only ever decreases `SharedParent[x]` via Min, so 
// we can use lockfree path halving without races!
internal uint FindShardRootGlobal(uint pixelIndex)
{
    uint current = pixelIndex;

    while (true)
    {
        const uint parent = ShardCells.Load(current * ShardCellStride + ShardCellParent);

        if (parent == current)
        {
            return current;
        }

        const uint grandParent = ShardCells.Load(parent * ShardCellStride + ShardCellParent);
        if (grandParent < parent)
        {
            // atomic will be skipped once parent is already a root
            ShardCells.Min(current * ShardCellStride + ShardCellParent, grandParent);
        }

        current = grandParent;
    }
}

// readonly version of above for ShardFlattenAndCountCS
internal uint FindShardRootReadOnly(uint pixelIndex)
{
    uint current = pixelIndex;
    while (true)
    {
        const uint parent = ShardCells.Load(current * ShardCellStride + ShardCellParent);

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
            const uint previous = ShardCells.Min(rootB * ShardCellStride + ShardCellParent, rootA);

            if (previous == rootB)
            {
                break;
            }

            rootB = previous;
        }
        else
        {
            const uint previous = ShardCells.Min(rootA * ShardCellStride + ShardCellParent, rootB);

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
    // 0.1% of the sphere (about 0.5 million km^2): true microplates only. At 1% it retired Cocos-sized plates.
    return max(pointCount / 1000u, 32u);
}

internal uint ShardTinyMicroplateLimit(uint pointCount)
{
    return max(pointCount / 2500u, 16u);
}

internal uint ShardBareContLimit(uint pointCount)
{
    return max(pointCount / 100u, 32u);
}

internal bool IsEligibleShardComponent(uint compSize,
                                       uint compCont,
                                       uint plateTotal,
                                       uint plateCont,
                                       uint pointCount,
                                       out bool isWholePlate)
{
    const uint smallLimit = ShardSmallLimit(pointCount);
    const uint tinyOceanLimit = ShardTinyOceanLimit(pointCount);
    const uint tinyMicroLimit = ShardTinyMicroplateLimit(pointCount);
    const uint bareContLimit = ShardBareContLimit(pointCount);

    const bool isDisconnected = compSize < plateTotal;
    const bool isTinyWholeOcean = !isDisconnected && (plateCont == 0u) && (plateTotal < tinyOceanLimit);
    const bool isTinyWholeMicro = !isDisconnected && (plateTotal < tinyMicroLimit);
    const bool isSmallShard = isDisconnected && (compSize < smallLimit);
    const bool isBareContShard = isDisconnected && (compSize < bareContLimit) && (compCont * 2u >= compSize);

    isWholePlate = isTinyWholeOcean || isTinyWholeMicro;
    return isWholePlate || isSmallShard || isBareContShard;
}

internal uint PackShardHost(uint nbSize, uint nbPlate)
{
    return (min(nbSize, ShardHostSizeCap) << 5u) | (31u - nbPlate);
}

internal uint UnpackShardHostPlate(uint packedHost)
{
    return 31u - (packedHost & 31u);
}

internal bool RootIsAcceptedTransfer(uint worldPoint,
                                     int sourcePlateInt,
                                     uint acceptedSourceMask,
                                     uint acceptedTargetMask,
                                     out uint outSourcePlate,
                                     out uint outTargetPlate)
{
    outSourcePlate = 0u;
    outTargetPlate = 0u;

    if (sourcePlateInt < 0)
    {
        return false;
    }

    const uint sourcePlate = uint(sourcePlateInt);

    if ((acceptedSourceMask & (1u << sourcePlate)) == 0u)
    {
        return false;
    }

    const uint root = ShardCellsIn.Load(worldPoint * ShardCellStride + ShardCellParent);

    if (root == NoShardRoot)
    {
        return false;
    }

    const uint packedHost = ShardCellsIn.Load(root * ShardCellStride + ShardCellTargetPlate);

    if (packedHost == NoShardHost)
    {
        return false;
    }

    const uint targetPlate = UnpackShardHostPlate(packedHost);

    if ((acceptedTargetMask & (1u << targetPlate)) == 0u)
    {
        return false;
    }

    outSourcePlate = sourcePlate;
    outTargetPlate = targetPlate;
    return true;
}

internal bool PixelIsAcceptedTransfer(uint worldPoint,
                                      uint acceptedSourceMask,
                                      uint acceptedTargetMask,
                                      out uint outSourcePlate,
                                      out uint outTargetPlate)
{
    return RootIsAcceptedTransfer(worldPoint,
                                  LoadOwnersIn(worldPoint).GetBestPlate(),
                                  acceptedSourceMask,
                                  acceptedTargetMask,
                                  outSourcePlate,
                                  outTargetPlate);
}

internal static const uint NoShardCollisionPair = 0xFFFFFFFFu;

// Stage 0: gate the 8-pass shard absorption chain on cadence or a collision step.
// Writes 4 x 12-byte indirect dispatch slots into ShardDispatch (12 uints):
//   offset  0 (words 0.. 2): Stages 6-8 (Transfer/Clear/Refresh, 64-thread groups; overwritten by ShardFinalizeBatchCS)
//   offset 12 (words 3.. 5): Stages 1-2 (ShardTileUnionCS/ShardStitchSeamsCS, 256-thread groups)
//   offset 24 (words 6.. 8): Stages 3-4 (ShardFlattenAndCountCS/ShardPickHostsCS, 64-thread groups)
//   offset 36 (words 9..11): Stage 5    (ShardFinalizeBatchCS, 1 group)
[shader("compute")]
[numthreads(1, 1, 1)]
void ShardGateCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint stepIndex = uint(round(Globals.StepFrame.Time / max(Globals.StepFrame.TimeStepMy, 1.0e-6f)));
    const bool collisionRan = CollisionStateIn.Load(0u) != NoShardCollisionPair;
    const bool shouldRun = ((stepIndex % Globals.PlanetConfig.ShardCadenceSteps) == 0u) || collisionRan;

    const uint pointCount = Globals.StepFrame.PointCount;
    const uint groups256 = shouldRun ? ((pointCount + 255u) / 256u) : 0u;
    const uint groups64  = shouldRun ? ((pointCount + 63u) / 64u) : 0u;
    const uint groups1   = shouldRun ? 1u : 0u;

    ShardDispatch.Store(0u, 0u);
    ShardDispatch.Store(1u, 1u);
    ShardDispatch.Store(2u, 1u);

    ShardDispatch.Store(3u, groups256);
    ShardDispatch.Store(4u, 1u);
    ShardDispatch.Store(5u, 1u);

    ShardDispatch.Store(6u, groups64);
    ShardDispatch.Store(7u, 1u);
    ShardDispatch.Store(8u, 1u);

    ShardDispatch.Store(9u, groups1);
    ShardDispatch.Store(10u, 1u);
    ShardDispatch.Store(11u, 1u);
}

// Stage 1: 16x16 tile-local 8-connected union-find on world Owners and scratch buffer initialization.
[shader("compute")]
[numthreads(256, 1, 1)]
void ShardTileUnionCS(uint3 groupId : SV_GroupID, uint3 localId : SV_GroupThreadID)
{
    const uint localMorton = localId.x;
    const uint localX = CompactBits16(localMorton);
    const uint localY = CompactBits16(localMorton >> 1u);
    const uint pixel = (groupId.x << 8u) | localMorton;
    const bool inBounds = pixel < Globals.StepFrame.PointCount;
    const int plate = inBounds ? LoadOwnersIn(pixel).GetBestPlate() : -1;
    SharedShardPlate[localMorton] = plate;

    if (inBounds)
    {
        // Clear per-step scratch buffers in place so no separate transfer fill pass is needed.
        const uint shardBase = pixel * ShardCellStride;
        ShardCells.Store(shardBase + ShardCellSize, 0u);
        ShardCells.Store(shardBase + ShardCellContCount, 0u);
        ShardCells.Store(shardBase + ShardCellTargetPlate, NoShardHost);

        if (pixel < ShardStateWords)
        {
            ShardState.Store(pixel, 0u);
        }
    }

    if (localMorton == 0u)
    {
        SharedTileUniform = (plate >= 0) ? 1u : 0u;
    }

    // doing this wave-uniformity check does mean that we need 2 upfront barriers, but when it
    // does give us an early return, it should save a ton of work (and it will fire often, since
    // most tiles are uniform and made up of one plate, especially as order increases!)
    GroupMemoryBarrierWithGroupSync();

    // wave coalesced uniformity check: is this tile of the grid uniform in terms of plate assignment?
    if (SUBGROUP_CAP >= 1u)
    {
        const bool waveUniform = WaveActiveAllTrue(plate == SharedShardPlate[0u]);
        if (WaveIsFirstLane() && !waveUniform)
        {
            InterlockedAnd(SharedTileUniform, 0u);
        }
    }
    else if (plate != SharedShardPlate[0u])
    {
        InterlockedAnd(SharedTileUniform, 0u);
    }

    GroupMemoryBarrierWithGroupSync();

    if (SharedTileUniform != 0u)
    {
        if (inBounds)
        {
            ShardCells.Store(pixel * ShardCellStride + ShardCellParent, groupId.x << 8u);
        }

        return;
    }

    SharedShardParent[localMorton] = (plate >= 0) ? localMorton : NoShardRoot;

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

        if (localX > 0u && localY > 0u)
        {
            const uint swMorton = ShardLocalMorton(localX - 1u, localY - 1u);

            if (SharedShardPlate[swMorton] == plate)
            {
                UnionShardShared(localMorton, swMorton);
            }
        }

        if (localX < 15u && localY > 0u)
        {
            const uint seMorton = ShardLocalMorton(localX + 1u, localY - 1u);

            if (SharedShardPlate[seMorton] == plate)
            {
                UnionShardShared(localMorton, seMorton);
            }
        }
    }

    GroupMemoryBarrierWithGroupSync();

    if (inBounds)
    {
        if (plate >= 0)
        {
            const uint localRoot = FindShardRootShared(localMorton);
            ShardCells.Store(pixel * ShardCellStride + ShardCellParent, (groupId.x << 8u) | localRoot);
        }
        else
        {
            ShardCells.Store(pixel * ShardCellStride + ShardCellParent, NoShardRoot);
        }
    }
}

groupshared int SharedEdgePlate[64];
groupshared int SharedEdgeNbPlate[64];

// Stage 2: stitch 16x16 tile borders and HEALPix base-face seams across all 8 neighbors.
[shader("compute")]
[numthreads(64, 1, 1)]
void ShardStitchSeamsCS(uint3 groupId : SV_GroupID, uint3 localId : SV_GroupThreadID)
{
    const uint laneID = localId.x;
    const uint edge = laneID >> 4u; // 0=W, 1=S, 2=E, 3=N
    // do laneID & 15 to get the position within the edge (0-15)
    const uint laneInEdge = laneID & 0xFu;

    const uint localX = (edge == 0u) ? 0u : ((edge == 2u) ? 15u : laneInEdge);
    const uint localY = (edge == 1u) ? 0u : ((edge == 3u) ? 15u : laneInEdge);
    const uint pixel = (groupId.x << 8u) | ShardLocalMorton(localX, localY);
    
    const uint order = Globals.StepFrame.HealpixOrder;
    const uint sideLength = 1u << order;
    const bool inBounds = pixel < Globals.StepFrame.PointCount;
    const int plate = inBounds ? LoadOwnersIn(pixel).GetBestPlate() : -1;

    uint baseFace = 0u;
    uint pixelX = 0u;
    uint pixelY = 0u;
    uint nbPixel = 0u;
    int nbPlate = -1;

    if (inBounds)
    {
        HealpixDecode(pixel, order, baseFace, pixelX, pixelY);

        if (edge == 0u && pixelX > 0u)
        {
            nbPixel = HealpixEncode(baseFace, pixelX - 1u, pixelY, order);
            nbPlate = LoadOwnersIn(nbPixel).GetBestPlate();
        }
        else if (edge == 1u && pixelY > 0u)
        {
            nbPixel = HealpixEncode(baseFace, pixelX, pixelY - 1u, order);
            nbPlate = LoadOwnersIn(nbPixel).GetBestPlate();
        }
        else if (edge == 2u && (pixelX + 1u < sideLength))
        {
            nbPixel = HealpixEncode(baseFace, pixelX + 1u, pixelY, order);
            nbPlate = LoadOwnersIn(nbPixel).GetBestPlate();
        }
    }

    SharedEdgePlate[laneID] = plate;
    SharedEdgeNbPlate[laneID] = nbPlate;
    GroupMemoryBarrierWithGroupSync();

    if (!inBounds || plate < 0)
    {
        return;
    }

    const uint edgeBase = edge << 4u;
    
    // cardinal W and S edges: union only at the start of runs, collapses 16->1
    if ((edge == 0u || edge == 1u) && nbPlate == plate)
    {
        const bool sameRunAsPrev =
            (laneInEdge > 0u) &&
            (SharedEdgePlate[edgeBase + laneInEdge - 1u] == plate) &&
            (SharedEdgeNbPlate[edgeBase + laneInEdge - 1u] == plate);
        
        if (!sameRunAsPrev)
        {
            UnionShardGlobal(pixel, nbPixel);
        }
    }

    // diagonal SW across west edge
    if (edge == 0u && pixelX > 0u && pixelY > 0u)
    {
        if (laneInEdge == 0u)
        {
            // tile corner (0.0) -> diagonally SW, check directly
            const uint swCorner = HealpixEncode(baseFace, pixelX - 1u, pixelY - 1u, order);
            if (LoadOwnersIn(swCorner).GetBestPlate() == plate)
            {
                UnionShardGlobal(pixel, swCorner);
            }
        }
        else if ((SharedEdgeNbPlate[laneInEdge - 1u] == plate) &&
                 (SharedEdgePlate[laneInEdge - 1u] != plate) &&
                 (nbPlate != plate))
        {
            // checkerboard diagonal across West seam
            const uint otherPixel = HealpixEncode(baseFace, pixelX - 1u, pixelY - 1u, order);
            UnionShardGlobal(pixel, otherPixel);
        }
    }

    // diagonals SW and SE across south edge
    if (edge == 1u && pixelY > 0u)
    {
        if ((laneInEdge > 0u) &&
            (SharedEdgeNbPlate[edgeBase + laneInEdge - 1u] == plate) &&
            (SharedEdgePlate[edgeBase + laneInEdge - 1u] != plate) &&
            (nbPlate != plate))
        {
            const uint otherPixel = HealpixEncode(baseFace, pixelX - 1u, pixelY - 1u, order);
            UnionShardGlobal(pixel, otherPixel);
        }

        if ((laneInEdge < 15u) &&
            (SharedEdgeNbPlate[edgeBase + laneInEdge + 1u] == plate) &&
            (SharedEdgePlate[edgeBase + laneInEdge + 1u] != plate) &&
            (nbPlate != plate))
        {
            const uint otherPixel = HealpixEncode(baseFace, pixelX + 1u, pixelY - 1u, order);
            UnionShardGlobal(pixel, otherPixel);
        }
        else if ((laneInEdge == 15u) && (pixelX + 1u < sideLength))
        {
            // tile corner (15,0), diagonally SE, check directly
            const uint seCorner = HealpixEncode(baseFace, pixelX + 1u, pixelY - 1u, order);
            if (LoadOwnersIn(seCorner).GetBestPlate() == plate)
            {
                UnionShardGlobal(pixel, seCorner);
            }
        }
    }

    // final case: diagonal SE across East edge (edge 2, laneInEdge>0; laneInEdge==0 was prev case)
    if ((edge == 2u) && (laneInEdge > 0u) && (pixelX + 1u < sideLength) && (pixelY > 0u))
    {
        if ((SharedEdgeNbPlate[edgeBase + laneInEdge - 1u] == plate) &&
            (SharedEdgePlate[edgeBase + laneInEdge - 1u] != plate) &&
            (nbPlate != plate))
        {
            const uint otherPixel = HealpixEncode(baseFace, pixelX + 1u, pixelY - 1u, order);
            UnionShardGlobal(pixel, otherPixel);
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
    for (uint dirIndex = 0u; dirIndex < 8u; ++dirIndex)
    {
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

    if (pixel >= Globals.StepFrame.PointCount)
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

    const uint initialParent = ShardCells.Load(pixel * ShardCellStride + ShardCellParent);
    uint root = 0u;

    if (SUBGROUP_CAP >= 1u && WaveActiveAllEqual(initialParent))
    {
        const uint firstRoot = WaveIsFirstLane() ? FindShardRootReadOnly(initialParent) : 0u;
        root = WaveReadLaneFirst(firstRoot);
    }
    else
    {
        root = FindShardRootReadOnly(initialParent);
    }

    if (root != initialParent)
    {
        ShardCells.Store(pixel * ShardCellStride + ShardCellParent, root);
    }

    const CrustFlagBits flags = LoadCrustFlagsIn(PlateCellReadAddress(uint(plate), uint(cell), Globals.StepFrame.PointCount));
    const uint isCont = flags.IsContinental() ? 1u : 0u;
    const uint rootBase = root * ShardCellStride;

    if (SUBGROUP_CAP >= 1u && WaveActiveAllEqual(root))
    {
        const uint waveCount = WaveActiveCountBits(true);
        const uint waveCont = WaveActiveSum(isCont);

        if (WaveIsFirstLane())
        {
            ShardCells.Add(rootBase + ShardCellSize, waveCount);

            if (waveCont > 0u)
            {
                ShardCells.Add(rootBase + ShardCellContCount, waveCont);
            }
        }
    }
    else
    {
        ShardCells.Add(rootBase + ShardCellSize, 1u);

        if (isCont != 0u)
        {
            ShardCells.Add(rootBase + ShardCellContCount, 1u);
        }
    }

    const uint plateUint = uint(plate);

    if (SUBGROUP_CAP >= 1u && WaveActiveAllEqual(plateUint))
    {
        const uint waveCount = WaveActiveCountBits(true);
        const uint waveCont = WaveActiveSum(isCont);

        if (WaveIsFirstLane())
        {
            ShardState.Add(plateUint, waveCount);

            if (waveCont > 0u)
            {
                ShardState.Add(32u + plateUint, waveCont);
            }
        }
    }
    else
    {
        ShardState.Add(plateUint, 1u);

        if (isCont != 0u)
        {
            ShardState.Add(32u + plateUint, 1u);
        }
    }
}

// Stage 4: for every eligible shard or tiny plate simultaneously, pick the largest adjacent stable host plate
// deterministically via ShardCells[root * ShardCellStride + ShardCellTargetPlate] and record participating
// source/target/retired plate masks.
[shader("compute")]
[numthreads(64, 1, 1)]
void ShardPickHostsCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint pixel = threadId.x;
    const uint pointCount = Globals.StepFrame.PointCount;
    uint localSourceMask = 0u;
    uint localTargetMask = 0u;
    uint localRetiredMask = 0u;
    uint localRetireHostMask = 0u;

    if (pixel < pointCount)
    {
        const int plate = LoadOwnersIn(pixel).GetBestPlate();

        if (plate >= 0)
        {
            const uint root = ShardCells.Load(pixel * ShardCellStride + ShardCellParent);
            const uint rootBase = root * ShardCellStride;
            const uint compSize = ShardCells.Load(rootBase + ShardCellSize);
            const uint compCont = ShardCells.Load(rootBase + ShardCellContCount);
            const uint plateTotal = ShardState.Load(uint(plate));
            const uint plateCont = ShardState.Load(32u + uint(plate));

            bool isWholePlate = false;

            if (IsEligibleShardComponent(compSize, compCont, plateTotal, plateCont, pointCount, isWholePlate))
            {
                const uint smallLimit = ShardSmallLimit(pointCount);
                uint baseFace;
                uint pixelX;
                uint pixelY;
                HealpixDecode(pixel, Globals.StepFrame.HealpixOrder, baseFace, pixelX, pixelY);

                uint bestPackedHost = NoShardHost;
                uint pixelHostMask = 0u;

                // All 8 neighbors: components are 8-connected, so a shard can touch its host only at a corner.
                [unroll]
                for (uint dirIndex = 0u; dirIndex < 8u; ++dirIndex)
                {
                    const int nbPixel = HealpixNeighbor(baseFace,
                                                        int(pixelX),
                                                        int(pixelY),
                                                        k_NeighborDeltaX[dirIndex],
                                                        k_NeighborDeltaY[dirIndex],
                                                        Globals.StepFrame.HealpixOrder);

                    if (nbPixel < 0)
                    {
                        continue;
                    }

                    const int nbPlate = LoadOwnersIn(uint(nbPixel)).GetBestPlate();

                    if (nbPlate < 0 || nbPlate == plate)
                    {
                        continue;
                    }

                    const uint nbRoot = ShardCells.Load(uint(nbPixel) * ShardCellStride + ShardCellParent);
                    const uint nbRootBase = nbRoot * ShardCellStride;
                    const uint nbSize = ShardCells.Load(nbRootBase + ShardCellSize);

                    if (nbSize <= compSize || nbSize < smallLimit)
                    {
                        continue;
                    }

                    const uint nbCont = ShardCells.Load(nbRootBase + ShardCellContCount);
                    const uint nbPlateTotal = ShardState.Load(uint(nbPlate));
                    const uint nbPlateCont = ShardState.Load(32u + uint(nbPlate));
                    bool nbWholePlate = false;

                    if (IsEligibleShardComponent(nbSize, nbCont, nbPlateTotal, nbPlateCont, pointCount, nbWholePlate))
                    {
                        continue;
                    }

                    bestPackedHost = max(bestPackedHost, PackShardHost(nbSize, uint(nbPlate)));
                    pixelHostMask |= (1u << uint(nbPlate));
                }

                localTargetMask |= pixelHostMask;

                if (bestPackedHost != NoShardHost)
                {
                    ShardCells.Max(rootBase + ShardCellTargetPlate, bestPackedHost);
                    localSourceMask = 1u << uint(plate);

                    if (isWholePlate)
                    {
                        localRetiredMask = localSourceMask;
                        localRetireHostMask = pixelHostMask;
                    }
                }
            }
        }
    }

    if (SUBGROUP_CAP >= 1u)
    {
        const uint waveSource = WaveActiveBitOr(localSourceMask);
        const uint waveTarget = WaveActiveBitOr(localTargetMask);
        const uint waveRetired = WaveActiveBitOr(localRetiredMask);
        const uint waveRetireHost = WaveActiveBitOr(localRetireHostMask);

        if (WaveIsFirstLane())
        {
            if (waveSource != 0u)
            {
                ShardState.Or(ShardJobSourceMask, waveSource);
            }

            if (waveTarget != 0u)
            {
                ShardState.Or(ShardJobTargetMask, waveTarget);
            }

            if (waveRetired != 0u)
            {
                ShardState.Or(ShardJobRetiredMask, waveRetired);
            }

            if (waveRetireHost != 0u)
            {
                ShardState.Or(ShardJobRetireHostMask, waveRetireHost);
            }
        }
    }
    else
    {
        if (localSourceMask != 0u)
        {
            ShardState.Or(ShardJobSourceMask, localSourceMask);
        }

        if (localTargetMask != 0u)
        {
            ShardState.Or(ShardJobTargetMask, localTargetMask);
        }

        if (localRetiredMask != 0u)
        {
            ShardState.Or(ShardJobRetiredMask, localRetiredMask);
        }

        if (localRetireHostMask != 0u)
        {
            ShardState.Or(ShardJobRetireHostMask, localRetireHostMask);
        }
    }
}

// Stage 5: resolve disjoint AcceptedSourceMask / AcceptedTargetMask in one wave, invalidate modified plates'
// bounding caps, and write the indirect dispatch count.
[shader("compute")]
[numthreads(32, 1, 1)]
void ShardFinalizeBatchCS(uint3 laneInGroup : SV_GroupThreadID)
{
    const uint plate = laneInGroup.x;
    const uint plateCount = Globals.StepFrame.PlateCount;
    const bool isPlate = plate < plateCount;

    const uint sourceMask = ShardState.Load(ShardJobSourceMask);
    const uint targetMask = ShardState.Load(ShardJobTargetMask);
    const uint retiredMask = ShardState.Load(ShardJobRetiredMask);
    const uint retireHostMask = ShardState.Load(ShardJobRetireHostMask);

    const uint bit = isPlate ? (1u << plate) : 0u;
    const bool wantsSource = (sourceMask & bit) != 0u;
    const bool wantsTarget = (targetMask & bit) != 0u;

    bool acceptSource = false;
    bool acceptTarget = false;

    if (wantsSource && !wantsTarget)
    {
        acceptSource = true;
    }
    else if (!wantsSource && wantsTarget)
    {
        acceptTarget = true;
    }
    else if (wantsSource && wantsTarget)
    {
        // Deterministic per-step split so a plate that is both losing and absorbing shards never aliases
        // CrustFlags/CrustState within one Transfer dispatch; the opposite direction runs on the next step.
        const uint flip = ShardHash(asuint(Globals.StepFrame.Time) ^ (plate * 0x9e3779b9u) ^ 0x5bd1e995u);
        acceptSource = (flip & 1u) == 0u;
        acceptTarget = !acceptSource;
    }

    uint acceptedSourceMask = Group32ReduceBitOr(plate, acceptSource ? bit : 0u);
    uint acceptedTargetMask = Group32ReduceBitOr(plate, acceptTarget ? bit : 0u);

    // Guarantee forward progress if every active plate was conflicted and all flipped to the same side.
    if (sourceMask != 0u && targetMask != 0u)
    {
        if (acceptedSourceMask == 0u)
        {
            const uint forcedBit = 1u << firstbitlow(sourceMask);
            acceptedSourceMask |= forcedBit;
            acceptedTargetMask &= ~forcedBit;
        }
        else if (acceptedTargetMask == 0u)
        {
            const uint forcedBit = 1u << firstbitlow(targetMask);
            acceptedTargetMask |= forcedBit;
            acceptedSourceMask &= ~forcedBit;
        }
    }

    // A retirement clears every cell of the plate, so it is safe only when each host it can transfer to is
    // accepted as a target. Otherwise the plate stays a normal source: accepted pixels move, the rest stay alive,
    // and it retires on a later step. Without this, a refused host destroyed the whole plate's crust.
    const bool everyRetireHostAccepted = (retireHostMask & ~acceptedTargetMask) == 0u;
    const uint acceptedRetiredMask = everyRetireHostAccepted ? (retiredMask & acceptedSourceMask) : 0u;
    const bool hasWork = (acceptedSourceMask != 0u) && (acceptedTargetMask != 0u);

    if (hasWork && isPlate && (((acceptedSourceMask | acceptedTargetMask) & bit) != 0u))
    {
        StorePlateCapCenter(plate, float4(0.0f, 0.0f, 0.0f, PlateCapNone));
    }

    if (plate != 0u)
    {
        return;
    }

    ShardState.Store(ShardJobAcceptedSourceMask, hasWork ? acceptedSourceMask : 0u);
    ShardState.Store(ShardJobAcceptedTargetMask, hasWork ? acceptedTargetMask : 0u);
    ShardState.Store(ShardJobAcceptedRetiredMask, hasWork ? acceptedRetiredMask : 0u);

    ShardDispatch.Store(0u, hasWork ? ((Globals.StepFrame.PointCount + 63u) / 64u) : 0u);
    ShardDispatch.Store(1u, 1u);
    ShardDispatch.Store(2u, 1u);
}

// Stage 6 (indirect): transfer all accepted shard cells onto their host plates in one O(PointCount) pass.
// Gather, not scatter: each thread is one cell index on every accepted host plate. It finds the world pixel under
// that host cell and copies the shard crust seen there. A scatter from world pixels left host cells that no pixel
// hit; when the host rotated later, world pixels landed on those dead cells and the gap fill made new-ocean specks.
// Each host cell is written by its own thread only, and host and source plates are disjoint, so the pass is
// race-free and deterministic. Two host cells over one world pixel both copy that pixel's crust (no hole).
