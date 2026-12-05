implementing PlanetLab;
__include Core.Bindings;
__include Core.Types;
__include Core.HEALPix;
__include Rift.PassiveMargins;

[shader("compute")]
[numthreads(64, 1, 1)]
void SplitPlateCS(uint3 threadId : SV_DispatchThreadID, uint3 laneInGroup : SV_GroupThreadID)
{
    const uint cell = threadId.x;
    const uint pointCount = Globals.StepFrame.PointCount;

    if (cell >= pointCount || RiftJobIn.Load(RiftJobActive) == 0u)
    {
        return;
    }

    const uint sourcePlate = RiftJobIn.Load(RiftJobSource);
    const uint sourceFlat = PlateCellReadWriteAddress(sourcePlate, cell, pointCount);
    const CrustFlagBits flags = LoadCrustFlags(sourceFlat);
    bool moves = false;

    if (flags.IsAlive())
    {
        const float3 direction = HealpixPixToVec(cell, Globals.StepFrame.HealpixOrder);

        if (RiftJobIn.Load(RiftJobMode) == RiftModePassiveCollapse)
        {
            if (!flags.IsContinental())
            {
                // Cone + half-space cut: detach only ocean within ~60 deg of the old-ocean centroid on the basin's side
                // so the collapse plate faces the continent from one coherent side instead of wrapping around it.
                const float3 contDir = LoadRiftVector(RiftJobFirst);
                const float3 oceanDir = LoadRiftVector(RiftJobSecond);
                const float3 rawTangent = oceanDir - dot(oceanDir, contDir) * contDir;
                const float tangentLen = length(rawTangent);

                if (tangentLen > 1.0e-5f)
                {
                    const float3 tangent = rawTangent / tangentLen;
                    moves = (dot(direction, tangent) > 0.0f) && (dot(direction, oceanDir) > Globals.PlanetConfig.PassiveCollapseConeCos);
                }
            }
        }
        else
        {
            const uint seed = RiftJobIn.Load(RiftJobSeed);
            const float3 warp = float3(RiftWaveNoise(direction, seed),
                                       RiftWaveNoise(direction, seed ^ 0xa511e9b3u),
                                       RiftWaveNoise(direction, seed ^ 0x63d83595u));
            const float3 warped = normalize(direction + Globals.PlanetConfig.RiftWarp * warp);
            moves = dot(warped, LoadRiftVector(RiftJobFirst)) > 0.0f;
        }
    }

    const uint targetFlat = PlateCellWriteAddressGroup64(
        laneInGroup.x, moves, RiftJobIn.Load(RiftJobTarget), cell, pointCount);

    if (moves)
    {
        StoreCrustFlags(targetFlat, flags.Bits);
        StoreCrustState(targetFlat, LoadCrustState(sourceFlat));
        StoreCrustFlags(sourceFlat, 0u);
    }
}

// one thread for each world point. Both plates have the same rotation, so a moved cell keeps its index
[shader("compute")]
[numthreads(64, 1, 1)]
void RefreshOwnersAfterRiftCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint point = threadId.x;
    const uint pointCount = Globals.StepFrame.PointCount;

    if (point >= pointCount || RiftJobIn.Load(RiftJobActive) == 0u)
    {
        return;
    }

    const int sourcePlate = int(RiftJobIn.Load(RiftJobSource));
    const int targetPlate = int(RiftJobIn.Load(RiftJobTarget));
    const OwnersData owners = LoadOwners(point);
    int bestPlate = owners.GetBestPlate();
    int secondPlate = owners.GetSecondPlate();
    const int bestCell = owners.GetBestCell();
    const int secondCell = owners.GetSecondCell();

    if (bestPlate == sourcePlate && bestCell >= 0 &&
        LoadCrustFlagsIn(PlateCellReadAddress(uint(targetPlate), uint(bestCell), pointCount)).IsAlive())
    {
        bestPlate = targetPlate;
    }

    if (secondPlate == sourcePlate && secondCell >= 0 &&
        LoadCrustFlagsIn(PlateCellReadAddress(uint(targetPlate), uint(secondCell), pointCount)).IsAlive())
    {
        secondPlate = targetPlate;
    }

    if (bestPlate == owners.GetBestPlate() && secondPlate == owners.GetSecondPlate())
    {
        return;
    }

    StoreOwners(point, int2(bestPlate, bestCell), int2(secondPlate, secondCell));

    if (PreviousPlate.Load(point) == sourcePlate)
    {
        PreviousPlate.Store(point, bestPlate);
    }
}
