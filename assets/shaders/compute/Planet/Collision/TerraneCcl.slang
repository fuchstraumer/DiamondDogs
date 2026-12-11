implementing PlanetLab;
__include Core.Bindings;
__include Core.Types;
__include Core.HEALPix;
__include Collision.Detect;

// Groupshared storage for Allegretti 2x2 BKE tile-local union-find (8x8 blocks = 64 Morton entries).
groupshared uint SharedBlockMask[64];
groupshared uint SharedBlockParent[64];


uint LocalBlockMorton(uint localBlockX, uint localBlockY)
{
    return SpreadBits16(localBlockX) | (SpreadBits16(localBlockY) << 1u);
}

uint LoadBlockContinentalMask(uint plate, uint firstPixelInBlock, out uint oceanCount)
{
    const uint flatBase = PlateCellReadAddress(plate, firstPixelInBlock, Globals.StepFrame.PointCount);
    if (flatBase == NoCell)
    {
        oceanCount = 0u;
        return 0u;
    }
    if (CRUST_FLAG_BYTES)
    {
        const uint packed4 = CrustFlagsPackedIn.Load(flatBase >> 2u);
        // Bit 0 = alive, bit 1 = continental; bit is 1 iff both alive and continental are set.
        const uint aliveBits = packed4 & 0x01010101u;
        const uint contFlagBits = (packed4 >> 1u) & 0x01010101u;
        const uint bothBits = aliveBits & contFlagBits;
        oceanCount = countbits(aliveBits & ~contFlagBits);
        return (bothBits & 1u)
             | ((bothBits >> 7u) & 2u)
             | ((bothBits >> 14u) & 4u)
             | ((bothBits >> 21u) & 8u);
    }

    uint blockMask = 0u;
    oceanCount = 0u;
    [unroll]
    for (uint localBit = 0u; localBit < 4u; ++localBit)
    {
        const CrustFlagBits flags = LoadCrustFlagsIn(flatBase + localBit);
        if (flags.IsAlive())
        {
            if (flags.IsContinental())
            {
                blockMask |= (1u << localBit);
            }
            else
            {
                ++oceanCount;
            }
        }
    }

    return blockMask;
}

uint FindRootShared(uint mortonIndex)
{
    uint current = mortonIndex;
    while (SharedBlockParent[current] != current)
    {
        current = SharedBlockParent[current];
    }
    return current;
}

void UnionShared(uint indexA, uint indexB)
{
    uint rootA = FindRootShared(indexA);
    uint rootB = FindRootShared(indexB);

    while (rootA != rootB)
    {
        if (rootA < rootB)
        {
            uint previous;
            InterlockedMin(SharedBlockParent[rootB], rootA, previous);
            if (previous == rootB)
            {
                break;
            }
            rootB = previous;
        }
        else
        {
            uint previous;
            InterlockedMin(SharedBlockParent[rootA], rootB, previous);
            if (previous == rootA)
            {
                break;
            }
            rootA = previous;
        }

        rootA = FindRootShared(rootA);
        rootB = FindRootShared(rootB);
    }
}

uint FindRootGlobal(uint globalBlock)
{
    uint current = globalBlock;
    while (true)
    {
        const uint parent = BkeState.Load(current * BkeSlotStride + BkeSlotParent);
        if (parent == current)
        {
            return current;
        }
        current = parent;
    }
}

void UnionGlobal(uint blockA, uint blockB)
{
    uint rootA = FindRootGlobal(blockA);
    uint rootB = FindRootGlobal(blockB);

    while (rootA != rootB)
    {
        if (rootA < rootB)
        {
            const uint previous = BkeState.Min(rootB * BkeSlotStride + BkeSlotParent, rootA);
            if (previous == rootB)
            {
                break;
            }
            rootB = previous;
        }
        else
        {
            const uint previous = BkeState.Min(rootA * BkeSlotStride + BkeSlotParent, rootB);
            if (previous == rootA)
            {
                break;
            }
            rootA = previous;
        }

        rootA = FindRootGlobal(rootA);
        rootB = FindRootGlobal(rootB);
    }
}


// -----------------------------------------------------------------------------
// Stage 1-3: Allegretti 2x2 BKE Connected-Component Labeling on 12 HEALPix Faces
// -----------------------------------------------------------------------------

[shader("compute")]
[numthreads(8, 8, 1)]
void BkeTileInitAndLocalUnionCS(uint3 groupId : SV_GroupID, uint3 localId : SV_GroupThreadID)
{
    const uint tilesPerPlate = Globals.StepFrame.PointCount >> 8u;
    const uint slot = groupId.x / tilesPerPlate;
    const uint tileIndex = groupId.x % tilesPerPlate;
    const uint plate = CollisionState.Load(slot == 0u ? JobSlotPlateA : JobSlotPlateB);

    const uint localBlockX = localId.x;
    const uint localBlockY = localId.y;
    const uint localMorton = LocalBlockMorton(localBlockX, localBlockY);
    const uint blockInPlate = (tileIndex << 6u) | localMorton;
    const uint firstPixelInBlock = blockInPlate << 2u;

    uint blockOceanCount = 0u;
    const uint blockMask = LoadBlockContinentalMask(plate, firstPixelInBlock, blockOceanCount);
    SharedBlockMask[localMorton] = blockMask;
    SharedBlockParent[localMorton] = (blockMask != 0u) ? localMorton : NoCollisionPair;

    const uint localCont = countbits(blockMask);
    if (SUBGROUP_CAP >= 1u)
    {
        const uint waveCont = WaveActiveSum(localCont);
        const uint waveOcean = WaveActiveSum(blockOceanCount);
        if (WaveIsFirstLane())
        {
            if (waveCont > 0u)
            {
                CollisionState.Add(slot == 0u ? ScratchSlotTotalContA : ScratchSlotTotalContB, waveCont);
            }
            if (waveOcean > 0u)
            {
                CollisionState.Add(slot == 0u ? ScratchSlotTotalOceanA : ScratchSlotTotalOceanB, waveOcean);
            }
        }
    }
    else
    {
        if (localCont > 0u)
        {
            CollisionState.Add(slot == 0u ? ScratchSlotTotalContA : ScratchSlotTotalContB, localCont);
        }
        if (blockOceanCount > 0u)
        {
            CollisionState.Add(slot == 0u ? ScratchSlotTotalOceanA : ScratchSlotTotalOceanB, blockOceanCount);
        }
    }

    GroupMemoryBarrierWithGroupSync();

    if (blockMask != 0u)
    {
        if (localBlockX > 0u)
        {
            const uint westMorton = LocalBlockMorton(localBlockX - 1u, localBlockY);
            const uint westMask = SharedBlockMask[westMorton];
            if (((blockMask & 5u) != 0u) && ((westMask & 10u) != 0u))
            {
                UnionShared(localMorton, westMorton);
            }
        }

        if (localBlockY > 0u)
        {
            const uint southMorton = LocalBlockMorton(localBlockX, localBlockY - 1u);
            const uint southMask = SharedBlockMask[southMorton];
            if (((blockMask & 3u) != 0u) && ((southMask & 12u) != 0u))
            {
                UnionShared(localMorton, southMorton);
            }
        }

        if (localBlockX > 0u && localBlockY > 0u)
        {
            const uint southWestMorton = LocalBlockMorton(localBlockX - 1u, localBlockY - 1u);
            const uint southWestMask = SharedBlockMask[southWestMorton];
            if (((blockMask & 1u) != 0u) && ((southWestMask & 8u) != 0u))
            {
                UnionShared(localMorton, southWestMorton);
            }
        }

        if (localBlockX > 0u && localBlockY < 7u)
        {
            const uint northWestMorton = LocalBlockMorton(localBlockX - 1u, localBlockY + 1u);
            const uint northWestMask = SharedBlockMask[northWestMorton];
            if (((blockMask & 4u) != 0u) && ((northWestMask & 2u) != 0u))
            {
                UnionShared(localMorton, northWestMorton);
            }
        }
    }

    GroupMemoryBarrierWithGroupSync();

    const uint blocksPerPlate = Globals.StepFrame.PointCount >> 2u;
    const uint slotBase = slot * blocksPerPlate;
    const uint globalBlock = slotBase + blockInPlate;
    const uint bkeBase = globalBlock * BkeSlotStride;

    BkeState.Store(bkeBase + BkeSlotMask, blockMask);
    BkeState.Store(bkeBase + BkeSlotSeedFlag, 0u);

    if (blockMask != 0u)
    {
        const uint localRootMorton = FindRootShared(localMorton);
        const uint globalRootBlock = slotBase + ((tileIndex << 6u) | localRootMorton);
        BkeState.Store(bkeBase + BkeSlotParent, globalRootBlock);
    }
    else
    {
        BkeState.Store(bkeBase + BkeSlotParent, NoCollisionPair);
    }
}

[shader("compute")]
[numthreads(8, 8, 1)]
void BkeStitchSeamsCS(uint3 groupId : SV_GroupID, uint3 localId : SV_GroupThreadID)
{
    const uint localBlockX = localId.x;
    const uint localBlockY = localId.y;
    if (localBlockX > 0u && localBlockX < 7u && localBlockY > 0u && localBlockY < 7u)
    {
        return;
    }

    const uint tilesPerPlate = Globals.StepFrame.PointCount >> 8u;
    const uint blocksPerPlate = Globals.StepFrame.PointCount >> 2u;
    const uint slot = groupId.x / tilesPerPlate;
    const uint tileIndex = groupId.x % tilesPerPlate;
    const uint slotBase = slot * blocksPerPlate;

    const uint localMorton = LocalBlockMorton(localBlockX, localBlockY);
    const uint blockInPlate = (tileIndex << 6u) | localMorton;
    const uint globalBlock = slotBase + blockInPlate;
    const uint blockMask = BkeState.Load(globalBlock * BkeSlotStride + BkeSlotMask);
    if (blockMask == 0u)
    {
        return;
    }

    const uint order = Globals.StepFrame.HealpixOrder;
    const uint sideLength = 1u << order;
    const uint blocksPerSide = sideLength >> 1u;
    const uint firstPixelInBlock = blockInPlate << 2u;

    uint baseFace;
    uint pixelBaseX;
    uint pixelBaseY;
    HealpixDecode(firstPixelInBlock, order, baseFace, pixelBaseX, pixelBaseY);

    const uint blockX = pixelBaseX >> 1u;
    const uint blockY = pixelBaseY >> 1u;

    // 1. Interior 16x16 tile borders within the same HEALPix base face.
    if (localBlockX == 0u && blockX > 0u)
    {
        const uint westBlock = HealpixEncode(baseFace, (blockX - 1u) << 1u, blockY << 1u, order) >> 2u;
        const uint westMask = BkeState.Load((slotBase + westBlock) * BkeSlotStride + BkeSlotMask);
        if (((blockMask & 5u) != 0u) && ((westMask & 10u) != 0u))
        {
            UnionGlobal(globalBlock, slotBase + westBlock);
        }
    }

    if (localBlockY == 0u && blockY > 0u)
    {
        const uint southBlock = HealpixEncode(baseFace, blockX << 1u, (blockY - 1u) << 1u, order) >> 2u;
        const uint southMask = BkeState.Load((slotBase + southBlock) * BkeSlotStride + BkeSlotMask);
        if (((blockMask & 3u) != 0u) && ((southMask & 12u) != 0u))
        {
            UnionGlobal(globalBlock, slotBase + southBlock);
        }
    }

    if ((localBlockX == 0u || localBlockY == 0u) && blockX > 0u && blockY > 0u)
    {
        const uint southWestBlock = HealpixEncode(baseFace, (blockX - 1u) << 1u, (blockY - 1u) << 1u, order) >> 2u;
        const uint southWestMask = BkeState.Load((slotBase + southWestBlock) * BkeSlotStride + BkeSlotMask);
        if (((blockMask & 1u) != 0u) && ((southWestMask & 8u) != 0u))
        {
            UnionGlobal(globalBlock, slotBase + southWestBlock);
        }
    }

    if ((localBlockX == 0u || localBlockY == 7u) && blockX > 0u && (blockY + 1u) < blocksPerSide)
    {
        const uint northWestBlock = HealpixEncode(baseFace, (blockX - 1u) << 1u, (blockY + 1u) << 1u, order) >> 2u;
        const uint northWestMask = BkeState.Load((slotBase + northWestBlock) * BkeSlotStride + BkeSlotMask);
        if (((blockMask & 4u) != 0u) && ((northWestMask & 2u) != 0u))
        {
            UnionGlobal(globalBlock, slotBase + northWestBlock);
        }
    }

    // 2. Base-face seam borders: resolve via exact analytic HealpixNeighbor (handles rotations, poles, 24 corners).
    const bool onBaseFacePerimeter =
        (blockX == 0u) || (blockY == 0u) ||
        (blockX + 1u == blocksPerSide) || (blockY + 1u == blocksPerSide);
    if (!onBaseFacePerimeter)
    {
        return;
    }

    const int sideLengthInt = int(sideLength);
    [unroll]
    for (uint localBit = 0u; localBit < 4u; ++localBit)
    {
        if ((blockMask & (1u << localBit)) == 0u)
        {
            continue;
        }

        const int pixelX = int(pixelBaseX + (localBit & 1u));
        const int pixelY = int(pixelBaseY + (localBit >> 1u));
        const bool pixelOnFaceEdge =
            (pixelX == 0) || (pixelY == 0) ||
            (pixelX == sideLengthInt - 1) || (pixelY == sideLengthInt - 1);
        if (!pixelOnFaceEdge)
        {
            continue;
        }

        [unroll]
        for (uint dirIndex = 0u; dirIndex < 8u; ++dirIndex)
        {
            const int deltaX = k_NeighborDeltaX[dirIndex];
            const int deltaY = k_NeighborDeltaY[dirIndex];
            const int steppedX = pixelX + deltaX;
            const int steppedY = pixelY + deltaY;
            const bool crossesFaceSeam =
                (steppedX < 0) || (steppedX >= sideLengthInt) ||
                (steppedY < 0) || (steppedY >= sideLengthInt);
            if (!crossesFaceSeam)
            {
                continue;
            }

            const int neighborPixel = HealpixNeighbor(baseFace, pixelX, pixelY, deltaX, deltaY, order);
            if (neighborPixel < 0)
            {
                continue;
            }

            const uint neighborBlock = uint(neighborPixel) >> 2u;
            const uint neighborBit = uint(neighborPixel) & 3u;
            const uint neighborMask = BkeState.Load((slotBase + neighborBlock) * BkeSlotStride + BkeSlotMask);
            if ((neighborMask & (1u << neighborBit)) != 0u)
            {
                UnionGlobal(globalBlock, slotBase + neighborBlock);
            }
        }
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void BkeFlattenCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint totalBlocks = 2u * (Globals.StepFrame.PointCount >> 2u);
    const uint globalBlock = threadId.x;
    if (globalBlock >= totalBlocks)
    {
        return;
    }

    const uint bkeBase = globalBlock * BkeSlotStride;
    if (BkeState.Load(bkeBase + BkeSlotMask) == 0u)
    {
        return;
    }

    const uint root = FindRootGlobal(globalBlock);
    BkeState.Store(bkeBase + BkeSlotParent, root);
}

// -----------------------------------------------------------------------------
// Stage 4: Terrane Seed Marking, Counting, and Source/Target Selection
// -----------------------------------------------------------------------------

[shader("compute")]
[numthreads(64, 1, 1)]
void MarkTerraneSeedsCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint worldPointIndex = threadId.x;
    if (worldPointIndex >= Globals.StepFrame.PointCount)
    {
        return;
    }

    const uint plateA = CollisionStateIn.Load(JobSlotPlateA);
    const uint plateB = CollisionStateIn.Load(JobSlotPlateB);
    const OwnersData owners = LoadOwnersIn(worldPointIndex);

    uint lowPlate;
    uint highPlate;
    uint continentPlate = NoCollisionPair;
    const bool isCollision = FindContinentalOverlap(owners, lowPlate, highPlate) &&
                             lowPlate == plateA && highPlate == plateB;

    if (!isCollision)
    {
        // a docking point seeds only the terrane on the downgoing plate: the other plate has ocean there
        const bool isDocking = FindDockingOverlap(owners, lowPlate, highPlate, continentPlate) &&
                               lowPlate == plateA && highPlate == plateB;
        if (!isDocking)
        {
            return;
        }

        const bool continentIsBest = uint(owners.GetBestPlate()) == continentPlate;
        const uint continentCell = uint(continentIsBest ? owners.GetBestCell() : owners.GetSecondCell());
        const uint continentSlotBase = (continentPlate == plateA) ? 0u : (Globals.StepFrame.PointCount >> 2u);
        const uint continentRoot = BkeState.Load((continentSlotBase + (continentCell >> 2u)) * BkeSlotStride + BkeSlotParent);

        if (continentRoot != NoCollisionPair)
        {
            BkeState.Store(continentRoot * BkeSlotStride + BkeSlotSeedFlag, 1u);
        }

        return;
    }

    const bool bestIsPlateA = uint(owners.GetBestPlate()) == plateA;
    const uint cellA = uint(bestIsPlateA ? owners.GetBestCell() : owners.GetSecondCell());
    const uint cellB = uint(bestIsPlateA ? owners.GetSecondCell() : owners.GetBestCell());

    const uint blocksPerPlate = Globals.StepFrame.PointCount >> 2u;
    const uint rootA = BkeState.Load((cellA >> 2u) * BkeSlotStride + BkeSlotParent);
    const uint rootB = BkeState.Load((blocksPerPlate + (cellB >> 2u)) * BkeSlotStride + BkeSlotParent);

    if (rootA != NoCollisionPair)
    {
        BkeState.Store(rootA * BkeSlotStride + BkeSlotSeedFlag, 1u);
    }

    if (rootB != NoCollisionPair)
    {
        BkeState.Store(rootB * BkeSlotStride + BkeSlotSeedFlag, 1u);
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void CountTerraneCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint blocksPerPlate = Globals.StepFrame.PointCount >> 2u;
    const uint totalBlocks = 2u * blocksPerPlate;
    const uint globalBlock = threadId.x;

    uint localTerraneCells = 0u;
    if (globalBlock < totalBlocks)
    {
        const uint bkeBase = globalBlock * BkeSlotStride;
        const uint blockMask = BkeStateIn.Load(bkeBase + BkeSlotMask);
        if (blockMask != 0u)
        {
            const uint root = BkeStateIn.Load(bkeBase + BkeSlotParent);
            if (root != NoCollisionPair && BkeStateIn.Load(root * BkeSlotStride + BkeSlotSeedFlag) != 0u)
            {
                localTerraneCells = countbits(blockMask);
            }
        }
    }

    // blocksPerPlate is a multiple of 64 for order >= 4, so every wave belongs to one slot.
    const uint slot = (globalBlock < blocksPerPlate) ? ScratchSlotTerraneCountA : ScratchSlotTerraneCountB;
    if (SUBGROUP_CAP >= 1u)
    {
        const uint waveTotal = WaveActiveSum(localTerraneCells);
        if (WaveIsFirstLane() && waveTotal > 0u)
        {
            CollisionState.Add(slot, waveTotal);
        }
    }
    else if (localTerraneCells > 0u)
    {
        CollisionState.Add(slot, localTerraneCells);
    }
}

[shader("compute")]
[numthreads(32, 1, 1)]
void DecideTransferCS(uint3 laneInGroup : SV_GroupThreadID)
{
    if (laneInGroup.x != 0u)
    {
        return;
    }

    const uint plateA = CollisionState.Load(JobSlotPlateA);
    const uint plateB = CollisionState.Load(JobSlotPlateB);
    const float averageSpeed = asfloat(CollisionState.Load(JobSlotAverageSpeedBits));
    const uint terraneCountA = CollisionState.Load(ScratchSlotTerraneCountA);
    const uint terraneCountB = CollisionState.Load(ScratchSlotTerraneCountB);

    // A docking-only job seeds one plate: that plate is the source. A collision moves the smaller terrane.
    const bool isDockingOnly = (terraneCountA == 0u) != (terraneCountB == 0u);
    const bool transferPlateA = isDockingOnly ? (terraneCountA > 0u) : (terraneCountA <= terraneCountB);
    const uint sourcePlate = transferPlateA ? plateA : plateB;
    const uint targetPlate = transferPlateA ? plateB : plateA;
    const uint sourceSlot = transferPlateA ? 0u : 1u;
    const uint seededSourceCount = transferPlateA ? terraneCountA : terraneCountB;

    // a large docking terrane stays: a source terrane count of 0 makes the transfer and clear passes do nothing
    const bool dockTooLarge = isDockingOnly && (seededSourceCount * Globals.PlanetConfig.DockMaxTerraneDivisor > Globals.StepFrame.PointCount);
    const uint sourceTerraneCount = dockTooLarge ? 0u : seededSourceCount;

    if (dockTooLarge)
    {
        DockCooldown.Store(plateA * Globals.StepFrame.PlateCount + plateB, CurrentStepIndex() + Globals.PlanetConfig.DockCooldownSteps);
    }
    // A collision moves only the continental terrane. The source plate keeps its ocean and goes on subducting: two
    // plates weld only when the ridge between them dies, never because one lost its continent.

    const float planetSurfaceAreaKm2 = 2.0f * HealpixTwoPi * Globals.PlanetConfig.PlanetRadiusKm * Globals.PlanetConfig.PlanetRadiusKm;
    const float terraneAreaKm2 = float(sourceTerraneCount) * planetSurfaceAreaKm2 / float(Globals.StepFrame.PointCount);
    const float areaOverMeanPlate = (float(sourceTerraneCount) * float(Globals.StepFrame.PlateCount)) / float(Globals.StepFrame.PointCount);
    const float rawSurgeRadius = Globals.PlanetConfig.CollisionDistanceKm
                               * sqrt(max(0.0f, (averageSpeed / Globals.PlanetConfig.MaximumPlateSpeed) * areaOverMeanPlate));
    const float surgeRadiusKm = clamp(rawSurgeRadius, 1.0f, Globals.PlanetConfig.SurgeRadiusLimitKm);
    const float surgeAmplitudeKm = min(Globals.PlanetConfig.CollisionCoefficient * terraneAreaKm2, Globals.PlanetConfig.SurgeLimitKm);

    CollisionState.Store(JobSlotSourcePlate, sourcePlate);
    CollisionState.Store(JobSlotTargetPlate, targetPlate);
    CollisionState.Store(JobSlotSourceSlot, sourceSlot);
    CollisionState.Store(JobSlotSurgeRadiusBits, asuint(surgeRadiusKm));
    CollisionState.Store(JobSlotSurgeAmplitudeBits, asuint(surgeAmplitudeKm));
    CollisionState.Store(JobSlotSourceTerraneCount, sourceTerraneCount);
}

