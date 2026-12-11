implementing PlanetLab;
__include Core.Bindings;
__include Core.Types;
__include Core.HEALPix;
__include Collision.Detect;

// Groupshared storage for suture cap spread, tiled suture distance, and escape histogram.
groupshared uint SharedSutureCapSpread;
groupshared uint SharedGroupInRange;
groupshared float4 SharedSuturePoints[SutureTileSize];
groupshared uint SharedEscapeBins[EscapeHistogramBins];


[shader("compute")]
[numthreads(256, 1, 1)]
void ComputeSutureCapSpreadCS(uint3 laneInGroup : SV_GroupThreadID)
{
    const uint lane = laneInGroup.x;
    if (lane == 0u)
    {
        SharedSutureCapSpread = 0u;
    }

    GroupMemoryBarrierWithGroupSync();

    const uint sutureCount = CollisionState.Load(ScratchSlotSutureCount);
    const uint capValid = CollisionState.Load(JobSlotSutureCapValid);
    float localMaxSpread = 0.0f;

    if (sutureCount > 0u && capValid != 0u)
    {
        const float3 capCenter = float3(
            asfloat(CollisionState.Load(JobSlotSutureCapCenterXBits)),
            asfloat(CollisionState.Load(JobSlotSutureCapCenterYBits)),
            asfloat(CollisionState.Load(JobSlotSutureCapCenterZBits)));

        for (uint anchorIndex = lane; anchorIndex < sutureCount; anchorIndex += 256u)
        {
            const float3 anchorPos = SuturePoints.Load(anchorIndex).xyz;
            localMaxSpread = max(localMaxSpread, 1.0f - dot(anchorPos, capCenter));
        }
    }

    const uint spreadBits = asuint(localMaxSpread);
    if (SUBGROUP_CAP >= 1u)
    {
        const uint waveMaxSpread = WaveActiveMax(spreadBits);
        if (WaveIsFirstLane())
        {
            InterlockedMax(SharedSutureCapSpread, waveMaxSpread);
        }
    }
    else if (spreadBits != 0u)
    {
        InterlockedMax(SharedSutureCapSpread, spreadBits);
    }

    GroupMemoryBarrierWithGroupSync();

    if (lane == 0u)
    {
        CollisionState.Store(JobSlotSutureCapSpreadBits, SharedSutureCapSpread);
    }
}

[shader("compute")]
[numthreads(SutureTileSize, 1, 1)]
void NearestSuturePointCS(uint3 threadId : SV_DispatchThreadID, uint3 laneInGroup : SV_GroupThreadID)
{
    const uint targetCell = threadId.x;
    const uint lane = laneInGroup.x;
    const bool inRange = targetCell < Globals.StepFrame.PointCount;

    const uint sutureCount = CollisionStateIn.Load(ScratchSlotSutureCount);
    if (sutureCount == 0u)
    {
        if (inRange)
        {
            SutureDistance.Store(targetCell, 1.0e9f);
        }
        return;
    }

    const float surgeRadiusKm = asfloat(CollisionStateIn.Load(JobSlotSurgeRadiusBits));
    const float searchRadiusKm = max(surgeRadiusKm, Globals.PlanetConfig.MinEscapeSearchRadiusKm);
    const float3 targetPos = inRange ? HealpixPixToVec(targetCell, Globals.StepFrame.HealpixOrder) : float3(0.0f, 0.0f, 1.0f);

    bool cellInRange = inRange;
    const uint capValid = CollisionStateIn.Load(JobSlotSutureCapValid);
    if (inRange && capValid != 0u)
    {
        const float3 capCenter = float3(
            asfloat(CollisionStateIn.Load(JobSlotSutureCapCenterXBits)),
            asfloat(CollisionStateIn.Load(JobSlotSutureCapCenterYBits)),
            asfloat(CollisionStateIn.Load(JobSlotSutureCapCenterZBits)));
        const float capSpread = asfloat(CollisionStateIn.Load(JobSlotSutureCapSpreadBits));
        const float capCos = clamp(1.0f - capSpread, -1.0f, 1.0f);
        const float capSin = sqrt(max(0.0f, 1.0f - capCos * capCos));

        float searchSin = 0.0f;
        float searchCos = 0.0f;
        sincos(searchRadiusKm / Globals.PlanetConfig.PlanetRadiusKm, searchSin, searchCos);

        const bool wrapsPi = (capCos < 0.0f) && (capSin < searchSin);
        const float minCos = wrapsPi ? -1.0f : (capCos * searchCos - capSin * searchSin);
        if (dot(targetPos, capCenter) < minCos)
        {
            cellInRange = false;
        }
    }

    if (lane == 0u)
    {
        SharedGroupInRange = 0u;
    }

    GroupMemoryBarrierWithGroupSync();

    if (cellInRange)
    {
        SharedGroupInRange = 1u;
    }

    GroupMemoryBarrierWithGroupSync();

    if (SharedGroupInRange == 0u)
    {
        if (inRange)
        {
            SutureDistance.Store(targetCell, 1.0e9f);
        }
        return;
    }

    float bestDot = -2.0f;
    for (uint tileBase = 0u; tileBase < sutureCount; tileBase += SutureTileSize)
    {
        const uint loadIndex = tileBase + lane;
        SharedSuturePoints[lane] = (loadIndex < sutureCount) ? SuturePoints.Load(loadIndex) : float4(0.0f, 0.0f, 0.0f, 0.0f);

        GroupMemoryBarrierWithGroupSync();

        if (cellInRange)
        {
            const uint tileEnd = min(SutureTileSize, sutureCount - tileBase);
            for (uint offset = 0u; offset < tileEnd; ++offset)
            {
                bestDot = max(bestDot, dot(targetPos, SharedSuturePoints[offset].xyz));
            }
        }

        GroupMemoryBarrierWithGroupSync();
    }

    if (inRange)
    {
        const float distanceKm = cellInRange
            ? (Globals.PlanetConfig.PlanetRadiusKm * acos(clamp(bestDot, -1.0f, 1.0f)))
            : 1.0e9f;
        SutureDistance.Store(targetCell, distanceKm);
    }
}

[shader("compute")]
[numthreads(EscapeHistogramBins, 1, 1)]
void EscapeHistogramCS(uint3 threadId : SV_DispatchThreadID, uint3 laneInGroup : SV_GroupThreadID)
{
    const uint lane = laneInGroup.x;
    const uint sutureCount = CollisionState.Load(ScratchSlotSutureCount);
    const uint sourceTerraneCount = CollisionState.Load(JobSlotSourceTerraneCount);
    const uint receivedCount = CollisionState.Load(ScratchSlotReceivedCount);
    const int rawDeficit = int(sourceTerraneCount) - int(receivedCount);

    if (sutureCount == 0u || rawDeficit <= 0)
    {
        return;
    }

    SharedEscapeBins[lane] = 0u;
    GroupMemoryBarrierWithGroupSync();

    const uint targetCell = threadId.x;
    if (targetCell < Globals.StepFrame.PointCount)
    {
        const uint targetPlate = CollisionState.Load(JobSlotTargetPlate);
        const CrustFlagBits targetFlags = LoadCrustFlagsIn(PlateCellReadAddress(targetPlate, targetCell, Globals.StepFrame.PointCount));
        const bool isFree = !(targetFlags.IsAlive() && targetFlags.IsContinental());

        if (isFree)
        {
            const float surgeRadiusKm = asfloat(CollisionState.Load(JobSlotSurgeRadiusBits));
            const float searchRadiusKm = max(surgeRadiusKm, Globals.PlanetConfig.MinEscapeSearchRadiusKm);
            const float distanceKm = SutureDistance.Load(targetCell);
            if (distanceKm < searchRadiusKm)
            {
                const uint bin = min(uint(floor((distanceKm / searchRadiusKm) * float(EscapeHistogramBins))),
                                     EscapeHistogramBins - 1u);
                InterlockedAdd(SharedEscapeBins[bin], 1u);
            }
        }
    }

    GroupMemoryBarrierWithGroupSync();

    const uint binCount = SharedEscapeBins[lane];
    if (binCount > 0u)
    {
        CollisionState.Add(CollisionEscapeHistBase + lane, binCount);
    }
}

[shader("compute")]
[numthreads(EscapeHistogramBins, 1, 1)]
void EscapePrefixSumCS(uint3 laneInGroup : SV_GroupThreadID)
{
    const uint lane = laneInGroup.x;
    SharedEscapeBins[lane] = CollisionState.Load(CollisionEscapeHistBase + lane);
    GroupMemoryBarrierWithGroupSync();

    if (lane != 0u)
    {
        return;
    }

    const uint sutureCount = CollisionState.Load(ScratchSlotSutureCount);
    const uint sourceTerraneCount = CollisionState.Load(JobSlotSourceTerraneCount);
    const uint receivedCount = CollisionState.Load(ScratchSlotReceivedCount);
    const int rawDeficit = int(sourceTerraneCount) - int(receivedCount);
    const uint deficit = (sutureCount > 0u && rawDeficit > 0)
        ? uint(round(Globals.PlanetConfig.CollisionAreaKept * float(rawDeficit)))
        : 0u;

    if (deficit == 0u)
    {
        CollisionState.Store(JobSlotEscapeRadiusBits, asuint(-1.0f));
        return;
    }

    const float surgeRadiusKm = asfloat(CollisionState.Load(JobSlotSurgeRadiusBits));
    const float searchRadiusKm = max(surgeRadiusKm, Globals.PlanetConfig.MinEscapeSearchRadiusKm);
    const float binWidthKm = searchRadiusKm / float(EscapeHistogramBins);

    uint cumulative = 0u;
    float escapeRadiusKm = searchRadiusKm;
    for (uint bin = 0u; bin < EscapeHistogramBins; ++bin)
    {
        const uint binCount = SharedEscapeBins[bin];
        const uint nextCumulative = cumulative + binCount;
        if (nextCumulative >= deficit)
        {
            const float fraction = (binCount > 0u)
                ? clamp(float(deficit - cumulative) / float(binCount), 0.0f, 1.0f)
                : 1.0f;
            escapeRadiusKm = (float(bin) + fraction) * binWidthKm;
            break;
        }
        cumulative = nextCumulative;
    }

    CollisionState.Store(JobSlotEscapeRadiusBits, asuint(escapeRadiusKm));
}

[shader("compute")]
[numthreads(64, 1, 1)]
void ApplyEscapeAndSurgeCS(uint3 threadId : SV_DispatchThreadID, uint3 laneInGroup : SV_GroupThreadID)
{
    const uint targetCell = threadId.x;
    if (targetCell >= Globals.StepFrame.PointCount)
    {
        return;
    }

    const uint sutureCount = CollisionStateIn.Load(ScratchSlotSutureCount);
    if (sutureCount == 0u)
    {
        return;
    }

    const uint targetPlate = CollisionStateIn.Load(JobSlotTargetPlate);
    uint targetFlat = PlateCellReadWriteAddress(targetPlate, targetCell, Globals.StepFrame.PointCount);
    const float distanceKm = SutureDistance.Load(targetCell);
    const float escapeRadiusKm = asfloat(CollisionStateIn.Load(JobSlotEscapeRadiusBits));
    const float surgeRadiusKm = asfloat(CollisionStateIn.Load(JobSlotSurgeRadiusBits));
    const float surgeAmplitudeKm = asfloat(CollisionStateIn.Load(JobSlotSurgeAmplitudeBits));

    const CrustFlagBits targetFlags = LoadCrustFlags(targetFlat);
    bool isContinental = targetFlags.IsAlive() && targetFlags.IsContinental();
    const bool needsEscape = !isContinental && escapeRadiusKm >= 0.0f && distanceKm <= escapeRadiusKm;
    const uint escapeFlat = PlateCellWriteAddressGroup64(
        laneInGroup.x, needsEscape, targetPlate, targetCell, Globals.StepFrame.PointCount);

    if (needsEscape)
    {
        targetFlat = escapeFlat;
        StoreCrustFlags(targetFlat, PackCrustFlags(true, true));
        StoreCrustState(targetFlat, Globals.PlanetConfig.CratonThicknessKm, Globals.StepFrame.Time, Globals.StepFrame.Time, 0);
        isContinental = true;
    }

    if (isContinental && distanceKm < surgeRadiusKm)
    {
        const float ratio = clamp(distanceKm / surgeRadiusKm, 0.0f, 1.0f);
        const float oneMinusRatioSquared = 1.0f - ratio * ratio;
        const float surgeKm = surgeAmplitudeKm * oneMinusRatioSquared * oneMinusRatioSquared;

        CrustStateData crustState = LoadCrustState(targetFlat);
        const float surgeThicknessKm = surgeKm / AiryLandFactor(Globals.PlanetConfig.ContinentalDensity);
        crustState.SetThickness(min(crustState.GetThickness() + surgeThicknessKm, Globals.PlanetConfig.MaxCrustThicknessKm));
        if (surgeKm > Globals.PlanetConfig.HimalayanSurgeThresholdKm)
        {
            crustState.SetOrogenyType(OrogenyHimalayan);
            crustState.SetOrogenyTime(Globals.StepFrame.Time);
        }
        StoreCrustState(targetFlat, crustState);
    }
}

