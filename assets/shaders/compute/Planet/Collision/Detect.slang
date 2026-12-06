implementing PlanetLab;
__include Core.Bindings;
__include Core.SubgroupOps;
__include Core.Types;
__include Core.HEALPix;

// Phase 2: Pure-GPU Continental Collision, Allegretti 2x2 BKE Connected-Component Labeling,
// Terrane Transfer, 1-Dispatch Tiled Suture Distance, Escape Crust Histogram, and Himalayan Surge.
// Reference: Cortial et al. (2019) Section 4.2, Allegretti et al. (IEEE TPDS 2020), tectonics.py Collide/Terrane/TransferTerrane.

internal static const float CollisionSpeedFixedScale = 1024.0f;
internal static const uint NoCollisionPair = 0xFFFFFFFFu;
internal static const int OrogenyHimalayan = 2;
internal static const float SuturePositionFixedScale = 16384.0f;
internal static const uint EscapeHistogramBins = 64u;
internal static const uint SutureTileSize = 64u;

// CollisionJob word indices (16 uints total).
internal static const uint JobSlotPlateA = 0u;
internal static const uint JobSlotPlateB = 1u;
internal static const uint JobSlotAverageSpeedBits = 2u;
internal static const uint JobSlotSourcePlate = 3u;
internal static const uint JobSlotTargetPlate = 4u;
internal static const uint JobSlotSourceSlot = 5u;
internal static const uint JobSlotSurgeRadiusBits = 6u;
internal static const uint JobSlotSurgeAmplitudeBits = 7u;
internal static const uint JobSlotSourceTerraneCount = 8u;
internal static const uint JobSlotEscapeRadiusBits = 9u;
internal static const uint JobSlotSutureCapCenterXBits = 10u;
internal static const uint JobSlotSutureCapCenterYBits = 11u;
internal static const uint JobSlotSutureCapCenterZBits = 12u;
internal static const uint JobSlotSutureCapValid = 13u;
internal static const uint JobSlotSutureCapSpreadBits = 14u;

// CollideScratchCounters word indices inside CollisionState (8 uints starting at CollisionScratchBase = 16).
internal static const uint ScratchSlotTerraneCountA = CollisionScratchBase + 0u;
internal static const uint ScratchSlotTerraneCountB = CollisionScratchBase + 1u;
internal static const uint ScratchSlotSutureCount = CollisionScratchBase + 2u;
internal static const uint ScratchSlotReceivedCount = CollisionScratchBase + 3u;
internal static const uint ScratchSlotTotalContA = CollisionScratchBase + 4u;
internal static const uint ScratchSlotTotalContB = CollisionScratchBase + 5u;
internal static const uint ScratchSlotTotalOceanA = CollisionScratchBase + 6u;
internal static const uint ScratchSlotTotalOceanB = CollisionScratchBase + 7u;

internal static const float2 k_ProbeCompass[8] =
{
    float2( 1.0f,  0.0f),
    float2(-1.0f,  0.0f),
    float2( 0.0f,  1.0f),
    float2( 0.0f, -1.0f),
    float2( 0.70710678f,  0.70710678f),
    float2(-0.70710678f,  0.70710678f),
    float2( 0.70710678f, -0.70710678f),
    float2(-0.70710678f, -0.70710678f),
};


// -----------------------------------------------------------------------------
// Shared Helpers
// -----------------------------------------------------------------------------

bool FindContinentalOverlap(in OwnersData owners, out uint lowPlate, out uint highPlate)
{
    lowPlate = NoCollisionPair;
    highPlate = NoCollisionPair;

    const int bestPlate = owners.GetBestPlate();
    const int secondPlate = owners.GetSecondPlate();
    if (bestPlate < 0 || secondPlate < 0)
    {
        return false;
    }

    const uint bestFlat = PlateCellReadAddress(uint(bestPlate), uint(owners.GetBestCell()), Globals.StepFrame.PointCount);
    const uint secondFlat = PlateCellReadAddress(uint(secondPlate), uint(owners.GetSecondCell()), Globals.StepFrame.PointCount);
    const CrustFlagBits bestFlags = LoadCrustFlagsIn(bestFlat);
    const CrustFlagBits secondFlags = LoadCrustFlagsIn(secondFlat);
    if (!bestFlags.IsAlive() || !bestFlags.IsContinental() ||
        !secondFlags.IsAlive() || !secondFlags.IsContinental())
    {
        return false;
    }

    lowPlate = uint(min(bestPlate, secondPlate));
    highPlate = uint(max(bestPlate, secondPlate));
    return true;
}

// A docking overlap: continental crust of one plate over live ocean of the other, where the continent's plate is the
// downgoing plate of the pair's ocean-ocean front. continentPlate gets the plate that carries the continent.
bool FindDockingOverlap(in OwnersData owners, out uint lowPlate, out uint highPlate, out uint continentPlate)
{
    lowPlate = NoCollisionPair;
    highPlate = NoCollisionPair;
    continentPlate = NoCollisionPair;

    const int bestPlate = owners.GetBestPlate();
    const int secondPlate = owners.GetSecondPlate();
    if (bestPlate < 0 || secondPlate < 0)
    {
        return false;
    }

    const CrustFlagBits bestFlags = LoadCrustFlagsIn(
        PlateCellReadAddress(uint(bestPlate), uint(owners.GetBestCell()), Globals.StepFrame.PointCount));
    const CrustFlagBits secondFlags = LoadCrustFlagsIn(
        PlateCellReadAddress(uint(secondPlate), uint(owners.GetSecondCell()), Globals.StepFrame.PointCount));
    if (!bestFlags.IsAlive() || !secondFlags.IsAlive() || bestFlags.IsContinental() == secondFlags.IsContinental())
    {
        return false;
    }

    const uint low = uint(min(bestPlate, secondPlate));
    const uint high = uint(max(bestPlate, secondPlate));
    const uint pairBase = (low * Globals.StepFrame.PlateCount + high) * PairStatStride;
    const uint pairVotes = PairStats.Load(pairBase + PairStatVotes);
    if (pairVotes < Globals.PlanetConfig.MinDockPolarityVotes)
    {
        return false;
    }

    // the plate that more ocean-overlap points put on top overrides; the other plate goes down
    const bool lowOverrides = 2u * PairStats.Load(pairBase + PairStatLowVotes) >= pairVotes;
    const uint downgoingPlate = lowOverrides ? high : low;
    const uint continentalPlate = uint(bestFlags.IsContinental() ? bestPlate : secondPlate);
    if (continentalPlate != downgoingPlate)
    {
        return false;
    }

    lowPlate = low;
    highPlate = high;
    continentPlate = continentalPlate;
    return true;
}

bool HasLiveContinentalCellOf(in OwnersData owners, uint plate)
{
    if (owners.GetBestPlate() == int(plate))
    {
        const CrustFlagBits flags = LoadCrustFlagsIn(PlateCellReadAddress(plate, uint(owners.GetBestCell()), Globals.StepFrame.PointCount));

        if (flags.IsAlive() && flags.IsContinental())
        {
            return true;
        }
    }

    if (owners.GetSecondPlate() == int(plate))
    {
        const CrustFlagBits flags = LoadCrustFlagsIn(PlateCellReadAddress(plate, uint(owners.GetSecondCell()), Globals.StepFrame.PointCount));

        if (flags.IsAlive() && flags.IsContinental())
        {
            return true;
        }
    }

    return false;
}

// A probe passes when it is overlap of the same pair, or when the hidden plate has no continental crust there. The
// second case means the hidden continental piece ends inside the probe ring: it is swallowed whole and must collide.
// Without it, a hidden sliver narrower than the probe ring never collided and travelled through the top continent.
// A real first contact still fails: the probes on the hidden plate's side find its continent.
bool IsOverlapDeepEnough(in float3 worldPoint, uint lowPlate, uint highPlate, uint hiddenPlate)
{
    const float cellSpacingKm = sqrt(2.0f * HealpixTwoPi / float(Globals.StepFrame.PointCount)) * Globals.PlanetConfig.PlanetRadiusKm;
    const float halfPenetrationAngle = 0.5f * (Globals.PlanetConfig.TerranePenetrationKm + cellSpacingKm) / Globals.PlanetConfig.PlanetRadiusKm;

    const float3 referenceAxis = abs(worldPoint.z) < 0.9f
        ? float3(0.0f, 0.0f, 1.0f)
        : float3(1.0f, 0.0f, 0.0f);
    const float3 tangentU = normalize(cross(referenceAxis, worldPoint));
    const float3 tangentV = cross(worldPoint, tangentU);

    [unroll]
    for (uint ring = 0u; ring < 2u; ++ring)
    {
        const float probeAngle = (ring == 0u ? 0.5f : 1.0f) * halfPenetrationAngle;
        float sinAngle = 0.0f;
        float cosAngle = 0.0f;
        sincos(probeAngle, sinAngle, cosAngle);

        [unroll]
        for (uint dirIndex = 0u; dirIndex < 8u; ++dirIndex)
        {
            const float2 compass = k_ProbeCompass[dirIndex];
            const float3 probeDirection = normalize(
                worldPoint * cosAngle + (tangentU * compass.x + tangentV * compass.y) * sinAngle);
            const uint probePoint = HealpixVecToPix(probeDirection, Globals.StepFrame.HealpixOrder);
            const OwnersData probeOwners = LoadOwnersIn(probePoint);

            uint probeLow;
            uint probeHigh;
            const bool isPairOverlap = FindContinentalOverlap(probeOwners, probeLow, probeHigh) &&
                                       probeLow == lowPlate && probeHigh == highPlate;

            if (!isPairOverlap && HasLiveContinentalCellOf(probeOwners, hiddenPlate))
            {
                return false;
            }
        }
    }

    return true;
}


// -----------------------------------------------------------------------------
// Stage 0: Zero-Cost Gating (DetectCollisionsCS & SelectCollisionPairCS)
// -----------------------------------------------------------------------------

[shader("compute")]
[numthreads(64, 1, 1)]
void DetectCollisionsCS(uint3 threadId : SV_DispatchThreadID)
{
    if (Globals.PlanetConfig.QpSolverEnabled != 0u)
    {
        return;
    }

    const uint worldPointIndex = threadId.x;
    if (worldPointIndex >= Globals.StepFrame.PointCount)
    {
        return;
    }

    const OwnersData owners = LoadOwnersIn(worldPointIndex);
    uint lowPlate;
    uint highPlate;
    uint continentPlate = NoCollisionPair;
    const bool isCollision = FindContinentalOverlap(owners, lowPlate, highPlate);
    const bool isDocking = !isCollision && FindDockingOverlap(owners, lowPlate, highPlate, continentPlate);

    if (!isCollision && !isDocking)
    {
        return;
    }

    // A collision counts at lowPlate * PlateCount + highPlate. A dock counts in the other triangle of the same
    // tables, at highPlate * PlateCount + lowPlate, so that SelectCollisionPairCS can give collisions priority.
    const uint pairIndex = isDocking
        ? highPlate * Globals.StepFrame.PlateCount + lowPlate
        : lowPlate * Globals.StepFrame.PlateCount + highPlate;
    const uint pairBase = pairIndex * PairStatStride;
    const float4 poleRatesLow = LoadPoleRates(lowPlate);
    const float4 poleRatesHigh = LoadPoleRates(highPlate);
    const float3 relativeSpin = (poleRatesLow.xyz * poleRatesLow.w) - (poleRatesHigh.xyz * poleRatesHigh.w);
    const float3 worldPoint = HealpixPixToVec(worldPointIndex, Globals.StepFrame.HealpixOrder);
    const float convergenceSpeed = length(cross(relativeSpin, worldPoint)) * Globals.PlanetConfig.PlanetRadiusKm;

    PairStats.Add(pairBase + PairStatCollisionCount, 1u);
    PairStats.Add(pairBase + PairStatCollisionSpeedSum, uint(round(convergenceSpeed * CollisionSpeedFixedScale)));

    // a terrane docks at first contact, so a dock needs no depth test and no deep count
    if (!isDocking && IsOverlapDeepEnough(worldPoint, lowPlate, highPlate, uint(owners.GetSecondPlate())))
    {
        PairStats.Add(pairBase + PairStatCollisionDeepCount, 1u);
    }
}

uint CurrentStepIndex()
{
    return uint(round(Globals.StepFrame.Time / max(Globals.StepFrame.TimeStepMy, 1.0e-6f)));
}

// The dock pair for this step: the first dock pair after a start index that moves by one pair each step. A pair in
// its cooldown (a dock that was too large) is skipped.
uint SelectDockPair(uint lane, uint totalPairs)
{
    const uint stepIndex = CurrentStepIndex();
    const uint startPair = stepIndex % totalPairs;
    uint localBestKey = NoCollisionPair;

    for (uint pairIndex = lane; pairIndex < totalPairs; pairIndex += 32u)
    {
        const uint plateA = pairIndex / Globals.StepFrame.PlateCount;
        const uint plateB = pairIndex % Globals.StepFrame.PlateCount;
        if (plateA >= plateB)
        {
            continue;
        }

        const uint dockIndex = plateB * Globals.StepFrame.PlateCount + plateA;
        const bool coolingDown = stepIndex < DockCooldownIn.Load(pairIndex);
        if (!coolingDown && PairStatsIn.Load(dockIndex * PairStatStride + PairStatCollisionCount) >= Globals.PlanetConfig.MinCollisionCells)
        {
            localBestKey = min(localBestKey, (pairIndex + totalPairs - startPair) % totalPairs);
        }
    }

    const uint bestKey = Group32ReduceMin(lane, localBestKey);
    return (bestKey == NoCollisionPair) ? NoCollisionPair : (bestKey + startPair) % totalPairs;
}

[shader("compute")]
[numthreads(32, 1, 1)]
void SelectCollisionPairCS(uint3 laneInGroup : SV_GroupThreadID)
{
    const uint lane = laneInGroup.x;
    const uint totalPairs = Globals.StepFrame.PlateCount * Globals.StepFrame.PlateCount;

    uint localBestPair = NoCollisionPair;
    for (uint pairIndex = lane; pairIndex < totalPairs; pairIndex += 32u)
    {
        const uint pairBase = pairIndex * PairStatStride;
        const uint overlapCount = PairStatsIn.Load(pairBase + PairStatCollisionCount);
        const uint deepCount = PairStatsIn.Load(pairBase + PairStatCollisionDeepCount);
        if (overlapCount >= Globals.PlanetConfig.MinCollisionCells && deepCount > 0u)
        {
            localBestPair = min(localBestPair, pairIndex);
        }
    }

    // a collision goes first; a dock runs only in a step with no collision
    const uint winningCollision = Group32ReduceMin(lane, localBestPair);
    const uint winningDock = SelectDockPair(lane, totalPairs);
    const uint winningPair = (winningCollision != NoCollisionPair) ? winningCollision : winningDock;
    const bool isDockJob = (winningCollision == NoCollisionPair) && (winningDock != NoCollisionPair);

    // Clear per-collision histogram & scratch counters only when a collision actually triggers.
    if (winningPair != NoCollisionPair)
    {
        for (uint bin = lane; bin < EscapeHistogramBins; bin += 32u)
        {
            CollisionState.Store(CollisionEscapeHistBase + bin, 0u);
        }
    }

    if (lane != 0u)
    {
        return;
    }

    if (winningPair == NoCollisionPair)
    {
        CollisionState.Store(JobSlotPlateA, NoCollisionPair);
        CollisionState.Store(JobSlotPlateB, NoCollisionPair);
        [unroll]
        for (uint slot = 0u; slot < 4u; ++slot)
        {
            CollideDispatch.Store(slot * 3u + 0u, 0u);
            CollideDispatch.Store(slot * 3u + 1u, 1u);
            CollideDispatch.Store(slot * 3u + 2u, 1u);
        }
        return;
    }

    const uint plateA = winningPair / Globals.StepFrame.PlateCount;
    const uint plateB = winningPair % Globals.StepFrame.PlateCount;
    const uint countIndex = isDockJob ? (plateB * Globals.StepFrame.PlateCount + plateA) : winningPair;
    const uint countBase = countIndex * PairStatStride;
    const uint overlapCount = max(PairStatsIn.Load(countBase + PairStatCollisionCount), 1u);
    const float averageSpeed = (float(PairStatsIn.Load(countBase + PairStatCollisionSpeedSum)) / CollisionSpeedFixedScale)
                             / float(overlapCount);

    CollisionState.Store(JobSlotPlateA, plateA);
    CollisionState.Store(JobSlotPlateB, plateB);
    CollisionState.Store(JobSlotAverageSpeedBits, asuint(averageSpeed));
    CollisionState.Store(JobSlotSutureCapValid, 0u);
    CollisionState.Store(JobSlotEscapeRadiusBits, asuint(-1.0f));

    [unroll]
    for (uint counterIndex = 0u; counterIndex < 8u; ++counterIndex)
    {
        CollisionState.Store(CollisionScratchBase + counterIndex, 0u);
    }

    CollisionState.Store(CollisionSuturePosSumBase + 0u, 0u);
    CollisionState.Store(CollisionSuturePosSumBase + 1u, 0u);
    CollisionState.Store(CollisionSuturePosSumBase + 2u, 0u);

    const uint tilesPerPlate = Globals.StepFrame.PointCount >> 8u;
    const uint blocksPerPlate = Globals.StepFrame.PointCount >> 2u;
    const uint tileGroups = 2u * tilesPerPlate;
    const uint blockGroups = ((2u * blocksPerPlate) + 63u) / 64u;
    const uint cellGroups = (Globals.StepFrame.PointCount + 63u) / 64u;

    CollideDispatch.Store(0u, tileGroups);
    CollideDispatch.Store(1u, 1u);
    CollideDispatch.Store(2u, 1u);

    CollideDispatch.Store(3u, blockGroups);
    CollideDispatch.Store(4u, 1u);
    CollideDispatch.Store(5u, 1u);

    CollideDispatch.Store(6u, cellGroups);
    CollideDispatch.Store(7u, 1u);
    CollideDispatch.Store(8u, 1u);

    CollideDispatch.Store(9u, 1u);
    CollideDispatch.Store(10u, 1u);
    CollideDispatch.Store(11u, 1u);
}

