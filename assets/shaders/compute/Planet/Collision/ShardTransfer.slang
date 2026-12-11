implementing PlanetLab;
__include Core.Bindings;
__include Core.Types;
__include Core.HEALPix;
__include Collision.ShardCcl;

[shader("compute")]
[numthreads(64, 1, 1)]
void TransferAbsorbedShardCS(uint3 threadId : SV_DispatchThreadID, uint3 laneInGroup : SV_GroupThreadID)
{
    const uint targetCell = threadId.x;
    const uint pointCount = Globals.StepFrame.PointCount;

    if (targetCell >= pointCount)
    {
        return;
    }

    const uint acceptedSourceMask = ShardStateIn.Load(ShardJobAcceptedSourceMask);
    const uint acceptedTargetMask = ShardStateIn.Load(ShardJobAcceptedTargetMask);
    const uint order = Globals.StepFrame.HealpixOrder;
    const float3 cellPlatePos = HealpixPixToVec(targetCell, order);
    uint targetMask = acceptedTargetMask;

    while (targetMask != 0u)
    {
        const uint targetPlate = firstbitlow(targetMask);
        targetMask &= (targetMask - 1u);

        bool doTransfer = false;
        uint sourceFlat = NoCell;
        CrustFlagBits sourceFlags;
        sourceFlags.Bits = 0u;

        const uint worldPoint = HealpixVecToPix(PlateToWorld(cellPlatePos, LoadRotation(targetPlate)), order);
        uint sourcePlate = 0u;
        uint hostPlate = 0u;

        if (PixelIsAcceptedTransfer(worldPoint, acceptedSourceMask, acceptedTargetMask, sourcePlate, hostPlate) &&
            hostPlate == targetPlate)
        {
            const uint targetRead = PlateCellReadWriteAddress(targetPlate, targetCell, pointCount);
            const CrustFlagBits targetFlags = LoadCrustFlags(targetRead);

            if (!(targetFlags.IsAlive() && targetFlags.IsContinental()))
            {
                const int sourceCellInt = LoadOwnersIn(worldPoint).GetBestCell();

                if (sourceCellInt >= 0)
                {
                    sourceFlat = PlateCellReadWriteAddress(sourcePlate, uint(sourceCellInt), pointCount);
                    sourceFlags = LoadCrustFlags(sourceFlat);
                    doTransfer = sourceFlags.IsAlive();
                }
            }
        }

        const uint targetWrite = PlateCellWriteAddressGroup64(
            laneInGroup.x, doTransfer, targetPlate, targetCell, pointCount);

        if (doTransfer)
        {
            StoreCrustFlags(targetWrite, PackCrustFlags(true, sourceFlags.IsContinental()));
            StoreCrustState(targetWrite, LoadCrustState(sourceFlat));
        }
    }
}

// Stage 7 (indirect): clear transferred shard cells from their source plates (and all cells on retired whole plates).
[shader("compute")]
[numthreads(64, 1, 1)]
void ClearAbsorbedShardCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint pixel = threadId.x;
    const uint pointCount = Globals.StepFrame.PointCount;

    if (pixel >= pointCount)
    {
        return;
    }

    const uint acceptedSourceMask = ShardStateIn.Load(ShardJobAcceptedSourceMask);
    const uint acceptedTargetMask = ShardStateIn.Load(ShardJobAcceptedTargetMask);
    const uint acceptedRetiredMask = ShardStateIn.Load(ShardJobAcceptedRetiredMask);

    // Whole-plate retirements clear every live cell on each retired plate, including hidden overlapped cells.
    uint retiredMask = acceptedRetiredMask;

    while (retiredMask != 0u)
    {
        const uint retiredPlate = firstbitlow(retiredMask);
        retiredMask &= (retiredMask - 1u);

        const uint retiredFlat = PlateCellReadAddress(retiredPlate, pixel, pointCount);

        if (LoadCrustFlags(retiredFlat).IsAlive())
        {
            StoreCrustFlags(retiredFlat, 0u);
            DiagKillStats.Add(retiredPlate * DiagCellLossWords + DiagLossShardRetired, 1u);
        }
    }

    // Gather over source cells, like the transfer: each thread is one cell index on every accepted source plate.
    // A scatter from world pixels cleared only the cells some pixel showed; the hidden cells stayed alive and came
    // back as dots of the old plate (and then specks) when it moved.
    const uint order = Globals.StepFrame.HealpixOrder;
    const float3 cellPlatePos = HealpixPixToVec(pixel, order);
    uint sourceMask = acceptedSourceMask & ~acceptedRetiredMask;

    while (sourceMask != 0u)
    {
        const uint sourcePlate = firstbitlow(sourceMask);
        sourceMask &= (sourceMask - 1u);

        const uint sourceFlat = PlateCellReadAddress(sourcePlate, pixel, pointCount);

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
        DiagKillStats.Add(sourcePlate * DiagCellLossWords + DiagLossShardAbsorbed, 1u);
    }
}

// Stage 8 (indirect): update world Owners and PreviousPlate so absorbed cells point at their host plates.
[shader("compute")]
[numthreads(64, 1, 1)]
void RefreshOwnersAfterAbsorbCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint worldPoint = threadId.x;
    const uint pointCount = Globals.StepFrame.PointCount;

    if (worldPoint >= pointCount)
    {
        return;
    }

    const uint acceptedSourceMask = ShardStateIn.Load(ShardJobAcceptedSourceMask);
    const uint acceptedTargetMask = ShardStateIn.Load(ShardJobAcceptedTargetMask);

    const OwnersData owners = LoadOwners(worldPoint);
    int bestPlate = owners.GetBestPlate();
    int bestCell = owners.GetBestCell();
    int secondPlate = owners.GetSecondPlate();
    int secondCell = owners.GetSecondCell();

    bool changed = false;

    if (secondPlate >= 0 && secondCell >= 0 && ((acceptedSourceMask & (1u << uint(secondPlate))) != 0u))
    {
        if (!LoadCrustFlagsIn(PlateCellReadAddress(uint(secondPlate), uint(secondCell), pointCount)).IsAlive())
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
         !LoadCrustFlagsIn(PlateCellReadAddress(uint(bestPlate), uint(bestCell), pointCount)).IsAlive());

    if (bestCleared)
    {
        bool assignedHost = false;

        if (acceptedTransfer)
        {
            const float3 worldPos = HealpixPixToVec(worldPoint, Globals.StepFrame.HealpixOrder);
            const float3x4 targetRotation = LoadRotation(targetPlate);
            const uint targetCell = HealpixVecToPix(WorldToPlate(worldPos, targetRotation), Globals.StepFrame.HealpixOrder);
            const bool targetAlive = LoadCrustFlagsIn(PlateCellReadAddress(targetPlate, targetCell, pointCount)).IsAlive();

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
