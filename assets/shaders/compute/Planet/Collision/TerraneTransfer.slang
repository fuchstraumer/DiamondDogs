implementing PlanetLab;
__include Core.Bindings;
__include Core.Types;
__include Core.HEALPix;
__include Collision.Detect;

// -----------------------------------------------------------------------------
// Stage 5-8: Terrane Transfer, Suture Distance, Escape Crust, and Himalayan Surge
// -----------------------------------------------------------------------------

[shader("compute")]
[numthreads(64, 1, 1)]
void TransferTerraneDirectCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint targetCell = threadId.x;
    const bool inRange = targetCell < StepParams.PointCount;

    const uint sourcePlate = CollisionJobIn.Load(JobSlotSourcePlate);
    const uint targetPlate = CollisionJobIn.Load(JobSlotTargetPlate);
    const uint sourceSlot = CollisionJobIn.Load(JobSlotSourceSlot);
    const uint absorbSourceOcean = CollisionJobIn.Load(JobSlotAbsorbSourceOcean);
    const bool hasSourceTerrane = CollisionJobIn.Load(JobSlotSourceTerraneCount) > 0u;
    const uint blocksPerPlate = StepParams.PointCount >> 2u;

    uint didTransfer = 0u;
    int3 anchorPositionFixed = int3(0, 0, 0);

    if (inRange)
    {
        const float3x4 targetRotation = LoadRotation(targetPlate);
        const float3x4 sourceRotation = LoadRotation(sourcePlate);
        const float3 targetLocalPos = HealpixPixToVec(targetCell, StepParams.HealpixOrder);
        const float3 worldPos = PlateToWorld(targetLocalPos, targetRotation);
        const float3 sourceLocalPos = WorldToPlate(worldPos, sourceRotation);
        const uint sourceCell = HealpixVecToPix(sourceLocalPos, StepParams.HealpixOrder);

        const uint sourceBlock = sourceSlot * blocksPerPlate + (sourceCell >> 2u);
        const uint sourceMask = BkeMask.Load(sourceBlock);
        const bool isSourceContinental = (sourceMask & (1u << (sourceCell & 3u))) != 0u;

        bool inSourceTerrane = false;
        if (hasSourceTerrane && isSourceContinental)
        {
            const uint sourceRoot = BkeParent.Load(sourceBlock);
            inSourceTerrane = (sourceRoot != NoCollisionPair) && (BkeSeedFlag.Load(sourceRoot) != 0u);
        }

        if (inSourceTerrane)
        {
            const uint targetRead = PlateCellReadWriteAddress(targetPlate, targetCell, StepParams.PointCount);
            const CrustFlagBits targetFlags = LoadCrustFlags(targetRead);
            if (targetFlags.IsAlive() && targetFlags.IsContinental())
            {
                const uint anchorSlot = CollideScratchCounters.Add(ScratchSlotSutureCount, 1u);
                SuturePoints.Store(anchorSlot, float4(targetLocalPos, 0.0f));
                anchorPositionFixed = int3(round(targetLocalPos * SuturePositionFixedScale));
            }
            else
            {
                const uint sourceFlat = PlateCellReadWriteAddress(sourcePlate, sourceCell, StepParams.PointCount);
                const uint targetWrite = PlateCellWriteAddress(targetPlate, targetCell, StepParams.PointCount);
                StoreCrustFlags(targetWrite, PackCrustFlags(true, true));
                StoreCrustState(targetWrite, LoadCrustState(sourceFlat));
                didTransfer = 1u;
            }
        }
        else if (absorbSourceOcean != 0u)
        {
            const uint sourceFlat = PlateCellReadWriteAddress(sourcePlate, sourceCell, StepParams.PointCount);
            const CrustFlagBits sourceFlags = LoadCrustFlags(sourceFlat);
            if (sourceFlags.IsAlive() && !sourceFlags.IsContinental())
            {
                const uint targetRead = PlateCellReadWriteAddress(targetPlate, targetCell, StepParams.PointCount);
                const CrustFlagBits targetFlags = LoadCrustFlags(targetRead);
                if (!targetFlags.IsAlive())
                {
                    const uint targetWrite = PlateCellWriteAddress(targetPlate, targetCell, StepParams.PointCount);
                    StoreCrustFlags(targetWrite, sourceFlags.Bits);
                    StoreCrustState(targetWrite, LoadCrustState(sourceFlat));
                }
            }
        }
    }

    const uint waveTransferred = WaveActiveSum(didTransfer);
    const int waveSumX = WaveActiveSum(anchorPositionFixed.x);
    const int waveSumY = WaveActiveSum(anchorPositionFixed.y);
    const int waveSumZ = WaveActiveSum(anchorPositionFixed.z);

    if (WaveIsFirstLane())
    {
        if (waveTransferred > 0u)
        {
            CollideScratchCounters.Add(ScratchSlotReceivedCount, waveTransferred);
        }

        if (waveSumX != 0)
        {
            SuturePositionSum.Add(0u, waveSumX);
        }

        if (waveSumY != 0)
        {
            SuturePositionSum.Add(1u, waveSumY);
        }

        if (waveSumZ != 0)
        {
            SuturePositionSum.Add(2u, waveSumZ);
        }
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void ClearSourceTerraneCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint sourceCell = threadId.x;
    if (sourceCell >= StepParams.PointCount)
    {
        return;
    }

    const uint sourcePlate = CollisionJob.Load(JobSlotSourcePlate);
    const uint sourceSlot = CollisionJob.Load(JobSlotSourceSlot);
    const uint absorbSourceOcean = CollisionJob.Load(JobSlotAbsorbSourceOcean);
    const bool hasSourceTerrane = CollisionJob.Load(JobSlotSourceTerraneCount) > 0u;
    const uint blocksPerPlate = StepParams.PointCount >> 2u;

    const uint sourceBlock = sourceSlot * blocksPerPlate + (sourceCell >> 2u);
    const uint sourceMask = BkeMask.Load(sourceBlock);
    if (hasSourceTerrane && (sourceMask & (1u << (sourceCell & 3u))) != 0u)
    {
        const uint sourceRoot = BkeParent.Load(sourceBlock);
        if (sourceRoot != NoCollisionPair && BkeSeedFlag.Load(sourceRoot) != 0u)
        {
            const uint sourceFlat = PlateCellReadAddress(sourcePlate, sourceCell, StepParams.PointCount);
            StoreCrustFlags(sourceFlat, PackCrustFlags(false, false));
            DiagCellLoss.Add(sourcePlate * DiagCellLossWords + DiagLossCollisionTerrane, 1u);
        }
    }
    else if (absorbSourceOcean != 0u)
    {
        const uint sourceFlat = PlateCellReadAddress(sourcePlate, sourceCell, StepParams.PointCount);
        const CrustFlagBits sourceFlags = LoadCrustFlags(sourceFlat);
        if (sourceFlags.IsAlive() && !sourceFlags.IsContinental())
        {
            StoreCrustFlags(sourceFlat, PackCrustFlags(false, false));
            DiagCellLoss.Add(sourcePlate * DiagCellLossWords + DiagLossCollisionOcean, 1u);
        }
    }

    // Thread 0 normalizes the suture anchor centroid for cap-culling NearestSuturePointCS.
    if (sourceCell == 0u)
    {
        const uint sutureCount = CollideScratchCounters.Load(ScratchSlotSutureCount);
        if (sutureCount > 0u)
        {
            const float3 positionSum = float3(
                float(SuturePositionSum.Load(0u)),
                float(SuturePositionSum.Load(1u)),
                float(SuturePositionSum.Load(2u)));
            const float sumLength = length(positionSum);
            if (sumLength >= 1.0e-3f * SuturePositionFixedScale * float(sutureCount))
            {
                const float3 capCenter = positionSum / sumLength;
                CollisionJob.Store(JobSlotSutureCapCenterXBits, asuint(capCenter.x));
                CollisionJob.Store(JobSlotSutureCapCenterYBits, asuint(capCenter.y));
                CollisionJob.Store(JobSlotSutureCapCenterZBits, asuint(capCenter.z));
                CollisionJob.Store(JobSlotSutureCapValid, 1u);
            }
            else
            {
                CollisionJob.Store(JobSlotSutureCapValid, 0u);
            }
        }
        else
        {
            CollisionJob.Store(JobSlotSutureCapValid, 0u);
        }
    }
}


[shader("compute")]
[numthreads(64, 1, 1)]
void RefreshOwnersAfterCollisionCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint worldPointIndex = threadId.x;
    if (worldPointIndex >= StepParams.PointCount)
    {
        return;
    }

    const int sourcePlate = int(CollisionJobIn.Load(JobSlotSourcePlate));
    const int targetPlate = int(CollisionJobIn.Load(JobSlotTargetPlate));

    if (worldPointIndex == 0u)
    {
        // Invalidate both colliding plates' bounding caps so CountLiveCellsCS scans them in full
        // and rebuilds tight caps covering the newly transferred terrane and escape crust.
        PlateCapCenters.Store(uint(sourcePlate), float4(0.0f, 0.0f, 0.0f, PlateCapNone));
        PlateCapCenters.Store(uint(targetPlate), float4(0.0f, 0.0f, 0.0f, PlateCapNone));
    }

    const OwnersData owners = LoadOwners(worldPointIndex);
    int bestPlate = owners.GetBestPlate();
    int bestCell = owners.GetBestCell();
    int secondPlate = owners.GetSecondPlate();
    int secondCell = owners.GetSecondCell();

    bool changed = false;

    const float3 worldPos = HealpixPixToVec(worldPointIndex, StepParams.HealpixOrder);
    const float3x4 targetRotation = LoadRotation(uint(targetPlate));
    const uint targetCell = HealpixVecToPix(WorldToPlate(worldPos, targetRotation), StepParams.HealpixOrder);
    const CrustFlagBits targetFlags = LoadCrustFlagsIn(PlateCellReadAddress(uint(targetPlate), targetCell, StepParams.PointCount));
    const bool targetAlive = targetFlags.IsAlive();
    const bool targetContinental = targetAlive && targetFlags.IsContinental();

    if (secondPlate == sourcePlate && secondCell >= 0)
    {
        const CrustFlagBits secondFlags = LoadCrustFlagsIn(PlateCellReadAddress(uint(sourcePlate), uint(secondCell), StepParams.PointCount));
        if (!secondFlags.IsAlive())
        {
            secondPlate = -1;
            secondCell = -1;
            changed = true;
        }
    }

    if (bestPlate == sourcePlate && bestCell >= 0)
    {
        const CrustFlagBits bestFlags = LoadCrustFlagsIn(PlateCellReadAddress(uint(sourcePlate), uint(bestCell), StepParams.PointCount));
        if (!bestFlags.IsAlive())
        {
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
    }
    else if (bestPlate != targetPlate && targetContinental)
    {
        const bool bestIsContinental = (bestPlate >= 0 && bestCell >= 0)
            ? LoadCrustFlagsIn(PlateCellReadAddress(uint(bestPlate), uint(bestCell), StepParams.PointCount)).IsContinental()
            : false;
        if (!bestIsContinental)
        {
            secondPlate = bestPlate;
            secondCell = bestCell;
            bestPlate = targetPlate;
            bestCell = int(targetCell);
            changed = true;
        }
    }

    if (changed)
    {
        StoreOwners(worldPointIndex, int2(bestPlate, bestCell), int2(secondPlate, secondCell));
        if (bestPlate >= 0)
        {
            PreviousPlate.Store(worldPointIndex, bestPlate);
        }
    }
}
