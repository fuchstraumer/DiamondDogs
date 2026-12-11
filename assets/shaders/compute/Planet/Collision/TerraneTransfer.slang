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
void TransferTerraneDirectCS(uint3 threadId : SV_DispatchThreadID, uint3 laneInGroup : SV_GroupThreadID)
{
    const uint targetCell = threadId.x;
    const bool inRange = targetCell < Globals.StepFrame.PointCount;

    const uint sourcePlate = CollisionState.Load(JobSlotSourcePlate);
    const uint targetPlate = CollisionState.Load(JobSlotTargetPlate);
    const uint sourceSlot = CollisionState.Load(JobSlotSourceSlot);
    const bool hasSourceTerrane = CollisionState.Load(JobSlotSourceTerraneCount) > 0u;
    const uint blocksPerPlate = Globals.StepFrame.PointCount >> 2u;

    uint didTransfer = 0u;
    int3 anchorPositionFixed = int3(0, 0, 0);
    bool wantWrite = false;
    uint sourceFlat = NoCell;

    if (inRange)
    {
        const float3x4 targetRotation = LoadRotation(targetPlate);
        const float3x4 sourceRotation = LoadRotation(sourcePlate);
        const float3 targetLocalPos = HealpixPixToVec(targetCell, Globals.StepFrame.HealpixOrder);
        const float3 worldPos = PlateToWorld(targetLocalPos, targetRotation);
        const float3 sourceLocalPos = WorldToPlate(worldPos, sourceRotation);
        const uint sourceCell = HealpixVecToPix(sourceLocalPos, Globals.StepFrame.HealpixOrder);

        const uint sourceBlock = sourceSlot * blocksPerPlate + (sourceCell >> 2u);
        const uint sourceBkeBase = sourceBlock * BkeSlotStride;
        const uint sourceMask = BkeStateIn.Load(sourceBkeBase + BkeSlotMask);
        const bool isSourceContinental = (sourceMask & (1u << (sourceCell & 3u))) != 0u;

        bool inSourceTerrane = false;
        if (hasSourceTerrane && isSourceContinental)
        {
            const uint sourceRoot = BkeStateIn.Load(sourceBkeBase + BkeSlotParent);
            inSourceTerrane = (sourceRoot != NoCollisionPair) &&
                              (BkeStateIn.Load(sourceRoot * BkeSlotStride + BkeSlotSeedFlag) != 0u);
        }

        if (inSourceTerrane)
        {
            const uint targetRead = PlateCellReadWriteAddress(targetPlate, targetCell, Globals.StepFrame.PointCount);
            const CrustFlagBits targetFlags = LoadCrustFlags(targetRead);
            if (targetFlags.IsAlive() && targetFlags.IsContinental())
            {
                const uint anchorSlot = CollisionState.Add(ScratchSlotSutureCount, 1u);
                SuturePoints.Store(anchorSlot, float4(targetLocalPos, 0.0f));
                anchorPositionFixed = int3(round(targetLocalPos * SuturePositionFixedScale));
            }
            else
            {
                sourceFlat = PlateCellReadWriteAddress(sourcePlate, sourceCell, Globals.StepFrame.PointCount);
                wantWrite = true;
            }
        }
    }

    const uint targetWrite = PlateCellWriteAddressGroup64(
        laneInGroup.x, wantWrite, targetPlate, targetCell, Globals.StepFrame.PointCount);

    if (wantWrite)
    {
        StoreCrustFlags(targetWrite, PackCrustFlags(true, true));
        StoreCrustState(targetWrite, LoadCrustState(sourceFlat));
        didTransfer = 1u;
    }

    if (SUBGROUP_CAP >= 1u)
    {
        const uint waveTransferred = WaveActiveSum(didTransfer);
        const int waveSumX = WaveActiveSum(anchorPositionFixed.x);
        const int waveSumY = WaveActiveSum(anchorPositionFixed.y);
        const int waveSumZ = WaveActiveSum(anchorPositionFixed.z);

        if (WaveIsFirstLane())
        {
            if (waveTransferred > 0u)
            {
                CollisionState.Add(ScratchSlotReceivedCount, waveTransferred);
            }

            if (waveSumX != 0)
            {
                CollisionState.Add(CollisionSuturePosSumBase + 0u, uint(waveSumX));
            }

            if (waveSumY != 0)
            {
                CollisionState.Add(CollisionSuturePosSumBase + 1u, uint(waveSumY));
            }

            if (waveSumZ != 0)
            {
                CollisionState.Add(CollisionSuturePosSumBase + 2u, uint(waveSumZ));
            }
        }
    }
    else
    {
        if (didTransfer > 0u)
        {
            CollisionState.Add(ScratchSlotReceivedCount, didTransfer);
        }

        if (anchorPositionFixed.x != 0)
        {
            CollisionState.Add(CollisionSuturePosSumBase + 0u, uint(anchorPositionFixed.x));
        }

        if (anchorPositionFixed.y != 0)
        {
            CollisionState.Add(CollisionSuturePosSumBase + 1u, uint(anchorPositionFixed.y));
        }

        if (anchorPositionFixed.z != 0)
        {
            CollisionState.Add(CollisionSuturePosSumBase + 2u, uint(anchorPositionFixed.z));
        }
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void ClearSourceTerraneCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint sourceCell = threadId.x;
    if (sourceCell >= Globals.StepFrame.PointCount)
    {
        return;
    }

    const uint sourcePlate = CollisionState.Load(JobSlotSourcePlate);
    const uint sourceSlot = CollisionState.Load(JobSlotSourceSlot);
    const bool hasSourceTerrane = CollisionState.Load(JobSlotSourceTerraneCount) > 0u;
    const uint blocksPerPlate = Globals.StepFrame.PointCount >> 2u;

    const uint sourceBlock = sourceSlot * blocksPerPlate + (sourceCell >> 2u);
    const uint sourceBkeBase = sourceBlock * BkeSlotStride;
    const uint sourceMask = BkeStateIn.Load(sourceBkeBase + BkeSlotMask);
    if (hasSourceTerrane && (sourceMask & (1u << (sourceCell & 3u))) != 0u)
    {
        const uint sourceRoot = BkeStateIn.Load(sourceBkeBase + BkeSlotParent);
        if (sourceRoot != NoCollisionPair && BkeStateIn.Load(sourceRoot * BkeSlotStride + BkeSlotSeedFlag) != 0u)
        {
            const uint sourceFlat = PlateCellReadAddress(sourcePlate, sourceCell, Globals.StepFrame.PointCount);
            StoreCrustFlags(sourceFlat, PackCrustFlags(false, false));
            DiagKillStats.Add(sourcePlate * DiagCellLossWords + DiagLossCollisionTerrane, 1u);
        }
    }

    // Thread 0 normalizes the suture anchor centroid for cap-culling NearestSuturePointCS.
    if (sourceCell == 0u)
    {
        const uint sutureCount = CollisionState.Load(ScratchSlotSutureCount);
        if (sutureCount > 0u)
        {
            const float3 positionSum = float3(
                float(int(CollisionState.Load(CollisionSuturePosSumBase + 0u))),
                float(int(CollisionState.Load(CollisionSuturePosSumBase + 1u))),
                float(int(CollisionState.Load(CollisionSuturePosSumBase + 2u))));
            const float sumLength = length(positionSum);
            if (sumLength >= 1.0e-3f * SuturePositionFixedScale * float(sutureCount))
            {
                const float3 capCenter = positionSum / sumLength;
                CollisionState.Store(JobSlotSutureCapCenterXBits, asuint(capCenter.x));
                CollisionState.Store(JobSlotSutureCapCenterYBits, asuint(capCenter.y));
                CollisionState.Store(JobSlotSutureCapCenterZBits, asuint(capCenter.z));
                CollisionState.Store(JobSlotSutureCapValid, 1u);
            }
            else
            {
                CollisionState.Store(JobSlotSutureCapValid, 0u);
            }
        }
        else
        {
            CollisionState.Store(JobSlotSutureCapValid, 0u);
        }
    }
}


[shader("compute")]
[numthreads(64, 1, 1)]
void RefreshOwnersAfterCollisionCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint worldPointIndex = threadId.x;
    if (worldPointIndex >= Globals.StepFrame.PointCount)
    {
        return;
    }

    const int sourcePlate = int(CollisionStateIn.Load(JobSlotSourcePlate));
    const int targetPlate = int(CollisionStateIn.Load(JobSlotTargetPlate));

    if (worldPointIndex == 0u)
    {
        // Invalidate both colliding plates' bounding caps so CountLiveCellsCS scans them in full
        // and rebuilds tight caps covering the newly transferred terrane and escape crust.
        StorePlateCapCenter(uint(sourcePlate), float4(0.0f, 0.0f, 0.0f, PlateCapNone));
        StorePlateCapCenter(uint(targetPlate), float4(0.0f, 0.0f, 0.0f, PlateCapNone));
    }

    const OwnersData owners = LoadOwners(worldPointIndex);
    int bestPlate = owners.GetBestPlate();
    int bestCell = owners.GetBestCell();
    int secondPlate = owners.GetSecondPlate();
    int secondCell = owners.GetSecondCell();

    bool changed = false;

    const float3 worldPos = HealpixPixToVec(worldPointIndex, Globals.StepFrame.HealpixOrder);
    const float3x4 targetRotation = LoadRotationRW(uint(targetPlate));
    const uint targetCell = HealpixVecToPix(WorldToPlate(worldPos, targetRotation), Globals.StepFrame.HealpixOrder);
    const CrustFlagBits targetFlags = LoadCrustFlagsIn(PlateCellReadAddress(uint(targetPlate), targetCell, Globals.StepFrame.PointCount));
    const bool targetAlive = targetFlags.IsAlive();
    const bool targetContinental = targetAlive && targetFlags.IsContinental();

    if (secondPlate == sourcePlate && secondCell >= 0)
    {
        const CrustFlagBits secondFlags = LoadCrustFlagsIn(PlateCellReadAddress(uint(sourcePlate), uint(secondCell), Globals.StepFrame.PointCount));
        if (!secondFlags.IsAlive())
        {
            secondPlate = -1;
            secondCell = -1;
            changed = true;
        }
    }

    if (bestPlate == sourcePlate && bestCell >= 0)
    {
        const CrustFlagBits bestFlags = LoadCrustFlagsIn(PlateCellReadAddress(uint(sourcePlate), uint(bestCell), Globals.StepFrame.PointCount));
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
            ? LoadCrustFlagsIn(PlateCellReadAddress(uint(bestPlate), uint(bestCell), Globals.StepFrame.PointCount)).IsContinental()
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
