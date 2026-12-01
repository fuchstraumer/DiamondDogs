implementing PlanetLab;
__include Buffers;
__include HEALPix;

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

static const uint NoShardRoot = 0xFFFFFFFFu;
static const uint NoShardHost = 0u;
static const uint ShardHostSizeCap = 0x07FFFFFFu;

// ShardJob word indices (16 uints total).
static const uint ShardJobSourceMask = 0u;
static const uint ShardJobTargetMask = 1u;
static const uint ShardJobRetiredMask = 2u;
static const uint ShardJobAcceptedSourceMask = 3u;
static const uint ShardJobAcceptedTargetMask = 4u;
static const uint ShardJobAcceptedRetiredMask = 5u;
// Every plate that a whole-plate (retiring) component voted for as its host.
static const uint ShardJobRetireHostMask = 6u;

// Groupshared storage for 16x16 world-grid tile union-find (256 Morton entries).
groupshared int SharedShardPlate[256];
groupshared uint SharedShardParent[256];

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

    const uint root = ShardParentIn.Load(worldPoint);

    if (root == NoShardRoot)
    {
        return false;
    }

    const uint packedHost = ShardTargetPlateIn.Load(root);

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

// Stage 1: 16x16 tile-local 8-connected union-find on world Owners and scratch buffer initialization.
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
        ShardTargetPlate.Store(pixel, NoShardHost);

        if (pixel < 64u)
        {
            ShardPlateTotals.Store(pixel, 0u);
        }

        if (pixel < 16u)
        {
            ShardJob.Store(pixel, 0u);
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
            ShardParent.Store(pixel, (groupId.x << 8u) | localRoot);
        }
        else
        {
            ShardParent.Store(pixel, NoShardRoot);
        }
    }
}

// Stage 2: stitch 16x16 tile borders and HEALPix base-face seams across all 8 neighbors.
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

    if ((localX == 0u || localY == 0u) && pixelX > 0u && pixelY > 0u)
    {
        const uint swPixel = HealpixEncode(baseFace, pixelX - 1u, pixelY - 1u, order);

        if (LoadOwnersIn(swPixel).GetBestPlate() == plate)
        {
            UnionShardGlobal(pixel, swPixel);
        }
    }

    if ((localX == 15u || localY == 0u) && (pixelX + 1u < sideLength) && pixelY > 0u)
    {
        const uint sePixel = HealpixEncode(baseFace, pixelX + 1u, pixelY - 1u, order);

        if (LoadOwnersIn(sePixel).GetBestPlate() == plate)
        {
            UnionShardGlobal(pixel, sePixel);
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

// Stage 4: for every eligible shard or tiny plate simultaneously, pick the largest adjacent stable host plate
// deterministically via ShardTargetPlate[root] and record participating source/target/retired plate masks.
[shader("compute")]
[numthreads(64, 1, 1)]
void ShardPickHostsCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint pixel = threadId.x;
    const uint pointCount = StepParams.PointCount;
    uint localSourceMask = 0u;
    uint localTargetMask = 0u;
    uint localRetiredMask = 0u;
    uint localRetireHostMask = 0u;

    if (pixel < pointCount)
    {
        const int plate = LoadOwnersIn(pixel).GetBestPlate();

        if (plate >= 0)
        {
            const uint root = ShardParentIn.Load(pixel);
            const uint compSize = ShardSizeIn.Load(root);
            const uint compCont = ShardContCountIn.Load(root);
            const uint plateTotal = ShardPlateTotalsIn.Load(uint(plate));
            const uint plateCont = ShardPlateTotalsIn.Load(32u + uint(plate));

            bool isWholePlate = false;

            if (IsEligibleShardComponent(compSize, compCont, plateTotal, plateCont, pointCount, isWholePlate))
            {
                const uint smallLimit = ShardSmallLimit(pointCount);
                uint baseFace;
                uint pixelX;
                uint pixelY;
                HealpixDecode(pixel, StepParams.HealpixOrder, baseFace, pixelX, pixelY);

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

                    if (nbSize <= compSize || nbSize < smallLimit)
                    {
                        continue;
                    }

                    const uint nbCont = ShardContCountIn.Load(nbRoot);
                    const uint nbPlateTotal = ShardPlateTotalsIn.Load(uint(nbPlate));
                    const uint nbPlateCont = ShardPlateTotalsIn.Load(32u + uint(nbPlate));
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
                    ShardTargetPlate.Max(root, bestPackedHost);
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

    const uint waveSource = WaveActiveBitOr(localSourceMask);
    const uint waveTarget = WaveActiveBitOr(localTargetMask);
    const uint waveRetired = WaveActiveBitOr(localRetiredMask);
    const uint waveRetireHost = WaveActiveBitOr(localRetireHostMask);

    if (WaveIsFirstLane())
    {
        if (waveSource != 0u)
        {
            ShardJob.Or(ShardJobSourceMask, waveSource);
        }

        if (waveTarget != 0u)
        {
            ShardJob.Or(ShardJobTargetMask, waveTarget);
        }

        if (waveRetired != 0u)
        {
            ShardJob.Or(ShardJobRetiredMask, waveRetired);
        }

        if (waveRetireHost != 0u)
        {
            ShardJob.Or(ShardJobRetireHostMask, waveRetireHost);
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
    const uint plateCount = StepParams.PlateCount;
    const bool isPlate = plate < plateCount;

    const uint sourceMask = ShardJob.Load(ShardJobSourceMask);
    const uint targetMask = ShardJob.Load(ShardJobTargetMask);
    const uint retiredMask = ShardJob.Load(ShardJobRetiredMask);
    const uint retireHostMask = ShardJob.Load(ShardJobRetireHostMask);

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
        const uint flip = ShardHash(asuint(MovePlatesConstants.Time) ^ (plate * 0x9e3779b9u) ^ 0x5bd1e995u);
        acceptSource = (flip & 1u) == 0u;
        acceptTarget = !acceptSource;
    }

    uint acceptedSourceMask = WaveActiveBitOr(acceptSource ? bit : 0u);
    uint acceptedTargetMask = WaveActiveBitOr(acceptTarget ? bit : 0u);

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
        PlateCapCenters.Store(plate, float4(0.0f, 0.0f, 0.0f, PlateCapNone));
    }

    if (plate != 0u)
    {
        return;
    }

    ShardJob.Store(ShardJobAcceptedSourceMask, hasWork ? acceptedSourceMask : 0u);
    ShardJob.Store(ShardJobAcceptedTargetMask, hasWork ? acceptedTargetMask : 0u);
    ShardJob.Store(ShardJobAcceptedRetiredMask, hasWork ? acceptedRetiredMask : 0u);

    ShardDispatch.Store(0u, hasWork ? ((StepParams.PointCount + 63u) / 64u) : 0u);
    ShardDispatch.Store(1u, 1u);
    ShardDispatch.Store(2u, 1u);
}

// Stage 6 (indirect): transfer all accepted shard cells onto their host plates in one O(PointCount) pass.
// Gather, not scatter: each thread is one cell index on every accepted host plate. It finds the world pixel under
// that host cell and copies the shard crust seen there. A scatter from world pixels left host cells that no pixel
// hit; when the host rotated later, world pixels landed on those dead cells and the gap fill made new-ocean specks.
// Each host cell is written by its own thread only, and host and source plates are disjoint, so the pass is
// race-free and deterministic. Two host cells over one world pixel both copy that pixel's crust (no hole).
[shader("compute")]
[numthreads(64, 1, 1)]
void TransferAbsorbedShardCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint targetCell = threadId.x;
    const uint pointCount = StepParams.PointCount;

    if (targetCell >= pointCount)
    {
        return;
    }

    const uint acceptedSourceMask = ShardJobIn.Load(ShardJobAcceptedSourceMask);
    const uint acceptedTargetMask = ShardJobIn.Load(ShardJobAcceptedTargetMask);
    const uint order = StepParams.HealpixOrder;
    const float3 cellPlatePos = HealpixPixToVec(targetCell, order);
    uint targetMask = acceptedTargetMask;

    while (targetMask != 0u)
    {
        const uint targetPlate = firstbitlow(targetMask);
        targetMask &= (targetMask - 1u);

        const uint worldPoint = HealpixVecToPix(PlateToWorld(cellPlatePos, LoadRotation(targetPlate)), order);
        uint sourcePlate = 0u;
        uint hostPlate = 0u;

        if (!PixelIsAcceptedTransfer(worldPoint, acceptedSourceMask, acceptedTargetMask, sourcePlate, hostPlate))
        {
            continue;
        }

        if (hostPlate != targetPlate)
        {
            continue;
        }

        const uint targetFlat = PlateCellIndex(targetPlate, targetCell, pointCount);
        const CrustFlagBits targetFlags = LoadCrustFlags(targetFlat);

        if (targetFlags.IsAlive() && targetFlags.IsContinental())
        {
            continue;
        }

        const int sourceCellInt = LoadOwnersIn(worldPoint).GetBestCell();

        if (sourceCellInt < 0)
        {
            continue;
        }

        const uint sourceFlat = PlateCellIndex(sourcePlate, uint(sourceCellInt), pointCount);
        const CrustFlagBits sourceFlags = LoadCrustFlags(sourceFlat);

        if (!sourceFlags.IsAlive())
        {
            continue;
        }

        StoreCrustFlags(targetFlat, PackCrustFlags(true, sourceFlags.IsContinental()));
        StoreCrustState(targetFlat, LoadCrustState(sourceFlat));
    }
}

// Stage 7 (indirect): clear transferred shard cells from their source plates (and all cells on retired whole plates).
[shader("compute")]
[numthreads(64, 1, 1)]
void ClearAbsorbedShardCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint pixel = threadId.x;
    const uint pointCount = StepParams.PointCount;

    if (pixel >= pointCount)
    {
        return;
    }

    const uint acceptedSourceMask = ShardJobIn.Load(ShardJobAcceptedSourceMask);
    const uint acceptedTargetMask = ShardJobIn.Load(ShardJobAcceptedTargetMask);
    const uint acceptedRetiredMask = ShardJobIn.Load(ShardJobAcceptedRetiredMask);

    // Whole-plate retirements clear every live cell on each retired plate, including hidden overlapped cells.
    uint retiredMask = acceptedRetiredMask;

    while (retiredMask != 0u)
    {
        const uint retiredPlate = firstbitlow(retiredMask);
        retiredMask &= (retiredMask - 1u);

        const uint retiredFlat = PlateCellIndex(retiredPlate, pixel, pointCount);

        if (LoadCrustFlags(retiredFlat).IsAlive())
        {
            StoreCrustFlags(retiredFlat, 0u);
        }
    }

    // Gather over source cells, like the transfer: each thread is one cell index on every accepted source plate.
    // A scatter from world pixels cleared only the cells some pixel showed; the hidden cells stayed alive and came
    // back as dots of the old plate (and then specks) when it moved.
    const uint order = StepParams.HealpixOrder;
    const float3 cellPlatePos = HealpixPixToVec(pixel, order);
    uint sourceMask = acceptedSourceMask & ~acceptedRetiredMask;

    while (sourceMask != 0u)
    {
        const uint sourcePlate = firstbitlow(sourceMask);
        sourceMask &= (sourceMask - 1u);

        const uint sourceFlat = PlateCellIndex(sourcePlate, pixel, pointCount);

        if (!LoadCrustFlags(sourceFlat).IsAlive())
        {
            continue;
        }

        const uint worldPoint = HealpixVecToPix(PlateToWorld(cellPlatePos, LoadRotation(sourcePlate)), order);
        uint pixelSource = 0u;
        uint pixelTarget = 0u;

        if (!PixelIsAcceptedTransfer(worldPoint, acceptedSourceMask, acceptedTargetMask, pixelSource, pixelTarget))
        {
            continue;
        }

        if (pixelSource != sourcePlate)
        {
            continue;
        }

        StoreCrustFlags(sourceFlat, 0u);
    }
}

// Stage 8 (indirect): update world Owners and PreviousPlate so absorbed cells point at their host plates.
[shader("compute")]
[numthreads(64, 1, 1)]
void RefreshOwnersAfterAbsorbCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint worldPoint = threadId.x;
    const uint pointCount = StepParams.PointCount;

    if (worldPoint >= pointCount)
    {
        return;
    }

    const uint acceptedSourceMask = ShardJobIn.Load(ShardJobAcceptedSourceMask);
    const uint acceptedTargetMask = ShardJobIn.Load(ShardJobAcceptedTargetMask);

    const OwnersData owners = LoadOwners(worldPoint);
    int bestPlate = owners.GetBestPlate();
    int bestCell = owners.GetBestCell();
    int secondPlate = owners.GetSecondPlate();
    int secondCell = owners.GetSecondCell();

    bool changed = false;

    if (secondPlate >= 0 && secondCell >= 0 && ((acceptedSourceMask & (1u << uint(secondPlate))) != 0u))
    {
        if (!LoadCrustFlagsIn(PlateCellIndex(uint(secondPlate), uint(secondCell), pointCount)).IsAlive())
        {
            secondPlate = -1;
            secondCell = -1;
            changed = true;
        }
    }

    uint sourcePlate = 0u;
    uint targetPlate = 0u;
    const bool acceptedTransfer =
        RootIsAcceptedTransfer(worldPoint, bestPlate, acceptedSourceMask, acceptedTargetMask, sourcePlate, targetPlate);
    const bool bestCleared = acceptedTransfer ||
        (bestPlate >= 0 && bestCell >= 0 && ((acceptedSourceMask & (1u << uint(bestPlate))) != 0u) &&
         !LoadCrustFlagsIn(PlateCellIndex(uint(bestPlate), uint(bestCell), pointCount)).IsAlive());

    if (bestCleared)
    {
        bool assignedHost = false;

        if (acceptedTransfer)
        {
            const float3 worldPos = HealpixPixToVec(worldPoint, StepParams.HealpixOrder);
            const float3x4 targetRotation = LoadRotation(targetPlate);
            const uint targetCell = HealpixVecToPix(WorldToPlate(worldPos, targetRotation), StepParams.HealpixOrder);
            const bool targetAlive = LoadCrustFlagsIn(PlateCellIndex(targetPlate, targetCell, pointCount)).IsAlive();

            if (targetAlive)
            {
                if (secondPlate == int(targetPlate))
                {
                    secondPlate = -1;
                    secondCell = -1;
                }

                bestPlate = int(targetPlate);
                bestCell = int(targetCell);
                assignedHost = true;
            }
        }

        if (!assignedHost)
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

        // a pixel left with no plate keeps its old PreviousPlate: -1 here made the next gap fill encode plate 31
        const int previousPlate = (bestPlate >= 0) ? bestPlate : (acceptedTransfer ? int(targetPlate) : -1);

        if (bestCleared && previousPlate >= 0)
        {
            PreviousPlate.Store(worldPoint, previousPlate);
        }
    }
}
