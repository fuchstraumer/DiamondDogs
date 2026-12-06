implementing PlanetLab;
__include Core.Bindings;
__include Core.Types;
__include Core.HEALPix;
__include Boundaries.Classify;

// Optional GPU telemetry passes and native 1D HEALPix state dump.
// Telemetry passes are registered in Loom only when PlanetGraphConfig::EnableTelemetry is true; when they are
// not registered they cost nothing, in every build configuration.
//
// Slot layout (160 uint words, mirrored 1:1 in PlanetGraph.hpp::telemetry_slots):
//   [0..31]   Cumulative event counters and 64-bit integer height sums in meters (order-independent)
//   [32..63]  Latest-step counters: world-surface counters (computed over world points via OwnersIn), and the
//             sparse tile counts in [50..55]
//   [64..95]  Latest-step per-plate live cell counts (up to 32 plates)
//   [96..127] Latest-step per-plate continental cell counts (up to 32 plates)
//   [128..143] Latest-step world-surface continental relief histogram (16 bins, 0.5 km over [0, 8) km)
//   [144..150] Peaks over the run: tile occupancy, new tiles per step, plate-frame live cells
//   [151..155] The collision or dock job of the last step; [156..159] reserved
//   [160..239] Cumulative crust volume ledger: 10 lines x 4 sums x 2 words (TelemetryVolumeCutCS)
//   [240..243] Latest-step crust volume totals: oceanic, then continental (2 words each)
//   [244..247] Initial crust volume totals (TelemetryVolumeSeedCS): oceanic, then continental (2 words each)
//   [248..255] Edge chains (TelemetryEdgeChainsCS): latest-step chains listed and slotted, root overflow; cumulative
//              slot overflow, births, deaths, splits and kind changes
//   [256..263] M1 invariant counters (I1 non-opening new ocean + ClassifyGap fallbacks; I4 partial transfers)
//   [264..283] M1 invariant I2 continental cell ledger: 10 volume cut lines x 2 words (gained, lost)

static const uint TelemetryCounterWords = 288u;

// Cumulative counters (zeroed on init/reset, accumulated across steps)
static const uint TelemetrySlotStepsObserved              = 0u;
static const uint TelemetrySlotCollisionsTriggered        = 1u;
static const uint TelemetrySlotTerraneCellsTransferred    = 2u;
static const uint TelemetrySlotOceanCellsBorn             = 3u;
static const uint TelemetrySlotSubductionOverlapPoints    = 4u;
static const uint TelemetrySlotUpliftOceanToContFlips     = 5u;
static const uint TelemetrySlotUpliftVolcanicToContFlips  = 6u;
static const uint TelemetrySlotUpliftVolcanicOverwritten  = 7u;
static const uint TelemetrySlotPlumeOceanToContFlips      = 8u;
static const uint TelemetrySlotPlumeVolcanicCellsActive   = 9u;
static const uint TelemetrySlotRiftsCompleted             = 10u;
static const uint TelemetrySlotRiftsBlockedNoFreeSlot     = 11u;
static const uint TelemetrySlotRiftsBlockedNotWarm        = 12u;
static const uint TelemetrySlotRiftsBlockedTooSmall       = 13u;
static const uint TelemetrySlotRiftsBlockedPickFailed     = 14u;
static const uint TelemetrySlotCollapseCellsActive        = 15u;
static const uint TelemetrySlotSnapOverflowCells          = 16u;

// Cumulative 64-bit integer height sums in meters (lo/hi pairs; quantized per lane before WaveActiveSum
// so results are strictly invariant to LiveCell atomic cursor order). Host multiplies by 0.001 * cellAreaKm2.
static const uint TelemetrySlotUpliftHeightAddedMetersLo       = 18u;
static const uint TelemetrySlotUpliftHeightAddedMetersHi       = 19u;
static const uint TelemetrySlotUpliftLinearErosionMetersLo     = 20u;
static const uint TelemetrySlotUpliftLinearErosionMetersHi     = 21u;
static const uint TelemetrySlotPlumeHeightAddedMetersLo        = 22u;
static const uint TelemetrySlotPlumeHeightAddedMetersHi        = 23u;
static const uint TelemetrySlotPlumeOceanicErosionMetersLo     = 24u;
static const uint TelemetrySlotPlumeOceanicErosionMetersHi     = 25u;
static const uint TelemetrySlotErosionDiffusionAddedMetersLo   = 26u;
static const uint TelemetrySlotErosionDiffusionAddedMetersHi   = 27u;
static const uint TelemetrySlotErosionRemovedMetersLo          = 28u;
static const uint TelemetrySlotErosionRemovedMetersHi          = 29u;

// Latest-step snapshot scalars (reset at the start of each step in TelemetryPreUpliftCS)
static const uint TelemetrySlotPlateFrameLiveCells        = 32u;
static const uint TelemetrySlotWorldCells                 = 33u;
static const uint TelemetrySlotContinentalCells           = 34u;
static const uint TelemetrySlotOceanicCells               = 35u;
static const uint TelemetrySlotVolcanicOceanicCells       = 36u;
static const uint TelemetrySlotAndeanCells                = 37u;
static const uint TelemetrySlotHimalayanCells             = 38u;
static const uint TelemetrySlotIslandArcCells             = 39u;
static const uint TelemetrySlotSubductionFrontCells       = 40u;
static const uint TelemetrySlotCollisionFrontCells        = 41u;
static const uint TelemetrySlotYoungOceanCellsUnder5My    = 42u;
static const uint TelemetrySlotOceanAgeSumTenthsMy        = 43u;
static const uint TelemetrySlotLandBelow05KmCells         = 44u;
static const uint TelemetrySlotLandAbove5KmCells          = 45u;
static const uint TelemetrySlotReliefMaxMm                = 46u;
static const uint TelemetrySlotLastStepCollisionFired     = 47u;
static const uint TelemetrySlotLastStepRiftOutcome        = 48u;
static const uint TelemetrySlotOceanAgeSumTenthsMyHi      = 49u; // high word of slot 43: order 9 overflows 32 bits

// Latest-step sparse tile counts (TelemetryTileOccupancyCS): occupied (plate, tile) pairs for 4x4, 8x8 and 16x16
// tiles, then the pairs that were not occupied at the step before.
static const uint TelemetrySlotTileLatestBase             = 50u;
static const uint TelemetryTileSlotCount                  = 6u;

// Peaks over the run. TelemetryPreUpliftCS folds in the latest tile counts of the step before, so the host takes
// the max of the peak and the latest value.
static const uint TelemetrySlotTilePeakBase               = 144u;
static const uint TelemetrySlotPeakPlateFrameLiveCells    = 150u;
// The collision or dock job of the last step: the pair (plate A = 0xFFFFFFFF when no job ran), the seeded terrane
// cells on each plate, and the source cells the job moves (0 when a dock was too large)
static const uint TelemetrySlotLastJobPlateA              = 151u;
static const uint TelemetrySlotLastJobPlateB              = 152u;
static const uint TelemetrySlotLastJobSeededA             = 153u;
static const uint TelemetrySlotLastJobSeededB             = 154u;
static const uint TelemetrySlotLastJobSourceCells         = 155u;

// Nested HEALPix order makes each 4x4, 8x8 and 16x16 tile a run of 16, 64 and 256 consecutive cells.
static const uint TelemetryTileCells4                     = 16u;
static const uint TelemetryTileCells16                    = 256u;

// Crust volume ledger. Each cut pass compares the thickness of every pool cell with the value at the cut before,
// and adds the change to its own line. A line holds 4 sums of thickness in meters (one cell area per meter), each 64
// bits: oceanic added, oceanic removed, continental added, continental removed. The cut after the last crust write of
// the step also sums the totals. All sums are integers, so the lines added together equal the totals exactly.
static const uint TelemetrySlotVolumeLineBase             = 160u;
static const uint TelemetryVolumeLineCount                = 10u;
static const uint TelemetryVolumeWordsPerLine             = 8u;
static const uint TelemetrySlotVolumeOceanTotalLo         = 240u;
static const uint TelemetrySlotVolumeOceanTotalHi         = 241u;
static const uint TelemetrySlotVolumeContTotalLo          = 242u;
static const uint TelemetrySlotVolumeContTotalHi          = 243u;
static const uint TelemetrySlotVolumeOceanInitialLo       = 244u;
static const uint TelemetrySlotVolumeOceanInitialHi       = 245u;
static const uint TelemetrySlotVolumeContInitialLo        = 246u;
static const uint TelemetrySlotVolumeContInitialHi        = 247u;
static const uint TelemetryVolumeContinentalBit           = 0x80000000u;

// Edge chains (EdgeChains.slang header words): latest step, then cumulative
static const uint TelemetrySlotChainsListed               = 248u;
static const uint TelemetrySlotChainsSlotted              = 249u;
static const uint TelemetrySlotChainRootOverflow          = 250u;
static const uint TelemetrySlotChainSlotOverflow          = 251u;
static const uint TelemetrySlotChainBirths                = 252u;
static const uint TelemetrySlotChainDeaths                = 253u;
static const uint TelemetrySlotChainSplits                = 254u;
static const uint TelemetrySlotChainKindChanges           = 255u;

// M1 invariant counters (cumulative, read-only telemetry)
static const uint TelemetrySlotInvI1NewOceanTotal         = 256u;
static const uint TelemetrySlotInvI1NonOpeningNewOcean    = 257u;
static const uint TelemetrySlotInvI1ClosingFallback       = 258u;
static const uint TelemetrySlotInvI1TransformFallback     = 259u;
static const uint TelemetrySlotInvI1ClosingCopy           = 260u;
static const uint TelemetrySlotInvI1KeepExisting          = 261u;
static const uint TelemetrySlotInvI4TerraneClearedCells   = 262u;
static const uint TelemetrySlotInvI4ShardPartialCells     = 263u;
// Per-volume-cut continental cell counts: 10 lines x 2 words (gained, lost)
static const uint TelemetrySlotVolumeContCellsBase        = 264u;

// Latest-step per-plate counts (up to 32 plates) and relief histogram
static const uint TelemetrySlotPlateCellCountBase         = 64u;
static const uint TelemetrySlotPlateContCountBase         = 96u;
static const uint TelemetrySlotReliefHistBase             = 128u; // 16 bins [0..8) km, 0.5 km width

internal void TelemetryWaveAdd(uint slot, uint value)
{
    if (SUBGROUP_CAP >= 1u)
    {
        const uint waveSum = WaveActiveSum(value);

        if (WaveIsFirstLane() && waveSum != 0u)
        {
            TelemetryCounters.Add(slot, waveSum);
        }

        return;
    }

    if (value != 0u)
    {
        TelemetryCounters.Add(slot, value);
    }
}

internal void TelemetryWaveAdd64(uint loSlot, uint hiSlot, uint laneValue)
{
    if (SUBGROUP_CAP >= 1u)
    {
        const uint waveSum = WaveActiveSum(laneValue);

        if (WaveIsFirstLane() && waveSum != 0u)
        {
            const uint prevLo = TelemetryCounters.Add(loSlot, waveSum);

            if (prevLo + waveSum < prevLo)
            {
                TelemetryCounters.Add(hiSlot, 1u);
            }
        }

        return;
    }

    if (laneValue != 0u)
    {
        const uint prevLo = TelemetryCounters.Add(loSlot, laneValue);

        if (prevLo + laneValue < prevLo)
        {
            TelemetryCounters.Add(hiSlot, 1u);
        }
    }
}

internal uint PackTelemetryMeta(bool isContinental, int orogenyType)
{
    const uint contBit = isContinental ? 1u : 0u;
    const uint orogBits = (uint(clamp(orogenyType, 0, 15)) & 15u) << 1u;
    return contBit | orogBits;
}

internal void StoreTelemetrySnap(uint slot, bool isContinental, int orogenyType, float reliefKm)
{
    const uint base = slot * 2u;
    TelemetryCellSnap.Store(base + 0u, PackTelemetryMeta(isContinental, orogenyType));
    TelemetryCellSnap.Store(base + 1u, asuint(reliefKm));
}

internal void LoadTelemetrySnap(uint slot, out bool isContinental, out int orogenyType, out float reliefKm)
{
    const uint base = slot * 2u;
    const uint meta = TelemetryCellSnap.Load(base + 0u);
    isContinental = (meta & 1u) != 0u;
    orogenyType = int((meta >> 1u) & 15u);
    reliefKm = asfloat(TelemetryCellSnap.Load(base + 1u));
}

// Runs right before FrontDistanceAndUpliftCS: snapshots pre-uplift state per live cell, resets
// per-step snapshot counters, and records the collision ledger from Collide.slang.
[shader("compute")]
[numthreads(64, 1, 1)]
void TelemetryPreUpliftCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint slot = threadId.x;
    const uint liveLimit = LiveCellIn.Load(Globals.StepFrame.PlateCount);
    const uint snapCap = Globals.StepFrame.PointCount * 2u;

    if (slot == 0u)
    {
        TelemetryCounters.Add(TelemetrySlotStepsObserved, 1u);

        for (uint tileSlot = 0u; tileSlot < TelemetryTileSlotCount; ++tileSlot)
        {
            const uint latest = TelemetryCounters.Load(TelemetrySlotTileLatestBase + tileSlot);
            TelemetryCounters.Max(TelemetrySlotTilePeakBase + tileSlot, latest);
        }

        TelemetryCounters.Max(TelemetrySlotPeakPlateFrameLiveCells, liveLimit);

        for (uint clearSlot = 32u; clearSlot < 64u; ++clearSlot)
        {
            TelemetryCounters.Store(clearSlot, 0u);
        }

        for (uint clearBin = 0u; clearBin < 16u; ++clearBin)
        {
            TelemetryCounters.Store(TelemetrySlotReliefHistBase + clearBin, 0u);
        }

        TelemetryCounters.Store(TelemetrySlotPlateFrameLiveCells, liveLimit);
        TelemetryCounters.Store(TelemetrySlotWorldCells, Globals.StepFrame.PointCount);

        if (liveLimit > snapCap)
        {
            TelemetryCounters.Add(TelemetrySlotSnapOverflowCells, liveLimit - snapCap);
        }

        const bool collisionFired = CollisionStateIn.Load(JobSlotPlateA) != NoCollisionPair;
        TelemetryCounters.Store(TelemetrySlotLastJobPlateA, CollisionStateIn.Load(JobSlotPlateA));
        TelemetryCounters.Store(TelemetrySlotLastJobPlateB, collisionFired ? CollisionStateIn.Load(JobSlotPlateB) : NoCollisionPair);
        TelemetryCounters.Store(TelemetrySlotLastJobSeededA, collisionFired ? CollisionStateIn.Load(ScratchSlotTerraneCountA) : 0u);
        TelemetryCounters.Store(TelemetrySlotLastJobSeededB, collisionFired ? CollisionStateIn.Load(ScratchSlotTerraneCountB) : 0u);
        TelemetryCounters.Store(TelemetrySlotLastJobSourceCells, collisionFired ? CollisionStateIn.Load(JobSlotSourceTerraneCount) : 0u);

        if (collisionFired)
        {
            TelemetryCounters.Add(TelemetrySlotCollisionsTriggered, 1u);
            TelemetryCounters.Add(TelemetrySlotTerraneCellsTransferred, CollisionStateIn.Load(ScratchSlotReceivedCount));
            TelemetryCounters.Add(TelemetrySlotInvI4TerraneClearedCells, CollisionStateIn.Load(JobSlotSourceTerraneCount));
            TelemetryCounters.Store(TelemetrySlotLastStepCollisionFired, 1u);
        }

        uint shardPartialTotal = 0u;

        for (uint plate = 0u; plate < Globals.StepFrame.PlateCount; ++plate)
        {
            shardPartialTotal += DiagKillStats.Load(plate * DiagCellLossWords + DiagLossShardAbsorbed);
        }

        TelemetryCounters.Store(TelemetrySlotInvI4ShardPartialCells, shardPartialTotal);
    }

    if (slot >= liveLimit || slot >= snapCap)
    {
        return;
    }

    const uint flattened = LoadLiveCell(slot);
    const uint cellAddress = PlateCellReadAddressFromFlat(flattened, Globals.StepFrame.PointCount);
    const CrustFlagBits flags = LoadCrustFlagsIn(cellAddress);
    const CrustStateData state = LoadCrustStateIn(cellAddress);
    StoreTelemetrySnap(slot, flags.IsContinental(), state.GetOrogenyType(),
                       CrustExcessElevationKm(flags, state, Globals.StepFrame.Time));
}

// Runs right after FrontDistanceAndUpliftCS: counts crust/provenance flips and uplift/erosion height changes.
[shader("compute")]
[numthreads(64, 1, 1)]
void TelemetryPostUpliftCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint slot = threadId.x;
    const uint liveLimit = LiveCellIn.Load(Globals.StepFrame.PlateCount);
    const uint snapCap = Globals.StepFrame.PointCount * 2u;

    if (slot >= liveLimit || slot >= snapCap)
    {
        return;
    }

    bool oldCont;
    int oldOrog;
    float oldRelief;
    LoadTelemetrySnap(slot, oldCont, oldOrog, oldRelief);

    const uint flattened = LoadLiveCell(slot);
    const uint cellAddress = PlateCellReadAddressFromFlat(flattened, Globals.StepFrame.PointCount);
    const CrustFlagBits flags = LoadCrustFlagsIn(cellAddress);
    const CrustStateData state = LoadCrustStateIn(cellAddress);
    const bool newCont = flags.IsContinental();
    const int newOrog = state.GetOrogenyType();
    const float newRelief = CrustExcessElevationKm(flags, state, Globals.StepFrame.Time);

    const bool oceanToCont = !oldCont && newCont;
    const bool volcanicToCont = !oldCont && (oldOrog == OrogenyVolcanic) && newCont;
    const bool volcanicOverwritten = !oldCont && (oldOrog == OrogenyVolcanic) && (newOrog != OrogenyVolcanic);

    uint addedMeters = 0u;
    uint erodedMeters = 0u;

    if (!oceanToCont)
    {
        const float delta = newRelief - oldRelief;
        addedMeters = uint(round(max(delta, 0.0f) * 1000.0f));
        erodedMeters = uint(round(max(-delta, 0.0f) * 1000.0f));
    }

    TelemetryWaveAdd(TelemetrySlotUpliftOceanToContFlips, oceanToCont ? 1u : 0u);
    TelemetryWaveAdd(TelemetrySlotUpliftVolcanicToContFlips, volcanicToCont ? 1u : 0u);
    TelemetryWaveAdd(TelemetrySlotUpliftVolcanicOverwritten, volcanicOverwritten ? 1u : 0u);
    TelemetryWaveAdd64(TelemetrySlotUpliftHeightAddedMetersLo, TelemetrySlotUpliftHeightAddedMetersHi, addedMeters);
    TelemetryWaveAdd64(TelemetrySlotUpliftLinearErosionMetersLo, TelemetrySlotUpliftLinearErosionMetersHi, erodedMeters);

    StoreTelemetrySnap(slot, newCont, newOrog, newRelief);
}

// Runs right after ApplyMantlePlumesCS: counts plume accretion flips, active volcanic cells, and edifice budget.
[shader("compute")]
[numthreads(64, 1, 1)]
void TelemetryPostPlumesCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint slot = threadId.x;
    const uint liveLimit = LiveCellIn.Load(Globals.StepFrame.PlateCount);
    const uint snapCap = Globals.StepFrame.PointCount * 2u;

    if (slot >= liveLimit || slot >= snapCap)
    {
        return;
    }

    bool oldCont;
    int oldOrog;
    float oldRelief;
    LoadTelemetrySnap(slot, oldCont, oldOrog, oldRelief);

    const uint flattened = LoadLiveCell(slot);
    const uint cellAddress = PlateCellReadAddressFromFlat(flattened, Globals.StepFrame.PointCount);
    const CrustFlagBits flags = LoadCrustFlagsIn(cellAddress);
    const CrustStateData state = LoadCrustStateIn(cellAddress);
    const bool newCont = flags.IsContinental();
    const int newOrog = state.GetOrogenyType();
    const float newRelief = CrustExcessElevationKm(flags, state, Globals.StepFrame.Time);

    const bool plumeAccreted = !oldCont && newCont;
    const float delta = newRelief - oldRelief;
    const uint addedMeters = uint(round(max(delta, 0.0f) * 1000.0f));
    const uint erodedMeters = uint(round(max(-delta, 0.0f) * 1000.0f));
    const bool activeVolcanic = (newOrog == OrogenyVolcanic) && (delta > 1.0e-5f);

    TelemetryWaveAdd(TelemetrySlotPlumeOceanToContFlips, plumeAccreted ? 1u : 0u);
    TelemetryWaveAdd(TelemetrySlotPlumeVolcanicCellsActive, activeVolcanic ? 1u : 0u);
    TelemetryWaveAdd64(TelemetrySlotPlumeHeightAddedMetersLo, TelemetrySlotPlumeHeightAddedMetersHi, addedMeters);
    TelemetryWaveAdd64(TelemetrySlotPlumeOceanicErosionMetersLo, TelemetrySlotPlumeOceanicErosionMetersHi, erodedMeters);

    StoreTelemetrySnap(slot, newCont, newOrog, newRelief);
}

// Runs right after ApplyErosionCS: counts order-independent erosion height budgets and newly born ocean cells.
[shader("compute")]
[numthreads(64, 1, 1)]
void TelemetryPostErosionCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint slot = threadId.x;
    const uint liveLimit = LiveCellIn.Load(Globals.StepFrame.PlateCount);
    const uint snapCap = Globals.StepFrame.PointCount * 2u;

    if (slot >= liveLimit || slot >= snapCap)
    {
        return;
    }

    bool oldCont;
    int oldOrog;
    float oldRelief;
    LoadTelemetrySnap(slot, oldCont, oldOrog, oldRelief);

    const uint flattened = LoadLiveCell(slot);
    const uint cellAddress = PlateCellReadAddressFromFlat(flattened, Globals.StepFrame.PointCount);
    const CrustFlagBits flags = LoadCrustFlagsIn(cellAddress);
    const CrustStateData state = LoadCrustStateIn(cellAddress);
    const bool isContinental = flags.IsContinental();
    const float timeMy = Globals.StepFrame.Time;
    const float relief = CrustExcessElevationKm(flags, state, timeMy);

    const float delta = relief - oldRelief;
    const uint addedMeters = uint(round(max(delta, 0.0f) * 1000.0f));
    const uint removedMeters = uint(round(max(-delta, 0.0f) * 1000.0f));

    const float preElevKm = BaseCrustElevationKm(isContinental, state.GetBirth(), timeMy) + oldRelief;
    const bool collapseHit = (preElevKm > Globals.PlanetConfig.CollapseElevationKm) && (delta < -1.0e-5f);
    const bool oceanBornNow = !isContinental && (abs(state.GetBirth() - timeMy) <= 1.0e-3f);

    TelemetryWaveAdd(TelemetrySlotOceanCellsBorn, oceanBornNow ? 1u : 0u);
    TelemetryWaveAdd64(TelemetrySlotErosionDiffusionAddedMetersLo, TelemetrySlotErosionDiffusionAddedMetersHi, addedMeters);
    TelemetryWaveAdd64(TelemetrySlotErosionRemovedMetersLo, TelemetrySlotErosionRemovedMetersHi, removedMeters);
    TelemetryWaveAdd(TelemetrySlotCollapseCellsActive, collapseHit ? 1u : 0u);
}

// Runs right after RefreshOwnersAfterRiftCS and before MovePlatesAndClearCountersCS:
// records rift outcome, per-plate cell/continental counts, and world-surface sphere totals
// through OwnersIn so LandFraction, ocean age, and relief quantiles match DumpHealpixStateCS 1:1.
[shader("compute")]
[numthreads(64, 1, 1)]
void TelemetryPostRiftCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint point = threadId.x;
    const uint pointCount = Globals.StepFrame.PointCount;
    const uint plateCount = Globals.StepFrame.PlateCount;

    if (point < 32u)
    {
        const uint rowBase = point * PlateStatVecRowStride;
        const uint cellCount = (point < plateCount) ? uint(max(PlateStatsVecIn.Load(rowBase + PlateStatVecRowPosLow).w, 0)) : 0u;
        const uint contCount = (point < plateCount) ? uint(PlateStatsVecIn.Load(rowBase + PlateStatVecRowPosHigh).w) : 0u;
        TelemetryCounters.Store(TelemetrySlotPlateCellCountBase + point, cellCount);
        TelemetryCounters.Store(TelemetrySlotPlateContCountBase + point, contCount);
    }

    if (point == 0u)
    {
        const uint outcome = RiftJobIn.Load(RiftJobOutcome);
        TelemetryCounters.Store(TelemetrySlotLastStepRiftOutcome, outcome);

        if (outcome == RiftOutcomeCompleted)
        {
            TelemetryCounters.Add(TelemetrySlotRiftsCompleted, 1u);
        }
        else if (outcome == RiftOutcomeNoFreeSlot)
        {
            TelemetryCounters.Add(TelemetrySlotRiftsBlockedNoFreeSlot, 1u);
        }
        else if (outcome == RiftOutcomeNotWarm)
        {
            TelemetryCounters.Add(TelemetrySlotRiftsBlockedNotWarm, 1u);
        }
        else if (outcome == RiftOutcomeTooSmall)
        {
            TelemetryCounters.Add(TelemetrySlotRiftsBlockedTooSmall, 1u);
        }
        else if (outcome == RiftOutcomePickFailed)
        {
            TelemetryCounters.Add(TelemetrySlotRiftsBlockedPickFailed, 1u);
        }
    }

    if (point >= pointCount)
    {
        return;
    }

    const uint frontType = LoadFrontStateIn(point).GetSubduction();
    const uint overlapSubduction = (frontType == FrontTypeSubductionOverlap) ? 1u : 0u;
    const uint isSubductionFront = (frontType == FrontTypeSubductionOverlap || frontType == FrontTypeSubductionBorder) ? 1u : 0u;
    const uint isCollisionFront = (frontType == FrontTypeCollision) ? 1u : 0u;

    TelemetryWaveAdd(TelemetrySlotSubductionOverlapPoints, overlapSubduction);
    TelemetryWaveAdd(TelemetrySlotSubductionFrontCells, isSubductionFront);
    TelemetryWaveAdd(TelemetrySlotCollisionFrontCells, isCollisionFront);

    const OwnersData owners = LoadOwnersIn(point);
    const int plate = owners.GetBestPlate();
    const int cell = owners.GetBestCell();

    bool isContinental = false;
    int orogenyType = 0;
    float relief = 0.0f;
    float oceanAgeMy = 0.0f;
    float elevKm = -6.0f;
    bool owned = false;

    if (plate >= 0 && cell >= 0)
    {
        owned = true;
        const uint flat = PlateCellReadAddress(uint(plate), uint(cell), pointCount);
        const CrustFlagBits flags = LoadCrustFlagsIn(flat);
        const CrustStateData state = LoadCrustStateIn(flat);
        isContinental = flags.IsContinental();
        orogenyType = state.GetOrogenyType();
        const float timeMy = Globals.StepFrame.Time;
        relief = CrustExcessElevationKm(flags, state, timeMy);
        const float3 worldPoint = HealpixPixToVec(point, Globals.StepFrame.HealpixOrder);
        const float swellKm = EvaluatePlumeSwellKm(worldPoint, timeMy);
        elevKm = TectonicCellElevationKm(flags, state, timeMy) + swellKm;

        if (!isContinental)
        {
            oceanAgeMy = max(timeMy - state.GetBirth(), 0.0f);
        }
    }

    const bool youngOcean = owned && !isContinental && (oceanAgeMy < 5.0f);
    const uint oceanAgeTenths = (owned && !isContinental) ? uint(round(oceanAgeMy * 10.0f)) : 0u;
    const bool landBelow05 = owned && isContinental && (elevKm <= 0.55f);
    const bool landAbove5 = owned && isContinental && (elevKm > 5.0f);

    TelemetryWaveAdd(TelemetrySlotContinentalCells, (owned && isContinental) ? 1u : 0u);
    TelemetryWaveAdd(TelemetrySlotOceanicCells, (owned && !isContinental) ? 1u : 0u);
    TelemetryWaveAdd(TelemetrySlotVolcanicOceanicCells, (owned && !isContinental && orogenyType == OrogenyVolcanic && relief > 0.05f) ? 1u : 0u);
    TelemetryWaveAdd(TelemetrySlotAndeanCells, (owned && orogenyType == OrogenyAndean) ? 1u : 0u);
    TelemetryWaveAdd(TelemetrySlotHimalayanCells, (owned && orogenyType == OrogenyHimalayan) ? 1u : 0u);
    TelemetryWaveAdd(TelemetrySlotIslandArcCells, (owned && orogenyType == OrogenyIslandArc) ? 1u : 0u);
    TelemetryWaveAdd(TelemetrySlotYoungOceanCellsUnder5My, youngOcean ? 1u : 0u);
    TelemetryWaveAdd64(TelemetrySlotOceanAgeSumTenthsMy, TelemetrySlotOceanAgeSumTenthsMyHi, oceanAgeTenths);
    TelemetryWaveAdd(TelemetrySlotLandBelow05KmCells, landBelow05 ? 1u : 0u);
    TelemetryWaveAdd(TelemetrySlotLandAbove5KmCells, landAbove5 ? 1u : 0u);

    const uint reliefMm = (owned && isContinental) ? uint(round(max(relief, 0.0f) * 1000.0f)) : 0u;
    if (SUBGROUP_CAP >= 1u)
    {
        const uint waveMaxMm = WaveActiveMax(reliefMm);

        if (WaveIsFirstLane() && waveMaxMm != 0u)
        {
            TelemetryCounters.Max(TelemetrySlotReliefMaxMm, waveMaxMm);
        }
    }
    else if (reliefMm != 0u)
    {
        TelemetryCounters.Max(TelemetrySlotReliefMaxMm, reliefMm);
    }

    const uint histBin = min(uint(max(relief, 0.0f) * 2.0f), 15u);

    [unroll]
    for (uint bin = 0u; bin < 16u; ++bin)
    {
        TelemetryWaveAdd(TelemetrySlotReliefHistBase + bin, (owned && isContinental && histBin == bin) ? 1u : 0u);
    }
}

// Runs right after TelemetryPostRiftCS: sizes the sparse tile pool. One thread for each (plate, 16x16 tile) scans
// its 256 cells and counts the occupied 4x4, 8x8 and 16x16 tiles (a tile is occupied when one or more of its cells
// is alive), and the tiles that were empty at the step before. Reads the sim state only.
[shader("compute")]
[numthreads(64, 1, 1)]
void TelemetryTileOccupancyCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint tile = threadId.x;
    const uint pointCount = Globals.StepFrame.PointCount;
    const uint tilesPerPlate = pointCount / TelemetryTileCells16;
    const uint tileCount = Globals.StepFrame.PlateCount * tilesPerPlate;

    if (tile >= tileCount)
    {
        return;
    }

    const uint plate = tile / tilesPerPlate;
    const uint firstCell = (tile % tilesPerPlate) * TelemetryTileCells16;

    // bits 0..15: 4x4 tiles, bits 16..19: 8x8 tiles, bit 20: the 16x16 tile
    uint mask4 = 0u;

    for (uint sub = 0u; sub < 16u; ++sub)
    {
        const uint subFirstCell = firstCell + sub * TelemetryTileCells4;

        for (uint cellInSub = 0u; cellInSub < TelemetryTileCells4; ++cellInSub)
        {
            const uint flat = PlateCellReadAddress(plate, subFirstCell + cellInSub, pointCount);

            if (LoadCrustFlagsIn(flat).IsAlive())
            {
                mask4 |= 1u << sub;
                break;
            }
        }
    }

    uint mask8 = 0u;

    for (uint quad = 0u; quad < 4u; ++quad)
    {
        if (((mask4 >> (quad * 4u)) & 15u) != 0u)
        {
            mask8 |= 1u << quad;
        }
    }

    const uint mask16 = (mask4 != 0u) ? 1u : 0u;
    const uint packed = mask4 | (mask8 << 16u) | (mask16 << 20u);

    const uint previous = TelemetryTilePrev.Load(tile);
    TelemetryTilePrev.Store(tile, packed);

    // At the first step every occupied tile is new, which is not an allocation of the run.
    const bool firstStep = TelemetryCounters.Load(TelemetrySlotStepsObserved) <= 1u;
    const uint fresh = firstStep ? 0u : (packed & ~previous);

    TelemetryWaveAdd(TelemetrySlotTileLatestBase + 0u, countbits(mask4));
    TelemetryWaveAdd(TelemetrySlotTileLatestBase + 1u, countbits(mask8));
    TelemetryWaveAdd(TelemetrySlotTileLatestBase + 2u, mask16);
    TelemetryWaveAdd(TelemetrySlotTileLatestBase + 3u, countbits(fresh & 0xFFFFu));
    TelemetryWaveAdd(TelemetrySlotTileLatestBase + 4u, countbits((fresh >> 16u) & 15u));
    TelemetryWaveAdd(TelemetrySlotTileLatestBase + 5u, (fresh >> 20u) & 1u);
}

// The snapshot word of one pool cell: thickness in meters, and the continental bit. 0 for a dead cell.
internal uint TelemetryVolumeWord(uint poolCell)
{
    const CrustFlagBits flags = LoadCrustFlagsIn(poolCell);

    if (!flags.IsAlive())
    {
        return 0u;
    }

    const float thicknessKm = LoadCrustStateIn(poolCell).GetThickness();
    const uint meters = min(uint(round(max(thicknessKm, 0.0f) * 1000.0f)), ~TelemetryVolumeContinentalBit);
    return meters | (flags.IsContinental() ? TelemetryVolumeContinentalBit : 0u);
}

// Runs once at init, after the crust upload and the counter clear: the first snapshot, so the ledger starts at the
// initial crust, and the initial totals.
[shader("compute")]
[numthreads(64, 1, 1)]
void TelemetryVolumeSeedCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint poolCell = threadId.x;

    // Threads past the pool take part with zeros, so that the wave sums see every lane
    const bool inPool = poolCell < (Globals.StepFrame.PoolTiles << TileCellShift);
    const uint word = inPool ? TelemetryVolumeWord(poolCell) : 0u;
    const uint meters = word & ~TelemetryVolumeContinentalBit;
    const bool cont = (word & TelemetryVolumeContinentalBit) != 0u;

    TelemetryWaveAdd64(TelemetrySlotVolumeOceanInitialLo, TelemetrySlotVolumeOceanInitialHi, cont ? 0u : meters);
    TelemetryWaveAdd64(TelemetrySlotVolumeContInitialLo, TelemetrySlotVolumeContInitialHi, cont ? meters : 0u);

    if (inPool)
    {
        TelemetryVolumeSnap.Store(poolCell, word);
    }
}

// One cut of the volume ledger, after a group of passes that write crust. One thread per pool cell. A cell that keeps
// its crust type adds its thickness change to added or removed. A cell that changes type (or is born or killed)
// removes its old thickness from the old type and adds its new thickness to the new type. Line 0 sets the totals to
// zero; the cut with addTotals = 1 sums them. Reads the sim state only.
[shader("compute")]
[numthreads(64, 1, 1)]
void TelemetryVolumeCutCS(uint3 threadId : SV_DispatchThreadID, uniform uint lineIndex, uniform uint addTotals)
{
    const uint poolCell = threadId.x;

    if (poolCell == 0u && lineIndex == 0u)
    {
        TelemetryCounters.Store(TelemetrySlotVolumeOceanTotalLo, 0u);
        TelemetryCounters.Store(TelemetrySlotVolumeOceanTotalHi, 0u);
        TelemetryCounters.Store(TelemetrySlotVolumeContTotalLo, 0u);
        TelemetryCounters.Store(TelemetrySlotVolumeContTotalHi, 0u);
    }

    // Threads past the pool take part with zeros, so that the wave sums see every lane
    const bool inPool = poolCell < (Globals.StepFrame.PoolTiles << TileCellShift);
    const uint newWord = inPool ? TelemetryVolumeWord(poolCell) : 0u;
    const uint oldWord = inPool ? TelemetryVolumeSnap.Load(poolCell) : 0u;

    const uint newMeters = newWord & ~TelemetryVolumeContinentalBit;
    const uint oldMeters = oldWord & ~TelemetryVolumeContinentalBit;
    const bool newCont = (newWord & TelemetryVolumeContinentalBit) != 0u;
    const bool oldCont = (oldWord & TelemetryVolumeContinentalBit) != 0u;

    uint oceanAdded = 0u;
    uint oceanRemoved = 0u;
    uint contAdded = 0u;
    uint contRemoved = 0u;

    // A dead side has 0 meters and takes the type of the live side
    const bool sameType = (newCont == oldCont) || (newMeters == 0u) || (oldMeters == 0u);

    if (sameType)
    {
        const bool cont = (newMeters != 0u) ? newCont : oldCont;
        const uint added = (newMeters > oldMeters) ? (newMeters - oldMeters) : 0u;
        const uint removed = (oldMeters > newMeters) ? (oldMeters - newMeters) : 0u;
        oceanAdded = cont ? 0u : added;
        oceanRemoved = cont ? 0u : removed;
        contAdded = cont ? added : 0u;
        contRemoved = cont ? removed : 0u;
    }
    else
    {
        oceanAdded = newCont ? 0u : newMeters;
        contAdded = newCont ? newMeters : 0u;
        oceanRemoved = oldCont ? 0u : oldMeters;
        contRemoved = oldCont ? oldMeters : 0u;
    }

    const uint line = min(lineIndex, TelemetryVolumeLineCount - 1u);
    const uint lineBase = TelemetrySlotVolumeLineBase + line * TelemetryVolumeWordsPerLine;
    TelemetryWaveAdd64(lineBase + 0u, lineBase + 1u, oceanAdded);
    TelemetryWaveAdd64(lineBase + 2u, lineBase + 3u, oceanRemoved);
    TelemetryWaveAdd64(lineBase + 4u, lineBase + 5u, contAdded);
    TelemetryWaveAdd64(lineBase + 6u, lineBase + 7u, contRemoved);

    const bool oldContAlive = (oldMeters != 0u) && oldCont;
    const bool newContAlive = (newMeters != 0u) && newCont;
    const uint contCellGained = (!oldContAlive && newContAlive) ? 1u : 0u;
    const uint contCellLost = (oldContAlive && !newContAlive) ? 1u : 0u;
    const uint contCellBase = TelemetrySlotVolumeContCellsBase + line * 2u;
    TelemetryWaveAdd(contCellBase + 0u, contCellGained);
    TelemetryWaveAdd(contCellBase + 1u, contCellLost);

    if (addTotals != 0u)
    {
        TelemetryWaveAdd64(TelemetrySlotVolumeOceanTotalLo, TelemetrySlotVolumeOceanTotalHi, newCont ? 0u : newMeters);
        TelemetryWaveAdd64(TelemetrySlotVolumeContTotalLo, TelemetrySlotVolumeContTotalHi, newCont ? newMeters : 0u);
    }

    if (inPool && newWord != oldWord)
    {
        TelemetryVolumeSnap.Store(poolCell, newWord);
    }
}

// On-demand native 1D equal-area HEALPix state packer (24 bytes per world cell, nested order, full f32 precision).
// Layout per cell (6 uint words):
//   word0 = owner_plate(u8, 255=none) | flags(u8)<<8 | orogeny_type(u8)<<16 | front_type(u8)<<24
//   word1 = asuint(elevation_km)   (base + relief + swell; matches mode 8 raw without shaping noise)
//   word2 = asuint(thickness_km)   (crustal thickness T in km)
//   word3 = asuint(swell_km)
//   word4 = asuint(crust_age_my)   (time - birth, always crust age for both ocean and continent)
//   word5 = asuint(orogeny_age_my) (time - orogeny_time, always time since last orogeny)
[shader("compute")]
[numthreads(64, 1, 1)]
void DumpHealpixStateCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint point = threadId.x;

    if (point >= Globals.StepFrame.PointCount)
    {
        return;
    }

    const OwnersData owners = LoadOwnersIn(point);
    const int plate = owners.GetBestPlate();
    const int cell = owners.GetBestCell();
    const uint frontType = LoadFrontStateIn(point).GetSubduction();

    uint plateByte = 0xffu;
    uint flagByte = 0u;
    uint orogenyByte = 0u;
    float elevKm = -6.0f;
    float reliefKm = 0.0f;
    float swellKm = 0.0f;
    float crustAgeMy = 0.0f;
    float orogenyAgeMy = 0.0f;

    if (plate >= 0 && cell >= 0)
    {
        plateByte = uint(plate) & 0xffu;
        const uint flat = PlateCellReadAddress(uint(plate), uint(cell), Globals.StepFrame.PointCount);
        const CrustFlagBits flags = LoadCrustFlagsIn(flat);
        const CrustStateData state = LoadCrustStateIn(flat);

        flagByte = flags.Bits & 0x3u;
        orogenyByte = uint(clamp(state.GetOrogenyType(), 0, 255)) & 0xffu;
        reliefKm = state.GetThickness();
        crustAgeMy = max(RenderMapConstants.Time - state.GetBirth(), 0.0f);
        orogenyAgeMy = max(RenderMapConstants.Time - state.GetOrogenyTime(), 0.0f);

        const float3 worldPoint = HealpixPixToVec(point, Globals.StepFrame.HealpixOrder);
        swellKm = EvaluatePlumeSwellKm(worldPoint, RenderMapConstants.Time);
        elevKm = TectonicCellElevationKm(flags, state, RenderMapConstants.Time) + swellKm;
    }

    const uint word0 = plateByte | (flagByte << 8u) | (orogenyByte << 16u) | ((frontType & 0xffu) << 24u);
    const uint base = point * 6u;
    HealpixStateDump.Store(base + 0u, word0);
    HealpixStateDump.Store(base + 1u, asuint(elevKm));
    HealpixStateDump.Store(base + 2u, asuint(reliefKm));
    HealpixStateDump.Store(base + 3u, asuint(swellKm));
    HealpixStateDump.Store(base + 4u, asuint(crustAgeMy));
    HealpixStateDump.Store(base + 5u, asuint(orogenyAgeMy));
}

// Copies the edge chain header of this step (EdgeChainDecideCS) into the telemetry counters. One thread.
[shader("compute")]
[numthreads(64, 1, 1)]
void TelemetryEdgeChainsCS(uint3 threadId : SV_DispatchThreadID)
{
    if (threadId.x != 0u)
    {
        return;
    }

    TelemetryCounters.Store(TelemetrySlotChainsListed, EdgeChainScratch.Load(ChainScratchListed));
    TelemetryCounters.Store(TelemetrySlotChainsSlotted, EdgeChainScratch.Load(ChainScratchSlotted));
    TelemetryCounters.Store(TelemetrySlotChainRootOverflow, EdgeChainScratch.Load(ChainScratchRootOverflow));
    TelemetryCounters.Add(TelemetrySlotChainSlotOverflow, EdgeChainScratch.Load(ChainScratchSlotOverflow));
    TelemetryCounters.Add(TelemetrySlotChainBirths, EdgeChainScratch.Load(ChainScratchBirths));
    TelemetryCounters.Add(TelemetrySlotChainDeaths, EdgeChainScratch.Load(ChainScratchDeaths));
    TelemetryCounters.Add(TelemetrySlotChainSplits, EdgeChainScratch.Load(ChainScratchSplits));
    TelemetryCounters.Add(TelemetrySlotChainKindChanges, EdgeChainScratch.Load(ChainScratchKindChanges));
}

// Runs right after ClassifyGapsCS and before FillSpreadingGapsCS (telemetry only):
// checks invariant I1 (new ocean crust born only where local relative plate motion opens)
// and counts ClassifyGap fallbacks on closing and transform boundaries.
[shader("compute")]
[numthreads(64, 1, 1)]
void TelemetryPostClassifyGapsCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint point = threadId.x;
    const bool inRange = point < Globals.StepFrame.PointCount;
    const bool isGap = inRange && (LoadOwnersIn(point).GetBestPlate() == -1);

    uint newOceanTotal = 0u;
    uint nonOpeningNewOcean = 0u;
    uint closingFallback = 0u;
    uint transformFallback = 0u;
    uint closingCopy = 0u;
    uint keepExisting = 0u;

    if (isGap)
    {
        const int source = GapSourceIn.Load(point);
        const bool isNewOcean = (uint(source) & GapEncodedTagMask) == GapEncodedNewCrustTag;
        const bool isKeep = (uint(source) & GapEncodedTagMask) == GapEncodedKeepTag;
        const bool isCopy = !isNewOcean && !isKeep;
        const uint motion = uint(BoundaryClassIn.Load(point)) & k_BoundaryClassMask;

        if (isKeep)
        {
            keepExisting = 1u;
        }
        else if (isCopy)
        {
            if (motion == k_BoundaryClosing)
            {
                closingCopy = 1u;
            }
        }
        else if (isNewOcean)
        {
            newOceanTotal = 1u;

            if (motion == k_BoundaryClosing)
            {
                closingFallback = 1u;
            }
            else if (motion == k_BoundaryTransform)
            {
                transformFallback = 1u;
            }

            const uint chosenPlate = uint(source) & 31u;
            const uint order = Globals.StepFrame.HealpixOrder;
            const float3 worldPos = HealpixPixToVec(point, order);
            uint baseFace;
            int faceX;
            int faceY;
            HealpixDecode(point, order, baseFace, faceX, faceY);

            int otherPlates[k_MaxBoundaryOtherPlates] = { -1, -1, -1 };
            float3 towardOther[k_MaxBoundaryOtherPlates] = {
                float3(0.0f, 0.0f, 0.0f),
                float3(0.0f, 0.0f, 0.0f),
                float3(0.0f, 0.0f, 0.0f)
            };
            uint otherPlateCount = 0u;

            for (uint direction = 0u; direction < 8u; ++direction)
            {
                const int neighbor = HealpixNeighbor(baseFace, faceX, faceY, k_NeighborDeltaX[direction],
                                                     k_NeighborDeltaY[direction], order);
                if (neighbor < 0)
                {
                    continue;
                }

                const int nbPlate = LoadOwnersIn(uint(neighbor)).GetBestPlate();
                if (nbPlate < 0 || nbPlate == int(chosenPlate))
                {
                    continue;
                }

                uint slot = otherPlateCount;

                [unroll]
                for (uint k = 0u; k < k_MaxBoundaryOtherPlates; ++k)
                {
                    if (k < otherPlateCount && otherPlates[k] == nbPlate)
                    {
                        slot = k;
                        break;
                    }
                }

                if (slot == otherPlateCount)
                {
                    if (otherPlateCount >= k_MaxBoundaryOtherPlates)
                    {
                        continue;
                    }

                    otherPlates[otherPlateCount] = nbPlate;
                    otherPlateCount += 1u;
                }

                const float3 offset = HealpixPixToVec(uint(neighbor), order) - worldPos;
                const float offsetLen = length(offset);

                if (offsetLen > 1.0e-6f)
                {
                    towardOther[slot] += offset / offsetLen;
                }
            }

            if (otherPlateCount > 0u)
            {
                const float4 poleChosen = LoadPoleRates(chosenPlate);
                const float3 velChosen = cross(poleChosen.xyz * poleChosen.w, worldPos) * Globals.PlanetConfig.PlanetRadiusKm;
                bool hasValidNormal = false;
                float maxOpeningSpeed = -1.0e9f;

                for (uint k = 0u; k < otherPlateCount; ++k)
                {
                    const float3 tangent = towardOther[k] - dot(towardOther[k], worldPos) * worldPos;
                    const float tangentLen = length(tangent);

                    if (tangentLen < 1.0e-6f)
                    {
                        continue;
                    }

                    const float3 normal = tangent / tangentLen;
                    const float4 poleOther = LoadPoleRates(uint(otherPlates[k]));
                    const float3 velOther = cross(poleOther.xyz * poleOther.w, worldPos) * Globals.PlanetConfig.PlanetRadiusKm;
                    const float openingSpeed = dot(velOther - velChosen, normal);
                    maxOpeningSpeed = max(maxOpeningSpeed, openingSpeed);
                    hasValidNormal = true;
                }

                if (hasValidNormal && maxOpeningSpeed <= 0.0f)
                {
                    nonOpeningNewOcean = 1u;
                }
            }
        }
    }

    TelemetryWaveAdd(TelemetrySlotInvI1NewOceanTotal, newOceanTotal);
    TelemetryWaveAdd(TelemetrySlotInvI1NonOpeningNewOcean, nonOpeningNewOcean);
    TelemetryWaveAdd(TelemetrySlotInvI1ClosingFallback, closingFallback);
    TelemetryWaveAdd(TelemetrySlotInvI1TransformFallback, transformFallback);
    TelemetryWaveAdd(TelemetrySlotInvI1ClosingCopy, closingCopy);
    TelemetryWaveAdd(TelemetrySlotInvI1KeepExisting, keepExisting);
}
