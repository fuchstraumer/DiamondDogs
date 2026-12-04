implementing PlanetLab;
__include Core.Bindings;
__include Core.Types;
__include Core.HEALPix;
__include Surface.FrontJfa;

internal static const uint ShapingFlagSlabDipEnabled      = 1u << 0u;
internal static const uint ShapingFlagCoastalNoiseEnabled = 1u << 1u;
internal static const uint ShapingFlagAtollShapingEnabled = 1u << 2u;
internal static const uint ShapingFlagCustomProfileLut    = 1u << 3u;

struct NearestCandidate
{
    float Cosine;
    int Index;
};

NearestCandidate NoCandidate()
{
    return { -2.0f, 0x7FFFFFFF };
}

NearestCandidate MakeCandidate(float3 worldPoint, float4 frontPoint)
{
    return { dot(worldPoint, frontPoint.xyz), int(asuint(frontPoint.w)) };
}

NearestCandidate Nearest(NearestCandidate lhs, NearestCandidate rhs)
{
    const bool cosineBetter = rhs.Cosine > lhs.Cosine;
    const bool cosineEqual = rhs.Cosine == lhs.Cosine;
    const bool indexBetter = rhs.Index < lhs.Index;
    const bool shouldTakeRhs = cosineBetter || (cosineEqual && indexBetter);
    return shouldTakeRhs ? rhs : lhs;
}

void StoreFrontPointData(uint where, float3 position, uint point)
{
    FrontPoints.Store(where, float4(position, asfloat(point)));
}


internal static const int OrogenyAndean = 1;
internal static const int OrogenyIslandArc = 3;

internal float EvaluateShapingProfileLut(in float u)
{
    const float clamped = saturate(u) * 15.0f;
    const uint idx0 = min(uint(floor(clamped)), 15u);
    const uint idx1 = min(idx0 + 1u, 15u);
    const float fracT = clamped - float(idx0);
    const float v0 = Globals.PlanetConfig.ProfileLut[idx0 >> 2u][idx0 & 3u];
    const float v1 = Globals.PlanetConfig.ProfileLut[idx1 >> 2u][idx1 & 3u];
    return saturate(lerp(v0, v1, fracT));
}

internal void ComputeEffectiveSubductionReach(in float baseReach,
                                              in float slabAge,
                                              in float speed,
                                              out float effectiveReach,
                                              out float effectivePeakKm)
{
    if ((Globals.PlanetConfig.Flags & ShapingFlagSlabDipEnabled) == 0u)
    {
        effectiveReach = baseReach;
        effectivePeakKm = min(Globals.PlanetConfig.ArcDistanceKm, 0.4f * baseReach);
        return;
    }

    // Cortial et al. (2019) + Benioff slab dip approximation: volcanic arc forms near ~100 km slab depth,
    // so trench-to-arc distance ~ 100 km / tan(dip). Older slabs sink steeper; faster convergence flattens dip.
    const float ageNorm = clamp((slabAge - 60.0f) / 60.0f, -1.0f, 1.5f);
    const float speedNorm = clamp((speed - 50.0f) / 50.0f, -1.0f, 1.5f);
    const float dipDeg = clamp(
        30.0f + 18.0f * Globals.PlanetConfig.SlabDipAgeWeight * ageNorm - 14.0f * Globals.PlanetConfig.SlabDipSpeedWeight * speedNorm,
        8.0f, 65.0f);
    const float dipRad = dipDeg * (3.14159265f / 180.0f);
    const float dipArcKm = 100.0f / max(tan(dipRad), 0.12f);
    const float reachScale = clamp(dipArcKm / 173.205f, 0.55f, 1.45f);

    effectiveReach = clamp(baseReach * reachScale, 180.0f, 2200.0f);
    effectivePeakKm = clamp(dipArcKm, 75.0f, 0.45f * effectiveReach);
}

internal float SubductionProfile(float distance, float reach, float peak)
{
    if (distance >= reach || reach <= 1.0e-3f)
    {
        return 0.0f;
    }

    if ((Globals.PlanetConfig.Flags & ShapingFlagCustomProfileLut) != 0u)
    {
        return EvaluateShapingProfileLut(distance / reach);
    }

    if (distance < peak)
    {
        return smoothstep(0.0f, 1.0f, distance / max(peak, 1.0f));
    }

    const float scalar = (distance - peak) / max(reach - peak, 1.0f);
    return 1.0f - smoothstep(0.0f, 1.0f, scalar);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void UpliftCS(uint3 threadID : SV_DispatchThreadID)
{
    const uint pointLimit = LoadPlateLiveOffset(Globals.StepFrame.PlateCount);
    if (threadID.x >= pointLimit)
    {
        return;
    }

    const uint flattenedPt = LoadLiveCell(threadID.x);
    const uint crustAddress = PlateCellReadAddressFromFlat(flattenedPt, Globals.StepFrame.PointCount);
    const CrustFlagBits crustFlags = LoadCrustFlags(crustAddress);
    const bool isContinental = crustFlags.IsContinental();
    const CellState cellState = LoadCellState(crustAddress);
    const int frontPoint = cellState.GetFrontPoint();

    if (frontPoint < 0 && !isContinental)
    {
        return;
    }

    CrustStateData crustState = LoadCrustState(crustAddress);
    const bool wasVolcanic = (crustState.GetOrogenyType() == OrogenyVolcanic);
    float thicknessKm = crustState.GetThickness();
    const float oceanAgeMy = max(Globals.StepFrame.Time - crustState.GetBirth(), 0.0f);
    const float contLandFactor = AiryLandFactor(Globals.PlanetConfig.ContinentalDensity);
    const float oceanSubFactor = AirySubmergedFactor(Globals.PlanetConfig.OceanicDensity);

    if (frontPoint >= 0)
    {
        const FrontState frontState = LoadFrontStateIn(frontPoint);
        const float baseReach = isContinental ? Globals.PlanetConfig.ContinentalReachKm : Globals.PlanetConfig.IslandArcReachKm;
        float reach = baseReach;
        float peakKm = min(Globals.PlanetConfig.ArcDistanceKm, 0.4f * baseReach);
        ComputeEffectiveSubductionReach(baseReach, frontState.GetSlabAge(), frontState.GetSpeed(), reach, peakKm);

        const float shape = SubductionProfile(cellState.GetDistance(), reach, peakKm);
        const float rate = Globals.PlanetConfig.BaseUplift * shape * frontState.GetStrength();
        const float dt = Globals.StepFrame.TimeStepMy;
        thicknessKm = ThicknessAfterElevationChangeKm(isContinental, thicknessKm, oceanAgeMy, rate * dt);

        if (rate > Globals.PlanetConfig.ActiveUplift && (isContinental || !wasVolcanic))
        {
            const int updatedOrogeny = isContinental ? OrogenyAndean : OrogenyIslandArc;
            crustState.SetOrogenyType(updatedOrogeny);
            crustState.SetOrogenyTime(Globals.StepFrame.Time);
        }
    }

    if (isContinental)
    {
        const float cratonThickness = Globals.PlanetConfig.CratonThicknessKm;
        const float excessKm = max(thicknessKm - cratonThickness, 0.0f);
        if (excessKm > 0.0f)
        {
            const float decay = saturate(1.0f - Globals.PlanetConfig.ContinentErosion * Globals.StepFrame.TimeStepMy / Globals.PlanetConfig.PeakElevation);
            thicknessKm = cratonThickness + excessKm * decay;
        }
    }

    const float maxThickness = isContinental ? Globals.PlanetConfig.MaxCrustThicknessKm : Globals.PlanetConfig.MaxOceanicCrustThicknessKm;
    thicknessKm = clamp(thicknessKm, Globals.PlanetConfig.MinCrustThicknessKm, maxThickness);

    // a tall ocean island arc is upgraded to a continent at this point (volcanic hotspot chains stay oceanic)
    const float oceanExcessElevationKm = max(thicknessKm - Globals.PlanetConfig.OceanicRefThicknessKm, 0.0f) * oceanSubFactor;
    if (!isContinental && !wasVolcanic && (oceanExcessElevationKm > Globals.PlanetConfig.AccretionRelief))
    {
        const uint flagBits = PackCrustFlags(crustFlags.IsAlive(), true);
        StoreCrustFlags(crustAddress, flagBits);
        const float accretedMinThicknessKm = Globals.PlanetConfig.ContinentalSeaLevelThicknessKm +
                                             (Globals.PlanetConfig.AccretionStartRelief / contLandFactor);
        thicknessKm = max(thicknessKm, accretedMinThicknessKm);
    }

    crustState.SetThickness(thicknessKm);
    StoreCrustState(crustAddress, crustState);
}

float OceanReliefDecayFactor()
{
    return saturate(1.0f - max(Globals.PlanetConfig.OceanErosion, 0.0f) * Globals.StepFrame.TimeStepMy / Globals.PlanetConfig.PeakElevation);
}

void DecayOceanThickness(uint cellAddress)
{
    if (Globals.PlanetConfig.OceanErosion <= 0.0f)
    {
        return;
    }

    CrustStateData crustState = LoadCrustState(cellAddress);
    const float thicknessKm = crustState.GetThickness();
    const float referenceThicknessKm = Globals.PlanetConfig.OceanicRefThicknessKm;
    const float excessKm = thicknessKm - referenceThicknessKm;

    if (excessKm <= 0.0f)
    {
        return;
    }

    crustState.SetThickness(referenceThicknessKm + excessKm * OceanReliefDecayFactor());
    StoreCrustState(cellAddress, crustState);
}

internal float MaxReachKmForCell(bool isContinental)
{
    const bool slabDip = (Globals.PlanetConfig.Flags & ShapingFlagSlabDipEnabled) != 0u;
    if (isContinental)
    {
        const float contReachKm = slabDip ? clamp(Globals.PlanetConfig.ContinentalReachKm * 1.45f, 180.0f, 2200.0f)
                                          : Globals.PlanetConfig.ContinentalReachKm;
        return max(contReachKm, Globals.PlanetConfig.CollisionReachKm) + 50.0f;
    }

    const float arcReachKm = slabDip ? clamp(Globals.PlanetConfig.IslandArcReachKm * 1.45f, 180.0f, 2200.0f)
                                     : Globals.PlanetConfig.IslandArcReachKm;
    return arcReachKm + 50.0f;
}

internal void ApplyUpliftForCell(uint flattenedPoint, uint crustAddress, CrustFlagBits crustFlags, int bestFrontIndex, float distanceKm)
{
    StoreCellState(crustAddress, bestFrontIndex, distanceKm);

    if (!crustFlags.IsAlive())
    {
        return;
    }

    const bool isContinental = crustFlags.IsContinental();

    if (bestFrontIndex < 0 && !isContinental)
    {
        DecayOceanThickness(crustAddress);
        return;
    }

    CrustStateData crustState = LoadCrustState(crustAddress);
    const bool wasVolcanic = (crustState.GetOrogenyType() == OrogenyVolcanic);

    float thicknessKm = crustState.GetThickness();
    const float oceanAgeMy = max(Globals.StepFrame.Time - crustState.GetBirth(), 0.0f);
    const float contLandFactor = AiryLandFactor(Globals.PlanetConfig.ContinentalDensity);
    const float oceanSubFactor = AirySubmergedFactor(Globals.PlanetConfig.OceanicDensity);

    if (bestFrontIndex >= 0)
    {
        const FrontState frontState = LoadFrontStateIn(uint(bestFrontIndex));
        const uint frontType = frontState.GetSubduction();
        const float dt = Globals.StepFrame.TimeStepMy;

        if (frontType == FrontTypeCollision)
        {
            if (isContinental)
            {
                const float collisionReachKm = Globals.PlanetConfig.CollisionReachKm;
                const float u = clamp(distanceKm / max(collisionReachKm, 1.0f), 0.0f, 1.0f);
                const float foldProfile = (1.0f - u * u) * (1.0f - u * u);
                const float rate = Globals.PlanetConfig.CollisionUpliftScale * Globals.PlanetConfig.BaseUplift * foldProfile * frontState.GetStrength();
                thicknessKm = ThicknessAfterElevationChangeKm(true, thicknessKm, oceanAgeMy, rate * dt);

                if (rate > Globals.PlanetConfig.ActiveUplift)
                {
                    crustState.SetOrogenyType(OrogenyHimalayan);
                    crustState.SetOrogenyTime(Globals.StepFrame.Time);
                }
            }
        }
        else
        {
            const float baseReach = isContinental ? Globals.PlanetConfig.ContinentalReachKm : Globals.PlanetConfig.IslandArcReachKm;
            float reach = baseReach;
            float peakKm = min(Globals.PlanetConfig.ArcDistanceKm, 0.4f * baseReach);
            ComputeEffectiveSubductionReach(baseReach, frontState.GetSlabAge(), frontState.GetSpeed(), reach, peakKm);

            const float shape = SubductionProfile(distanceKm, reach, peakKm);
            const float rate = Globals.PlanetConfig.BaseUplift * shape * frontState.GetStrength();
            thicknessKm = ThicknessAfterElevationChangeKm(isContinental, thicknessKm, oceanAgeMy, rate * dt);

            if (rate > Globals.PlanetConfig.ActiveUplift)
            {
                const int updatedOrogeny = isContinental ? OrogenyAndean : OrogenyIslandArc;
                if (isContinental || !wasVolcanic)
                {
                    crustState.SetOrogenyType(updatedOrogeny);
                    crustState.SetOrogenyTime(Globals.StepFrame.Time);
                }
            }
        }
    }
    
    if (isContinental)
    {
        const float cratonThickness = Globals.PlanetConfig.CratonThicknessKm;
        const float excessKm = max(thicknessKm - cratonThickness, 0.0f);
        if (excessKm > 0.0f)
        {
            const float decay = saturate(1.0f - Globals.PlanetConfig.ContinentErosion * Globals.StepFrame.TimeStepMy / Globals.PlanetConfig.PeakElevation);
            thicknessKm = cratonThickness + excessKm * decay;
        }
    }
    else
    {
        const float oceanicRef = Globals.PlanetConfig.OceanicRefThicknessKm;
        const float excessKm = max(thicknessKm - oceanicRef, 0.0f);
        if (excessKm > 0.0f)
        {
            thicknessKm = oceanicRef + excessKm * OceanReliefDecayFactor();
        }
    }

    const float maxThickness = isContinental ? Globals.PlanetConfig.MaxCrustThicknessKm : Globals.PlanetConfig.MaxOceanicCrustThicknessKm;
    thicknessKm = clamp(thicknessKm, Globals.PlanetConfig.MinCrustThicknessKm, maxThickness);

    // volcanic hotspot chains stay oceanic and do not accrete into continents at trenches
    const float oceanExcessElevationKm = max(thicknessKm - Globals.PlanetConfig.OceanicRefThicknessKm, 0.0f) * oceanSubFactor;
    if (!isContinental && !wasVolcanic && (oceanExcessElevationKm > Globals.PlanetConfig.AccretionRelief))
    {
        const uint flagBits = PackCrustFlags(crustFlags.IsAlive(), true);
        StoreCrustFlags(crustAddress, flagBits);
        const float accretedMinThicknessKm = Globals.PlanetConfig.ContinentalSeaLevelThicknessKm +
                                             (Globals.PlanetConfig.AccretionStartRelief / contLandFactor);
        thicknessKm = max(thicknessKm, accretedMinThicknessKm);
    }

    crustState.SetThickness(thicknessKm);
    StoreCrustState(crustAddress, crustState);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void FrontDistanceAndUpliftCS(uint3 threadId : SV_DispatchThreadID,
                              uint3 groupID : SV_GroupID,
                              uint3 laneInGroup : SV_GroupThreadID)
{
    const uint idxLimit = LoadPlateLiveOffset(Globals.StepFrame.PlateCount);
    const bool isLive = threadId.x < idxLimit;

    const uint groupFirstCell = groupID.x * SearchBlockSize;
    const uint groupLastCell = min(groupFirstCell + SearchBlockSize, idxLimit) - 1u;
    const uint firstPlate = PlateOfFlatCell(LoadLiveCell(groupFirstCell), Globals.StepFrame.PointCount);
    const uint sharedBegin = PlateFrontPointOffset.Load(firstPlate);
    const uint lastPlate = PlateOfFlatCell(LoadLiveCell(groupLastCell), Globals.StepFrame.PointCount) + 1u;
    const uint sharedEnd = PlateFrontPointOffset.Load(lastPlate);

    uint flattenedPoint = 0u;
    uint crustAddress = NoCell;
    float3 worldPoint = float3(0.0f, 0.0f, 0.0f);
    uint begin = 0u;
    uint end = 0u;
    CrustFlagBits crustFlags = { 0u };
    bool isContinental = false;

    if (isLive)
    {
        flattenedPoint = LoadLiveCell(threadId.x);
        const uint plateIdx = PlateOfFlatCell(flattenedPoint, Globals.StepFrame.PointCount);
        const uint plateCell = flattenedPoint - plateIdx * Globals.StepFrame.PointCount;
        crustAddress = PlateCellReadAddress(plateIdx, plateCell, Globals.StepFrame.PointCount);
        crustFlags = LoadCrustFlags(crustAddress);
        isContinental = crustFlags.IsContinental();
        const float3x4 plateTransform = LoadRotation(plateIdx);
        const float3 latticePoint = HealpixPixToVec(uint(plateCell), Globals.StepFrame.HealpixOrder);
        worldPoint = PlateToWorld(latticePoint, plateTransform);
        begin = PlateFrontPointOffset.Load(plateIdx);
        end = PlateFrontPointOffset.Load(plateIdx + 1u);
    }

    const uint waveSize = WaveGetLaneCount();
    const uint waveCount = (SearchBlockSize + waveSize - 1u) / waveSize;
    const uint waveIndex = laneInGroup.x / waveSize;

    const float3 waveGroupSum = WaveActiveSum(worldPoint);
    const bool waveAnyContinent = WaveActiveAnyTrue(isContinental);
    if (WaveIsFirstLane())
    {
        SharedGroupCenterSum[waveIndex] = waveGroupSum;
        SharedGroupHasContinentWaves[waveIndex] = waveAnyContinent ? 1u : 0u;
    }

    GroupMemoryBarrierWithGroupSync();

    if (laneInGroup.x == 0u)
    {
        float3 sum = float3(0.0f, 0.0f, 0.0f);
        uint anyCont = 0u;
        for (uint w = 0u; w < waveCount; ++w)
        {
            sum += SharedGroupCenterSum[w];
            anyCont |= SharedGroupHasContinentWaves[w];
        }
        SharedGroupHasContinent = anyCont;
        const float len = length(sum);
        if (len < 1e-5f)
        {
            SharedGroupCenter = float3(0.0f, 0.0f, 1.0f);
            SharedGroupAngle = 3.14159265f;
        }
        else
        {
            SharedGroupCenter = sum / len;
            SharedGroupAngle = 0.0f;
        }
    }

    GroupMemoryBarrierWithGroupSync();

    const float3 groupCenter = SharedGroupCenter;
    const bool groupHasContinent = SharedGroupHasContinent != 0u;
    const float groupCos = isLive ? dot(worldPoint, groupCenter) : 1.0f;
    const float waveGroupMinCos = WaveActiveMin(groupCos);
    if (WaveIsFirstLane())
    {
        SharedGroupMinCos[waveIndex] = waveGroupMinCos;
    }

    GroupMemoryBarrierWithGroupSync();

    if (laneInGroup.x == 0u && SharedGroupAngle == 0.0f)
    {
        float minCos = 1.0f;
        for (uint w = 0u; w < waveCount; ++w)
        {
            minCos = min(minCos, SharedGroupMinCos[w]);
        }
        SharedGroupAngle = acos(clamp(minCos, -1.0f, 1.0f));
    }

    GroupMemoryBarrierWithGroupSync();

    const float groupAngle = SharedGroupAngle;
    const float groupReachRad = MaxReachKmForCell(groupHasContinent) / 6370.0f;

    NearestCandidate nearest0 = NoCandidate();
    NearestCandidate nearest1 = NoCandidate();
    NearestCandidate nearest2 = NoCandidate();
    NearestCandidate nearest3 = NoCandidate();

    if (sharedBegin < sharedEnd)
    {
        const uint alignedSharedBegin = sharedBegin & ~63u;
        for (uint sharedStart = alignedSharedBegin; sharedStart < sharedEnd; sharedStart += SearchBlockSize)
        {
            const float4 tileCap = FrontTileCaps.Load(sharedStart >> 6u);
            const float maxAllowed = min(3.14159265f, groupReachRad + groupAngle + tileCap.w + 1.0e-3f);
            if (clamp(dot(groupCenter, tileCap.xyz), -1.0f, 1.0f) < cos(maxAllowed))
            {
                continue;
            }

            const uint loadSlot = sharedStart + laneInGroup.x;
            if (loadSlot < sharedEnd)
            {
                SharedFrontPoints[laneInGroup.x] = FrontPoints.Load(loadSlot);
            }

            GroupMemoryBarrierWithGroupSync();

            const uint first = max(begin, sharedStart);
            const uint last = min(end, min(sharedStart + SearchBlockSize, sharedEnd));

            uint slot = first;
            for (; slot + SearchUnrollDepth <= last; slot += SearchUnrollDepth)
            {
                const uint sharedSlot = slot - sharedStart;
                nearest0 = Nearest(nearest0, MakeCandidate(worldPoint, SharedFrontPoints[sharedSlot]));
                nearest1 = Nearest(nearest1, MakeCandidate(worldPoint, SharedFrontPoints[sharedSlot + 1u]));
                nearest2 = Nearest(nearest2, MakeCandidate(worldPoint, SharedFrontPoints[sharedSlot + 2u]));
                nearest3 = Nearest(nearest3, MakeCandidate(worldPoint, SharedFrontPoints[sharedSlot + 3u]));
            }

            for (; slot < last; ++slot)
            {
                nearest0 = Nearest(nearest0, MakeCandidate(worldPoint, SharedFrontPoints[slot - sharedStart]));
            }

            GroupMemoryBarrierWithGroupSync();
        }
    }

    if (!isLive)
    {
        return;
    }

    const NearestCandidate best = Nearest(Nearest(nearest0, nearest1), Nearest(nearest2, nearest3));
    float distance = asfloat(0x7f800000);
    const int bestIndex = (best.Index == 0x7FFFFFFF) ? -1 : best.Index;
    if (bestIndex >= 0)
    {
        const float3 delta = worldPoint - HealpixPixToVec(uint(bestIndex), Globals.StepFrame.HealpixOrder);
        distance = 6370.0f * 2.0f * asin(clamp(0.5f * length(delta), 0.0f, 1.0f));
    }

    ApplyUpliftForCell(flattenedPoint, crustAddress, crustFlags, bestIndex, distance);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void NearestFrontPointCS(uint3 threadId : SV_DispatchThreadID,
                         uint groupID : SV_GroupID,
                         uint laneInGroup : SV_GroupThreadID)
{
    // The brute force search to find nearest points to the subducting points: our initial
    // thought was to use jump flooding for this, but given our point count (fairly small),
    // a simple brute force approach is likely more than sufficient for our needs.

    // every lane now takes part in the groupshared loads and barriers - so a lane past
    // the end of the list is aware of this, but doesn't return since it has to help still
    const uint idxLimit = LoadPlateLiveOffset(Globals.StepFrame.PlateCount);
    const bool isLive = threadId.x < idxLimit;

    // the live list is in plate order, and so are the front points: the plates of a groups
    // first and last cells bound one contiguous range of slots, even if the group spans multiple plates
    const uint groupFirstCell = groupID.x * SearchBlockSize;
    const uint groupLastCell = min(groupFirstCell + SearchBlockSize, idxLimit) - 1u;
    const uint firstPlate = PlateOfFlatCell(LoadLiveCell(groupFirstCell), Globals.StepFrame.PointCount);
    const uint sharedBegin = PlateFrontPointOffset.Load(firstPlate);
    const uint lastPlate = PlateOfFlatCell(LoadLiveCell(groupLastCell), Globals.StepFrame.PointCount) + 1u;
    const uint sharedEnd = PlateFrontPointOffset.Load(lastPlate);

    uint flattenedPoint = 0u;
    float3 worldPoint = float3(0.0f, 0.0f, 0.0f);
    uint begin = 0u;
    uint end = 0u;

    if (isLive)
    {
        flattenedPoint = LoadLiveCell(threadId.x);
        const uint plateIdx = PlateOfFlatCell(flattenedPoint, Globals.StepFrame.PointCount);
        const uint plateCell = flattenedPoint - plateIdx * Globals.StepFrame.PointCount;
        const float3x4 plateTransform = LoadRotation(plateIdx);
        const float3 latticePoint = HealpixPixToVec(uint(plateCell), Globals.StepFrame.HealpixOrder);
        worldPoint = PlateToWorld(latticePoint, plateTransform);
        begin = PlateFrontPointOffset.Load(plateIdx);
        end = PlateFrontPointOffset.Load(plateIdx + 1u);
    }

    const uint waveSize = WaveGetLaneCount();
    const uint waveCount = (SearchBlockSize + waveSize - 1u) / waveSize;
    const uint waveIndex = laneInGroup.x / waveSize;

    const float3 waveGroupSum = WaveActiveSum(worldPoint);
    if (WaveIsFirstLane())
    {
        SharedGroupCenterSum[waveIndex] = waveGroupSum;
    }

    GroupMemoryBarrierWithGroupSync();

    if (laneInGroup.x == 0u)
    {
        float3 sum = float3(0.0f, 0.0f, 0.0f);
        for (uint w = 0u; w < waveCount; ++w)
        {
            sum += SharedGroupCenterSum[w];
        }
        const float len = length(sum);
        if (len < 1e-5f)
        {
            SharedGroupCenter = float3(0.0f, 0.0f, 1.0f);
            SharedGroupAngle = 3.14159265f;
        }
        else
        {
            SharedGroupCenter = sum / len;
            SharedGroupAngle = 0.0f;
        }
    }

    GroupMemoryBarrierWithGroupSync();

    const float3 groupCenter = SharedGroupCenter;
    const float groupCos = isLive ? dot(worldPoint, groupCenter) : 1.0f;
    const float waveGroupMinCos = WaveActiveMin(groupCos);
    if (WaveIsFirstLane())
    {
        SharedGroupMinCos[waveIndex] = waveGroupMinCos;
    }

    GroupMemoryBarrierWithGroupSync();

    if (laneInGroup.x == 0u && SharedGroupAngle == 0.0f)
    {
        float minCos = 1.0f;
        for (uint w = 0u; w < waveCount; ++w)
        {
            minCos = min(minCos, SharedGroupMinCos[w]);
        }
        SharedGroupAngle = acos(clamp(minCos, -1.0f, 1.0f));
    }
    GroupMemoryBarrierWithGroupSync();

    const float groupAngle = SharedGroupAngle;

    NearestCandidate nearest0 = NoCandidate();
    NearestCandidate nearest1 = NoCandidate();
    NearestCandidate nearest2 = NoCandidate();
    NearestCandidate nearest3 = NoCandidate();

    for (uint sharedStart = sharedBegin; sharedStart < sharedEnd; sharedStart += SearchBlockSize)
    {
        const uint loadSlot = sharedStart + laneInGroup.x;
        const bool validTileSlot = loadSlot < sharedEnd;
        float3 tilePoint = float3(0.0f, 0.0f, 0.0f);
        if (validTileSlot)
        {
            const float4 loaded = FrontPoints.Load(loadSlot);
            SharedFrontPoints[laneInGroup.x] = loaded;
            tilePoint = loaded.xyz;
        }

        const float3 waveTileSum = WaveActiveSum(tilePoint);
        if (WaveIsFirstLane())
        {
            SharedTileCenterSum[waveIndex] = waveTileSum;
        }

        GroupMemoryBarrierWithGroupSync();

        if (laneInGroup.x == 0u)
        {
            float3 sum = float3(0.0f, 0.0f, 0.0f);
            for (uint w = 0u; w < waveCount; ++w)
            {
                sum += SharedTileCenterSum[w];
            }
            const float len = length(sum);
            if (len < 1e-5f)
            {
                SharedTileCenter = float3(0.0f, 0.0f, 1.0f);
                SharedTileAngle = 3.14159265f;
            }
            else
            {
                SharedTileCenter = sum / len;
                SharedTileAngle = 0.0f;
            }
        }

        GroupMemoryBarrierWithGroupSync();

        const float3 tileCenter = SharedTileCenter;
        const float tileCos = validTileSlot ? dot(tilePoint, tileCenter) : 1.0f;
        const float waveTileMinCos = WaveActiveMin(tileCos);
        if (WaveIsFirstLane())
        {
            SharedTileMinCos[waveIndex] = waveTileMinCos;
        }

        GroupMemoryBarrierWithGroupSync();

        if (laneInGroup.x == 0u && SharedTileAngle == 0.0f)
        {
            float minCos = 1.0f;
            for (uint w = 0u; w < waveCount; ++w)
            {
                minCos = min(minCos, SharedTileMinCos[w]);
            }
            SharedTileAngle = acos(clamp(minCos, -1.0f, 1.0f));
        }
        
        GroupMemoryBarrierWithGroupSync();

        const float tileAngle = SharedTileAngle;
        const float maxAllowedAngle = min(3.14159265f, ((Globals.PlanetConfig.ContinentalReachKm + 50.0f) / Globals.PlanetConfig.PlanetRadiusKm) + groupAngle + tileAngle);
        if (clamp(dot(groupCenter, tileCenter), -1.0f, 1.0f) >= cos(maxAllowedAngle))
        {
            // check this lanes own plate range, inside this shared block!
            const uint first = max(begin, sharedStart);
            const uint last = min(end, min(sharedStart + SearchBlockSize, sharedEnd));

            uint slot = first;
            for(; slot + SearchUnrollDepth <= last; slot += SearchUnrollDepth)
            {
                const uint sharedSlot = slot - sharedStart;
                nearest0 = Nearest(nearest0, MakeCandidate(worldPoint, SharedFrontPoints[sharedSlot]));
                nearest1 = Nearest(nearest1, MakeCandidate(worldPoint, SharedFrontPoints[sharedSlot + 1]));
                nearest2 = Nearest(nearest2, MakeCandidate(worldPoint, SharedFrontPoints[sharedSlot + 2]));
                nearest3 = Nearest(nearest3, MakeCandidate(worldPoint, SharedFrontPoints[sharedSlot + 3]));
            }

            for (; slot < last; ++slot)
            {
                nearest0 = Nearest(nearest0, MakeCandidate(worldPoint, SharedFrontPoints[slot - sharedStart]));
            }
        }

        GroupMemoryBarrierWithGroupSync();
    }

    // *now* "dead" cell threads can exit, as they have no further work to help with
    if (!isLive)
    {
        return;
    }

    const NearestCandidate best = Nearest(Nearest(nearest0, nearest1), Nearest(nearest2, nearest3));
    float distance = asfloat(0x7f800000);
    const int bestIndex = (best.Index == 0x7FFFFFFF) ? -1 : best.Index;
    if (bestIndex >= 0)
    {
        const float3 delta = worldPoint - HealpixPixToVec(uint(bestIndex), Globals.StepFrame.HealpixOrder);
        distance = 6370.0f * 2.0f * asin(clamp(0.5f * length(delta), 0.0f, 1.0f));
    }

    const uint crustAddress = PlateCellReadAddressFromFlat(flattenedPoint, Globals.StepFrame.PointCount);
    StoreCellState(crustAddress, bestIndex, distance);
}

[shader("compute")][numthreads(64, 1, 1)]
void FrontUpliftFromJfaCS(uint3 threadID : SV_DispatchThreadID)
{
    const uint liveLimit = LoadPlateLiveOffset(Globals.StepFrame.PlateCount);
    if (threadID.x >= liveLimit)
    {
        return;
    }

    const uint flattenedPoint = LoadLiveCell(threadID.x);
    const uint plateIndex = PlateOfFlatCell(flattenedPoint, Globals.StepFrame.PointCount);
    const uint plateCell = flattenedPoint - plateIndex * Globals.StepFrame.PointCount;
    const uint crustAddress = PlateCellReadAddress(plateIndex, plateCell, Globals.StepFrame.PointCount);
    const CrustFlagBits crustFlags = LoadCrustFlags(crustAddress);
    const bool isContinental = crustFlags.IsContinental();
    
    const float3x4 plateTransform = LoadRotation(plateIndex);
    const float3 worldPoint = PlateToWorld(HealpixPixToVec(plateCell, Globals.StepFrame.HealpixOrder), plateTransform);
    const uint worldPix = HealpixVecToPix(worldPoint, Globals.StepFrame.HealpixOrder);

    int bestFront = 0x7FFFFFFF;
    const uint packed = FrontJfaIn.Load(worldPix);
    const uint2 unpackedWord = UnpackJfaWord(packed);
    const uint plate = unpackedWord.x;
    const uint seed = unpackedWord.y;

    if (plate == plateIndex)
    {
        bestFront = (seed != JfaNoSeed) ? int(seed) : 0x7FFFFFFF;
    }
    else
    {
        // buried or 1-px rounding-edge fallback (0.1-0.2% of live cells)
        

        // first case, buried continental collision overlap cell->worldPix itself is a
        // collision front for secondPlate
        const FrontState frontState = LoadFrontStateIn(worldPix);
        const OwnersData owners = LoadOwnersIn(worldPix);
        if (frontState.GetSubduction() == FrontTypeCollision && owners.GetSecondPlate() == int(plateIndex))
        {
            bestFront = int(worldPix);
        }
        else
        {
            // scan the 8-ring neighbors for the closest same-plate seed
            uint baseFace;
            int faceX;
            int faceY;
            HealpixDecode(worldPix, Globals.StepFrame.HealpixOrder, baseFace, faceX, faceY);

            float bestCosine = -2.0f;
            for (uint dirIndex = 0u; dirIndex < 8u; ++dirIndex)
            {
                const int nbDx = k_NeighborDeltaX[dirIndex];
                const int nbDy = k_NeighborDeltaY[dirIndex];
                const int neighbor = HealpixNeighbor(baseFace,
                                                     faceX,
                                                     faceY,
                                                     nbDx,
                                                     nbDy,
                                                     Globals.StepFrame.HealpixOrder);
                
                if (neighbor < 0)
                {
                    continue;
                }

                const uint neighborPacked = FrontJfaIn.Load(uint(neighbor));
                const uint2 neighborUnpackedWord = UnpackJfaWord(neighborPacked);
                const uint neighborPlate = neighborUnpackedWord.x;
                const uint neighborSeed = neighborUnpackedWord.y;
                if (neighborPlate != plateIndex || neighborSeed == JfaNoSeed)
                {
                    continue;
                }

                const float candidateCos = dot(worldPoint, HealpixPixToVec(neighborSeed, Globals.StepFrame.HealpixOrder));
                const bool betterCosine = candidateCos > bestCosine;
                const bool equalCosine = candidateCos == bestCosine;
                const bool betterSeed = int(neighborSeed) < bestFront;
                if (betterCosine || (equalCosine && betterSeed))
                {
                    bestCosine = candidateCos;
                    bestFront = int(neighborSeed);
                }
            }
        }
    }

    float distanceKm = asfloat(0x7f800000); // initialize to +infinity
    int finalBestFront = (bestFront != 0x7fffffff) ? bestFront : -1;
    if (finalBestFront > -1)
    {
        const float3 delta = worldPoint - HealpixPixToVec(uint(finalBestFront), Globals.StepFrame.HealpixOrder);
        distanceKm = Globals.PlanetConfig.PlanetRadiusKm * 2.0f * asin(clamp(0.50f * length(delta), 0.0f, 1.0f));

        if (distanceKm > MaxReachKmForCell(isContinental))
        {
            finalBestFront = -1;
            distanceKm = asfloat(0x7f800000); // reset to +infinity
        }
    }

    ApplyUpliftForCell(flattenedPoint, crustAddress, crustFlags, finalBestFront, distanceKm);
}
