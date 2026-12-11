implementing PlanetLab;
import LodestoneAttributes;
import LodestoneShims;
// We try to use byte-sized flags when possible primarily to reduce bandwidth, but
// it needs int8 atomic support so has to be gated
[ls_axis_boolean][ls_axis_kind("Capability")]
extern static const bool CRUST_FLAG_BYTES = true;

// Ascending subgroup capability level:
//   0 = pure groupshared fallback (zero subgroup ops in SPIR-V; WebGPU baseline)
//   1 = baseline Vulkan 1.1+ / WebGPU subgroups shared subset
// Extended to 2 (quad/clustered) and 3 (VK_EXT_shader_subgroup_partitioned) when P2 micro-opts land.
[ls_axis_values("0, 1")][ls_axis_kind("Capability")]
extern static const uint SUBGROUP_CAP = 1u;

extern struct Floats : IReadWriteBuffer<float>;
extern struct FloatsIn : IReadBuffer<float>;
extern struct Ints : IReadWriteBuffer<int>;
extern struct IntsIn : IReadBuffer<int>;
extern struct Words : IReadWriteBuffer<uint>;
extern struct WordsIn : IReadBuffer<uint>;
extern struct FlagBytes : IReadWriteBuffer<uint8_t>;
extern struct FlagBytesIn : IReadBuffer<uint8_t>;
extern struct Counters : IAtomicBuffer<uint>;
// signed counters used during TorqueSum
extern struct SignedCounters : IAtomicBuffer<int>;
extern struct Points : IReadWriteBuffer<float4>;
extern struct PointsIn : IReadBuffer<float4>;
extern struct IntPoints : IReadWriteBuffer<int4>;
extern struct IntPointsIn : IReadBuffer<int4>;
// only two passes use this, and they can get by with just two packed points
extern struct CellPoints : IReadWriteBuffer<int2>;
// two packed words per element (Owners: best, second; see PackOwner in Types.slang)
extern struct WordPairs : IReadWriteBuffer<uint2>;
extern struct WordPairsIn : IReadBuffer<uint2>;
extern struct WordQuadsIn : IReadBuffer<uint4>;

// =============================================================================
// 0. Global Uniforms (ParameterBlock -> Set 1; per-pass storage buffers -> Set 0)
// =============================================================================

struct StepFrameParams
{
    uint PointCount;
    uint PlateCount;
    float TimeStepMy;
    uint HealpixOrder;

    uint PoolTiles;
    uint InitialUsedTiles;
    float Time;
    uint RiftEnabled;
};

struct PlanetConfigParams
{
    // Uplift, erosion, and accretion shaping
    float BaseUplift;
    float ContinentErosion;
    float AccretionRelief;
    float AccretionStartRelief;

    float ContinentalReachKm;
    float IslandArcReachKm;
    float ArcDistanceKm;
    float CollisionReachKm;

    float CollisionUpliftScale;
    float SlabDipAgeWeight;
    float SlabDipSpeedWeight;
    float TrenchDepthKm;

    float CoastalWarpAmplitude;
    float CoastalDetailKm;
    float AtollLagoonStrength;
    float NoiseFrequency;

    uint Flags;
    uint NoiseSeed;
    float AtollLandBias;
    float OceanErosion;

    float ErosionDiffusivity;
    float CollapseElevationKm;
    float CollapseTimeMy;
    float ActiveUplift;

    // Ocean floor age-depth curve and sediment
    float OceanRidgeDepthKm;
    float OceanSubsidenceKm;
    float OceanMaxDepthKm;
    float OceanPlateModelAgeMy;

    float OceanPlateDepthKm;
    float OceanPlateRelaxKm;
    float OceanPlateRelaxPerMy;
    float OceanSedimentMaxKm;

    float OceanSedimentTimeMy;
    float SubductionInitAgeMy;
    float PlanetRadiusKm;
    float MaximumPlateSpeed;

    float4 ProfileLut[4];

    // Airy isostasy densities (kg/m^3) and reference thicknesses (km)
    float MantleDensity;
    float ContinentalDensity;
    float OceanicDensity;
    float WaterDensity;

    float SedimentDensity;
    float ContinentalSeaLevelThicknessKm;
    float CratonThicknessKm;
    float OceanicRefThicknessKm;

    float MinCrustThicknessKm;
    float MaxCrustThicknessKm;
    float MaxOceanicCrustThicknessKm;
    float MantleVigor;

    // Torque balance and plate dynamics
    float BasalDragAreaExponent;
    float DragReferenceAreaFraction;
    float MinDragAreaFraction;
    float MinPlateSpeedKmPerMy;

    float CollisionBrakingStrength;
    float SubductionBorderPullWeight;
    float KeelDragScale;
    float MinTrenchSpeedKmPerMy;

    float RidgePushRatio;
    float PlateThickeningAgeMy;
    float SlabSinkTimeMy;
    float SlabFullLengthKm;

    float TrenchAnchorStrength;
    float SubductionGuardAgeMy;
    float TrenchElevation;
    float PeakElevation;

    // Boundary classification and torque timescales
    float ConvergentBoundarySpeedThreshold;
    float DivergentBoundarySpeedThreshold;
    float TransformDeadBandSin;
    float TransformKeepSin;

    float SpreadingKeepSin;
    float PlateDragTime;
    float SlabPullSpeedLegacy;
    float SlabFullAgeMy;

    // Rift push speeds and timing
    float RiftSlowSpeed;
    float RiftFastSpeed;
    float RiftSlowTime;
    float RiftPushTime;

    // Continental collision, surge, and terrane docking
    float TerranePenetrationKm;
    float CollisionDistanceKm;
    float CollisionCoefficient;
    float SurgeLimitKm;

    float SurgeRadiusLimitKm;
    float CollisionAreaKept;
    float HimalayanSurgeThresholdKm;
    float MinEscapeSearchRadiusKm;

    uint MinCollisionCells;
    uint MinDockPolarityVotes;
    uint DockMaxTerraneDivisor;
    uint DockCooldownSteps;

    // Plate rifting and passive-margin collapse
    float RiftIncubationTimeMy;
    float RiftWaitMy;
    float RiftMinimumArea;
    float RiftMinContinentalArea;

    float RiftPlateStressArea;
    float RiftWarp;
    float SupercontinentArea;
    float RiftMaxWarmRate;

    float PassiveCollapseMinOceanFrac;
    float PassiveCollapseMinTotalOceanFrac;
    float PassiveCollapseMinContFrac;
    float PassiveCollapseMinCoherence;

    float PassiveCollapseConeCos;
    float PassiveCollapseSpeedKmPerMy;
    float PassiveCollapsePushOffsetMy;
    uint RiftPickAttempts;

    int PassiveCollapseMinCoastEdges;
    uint PassiveCollapseMinFreeSlots;
    uint ShardCadenceSteps;
    uint ConfigPad0;

    // Atlas view elevation ramp and shading exaggeration
    float AtlasLowestKm;
    float AtlasHighestKm;
    float AtlasLandExaggeration;
    float AtlasSeaExaggeration;

    // Edge chains (EdgeChains.slang): kind hysteresis, opening dead band, and minimum chain/hinge lengths in km
    float ChainKindHoldMy;
    float ChainDeadbandKmPerMy;
    float ChainMinLengthKm;
    float ChainHingeMinLengthKm;

    // Track M1a global QP solver and yielding sutures (0 = legacy decoupled brakes, 1 = global QP + nose blunting)
    uint QpSolverEnabled;
    float TrenchRollbackKmPerMy;
    float SutureYieldRatio;
    float PlateauTargetKm;
};

struct PlanetGlobals
{
    ConstantBuffer<PlanetConfigParams> PlanetConfig;
    ConstantBuffer<StepFrameParams> StepFrame;
};

ParameterBlock<PlanetGlobals> Globals;

// =============================================================================
// 1. Sparse Tile Pool & Crust Storage
// =============================================================================

// One 8x8 tile is 64 cells in nested HEALPix order.
internal static const uint TileCellShift = 6u;
internal static const uint TileCells = 64u;
internal static const uint TileCellMask = TileCells - 1u;
internal static const uint NoTile = 0xFFFFFFFFu;
internal static const uint NoCell = 0xFFFFFFFFu;

// TileAllocator words: [0..3] header, [4..4+PoolTiles) free stack, [4+PoolTiles..4+2*PoolTiles) returned list.
internal static const uint TileSlotTop = 0u;
internal static const uint TileSlotOverflow = 1u;
internal static const uint TileSlotReturned = 2u;
internal static const uint TileFreeBase = 4u;

// Alive and continental bits per pool cell: bit 0 = alive, bit 1 = continental (PoolTiles * 64 elements).
FlagBytes CrustFlags;
[ls_resource_tags("SameAs:CrustFlags")]
FlagBytesIn CrustFlagsIn;
[ls_resource_tags("SameAs:CrustFlags")]
WordsIn CrustFlagsPackedIn;

Words CrustFlagsWords;
[ls_resource_tags("SameAs:CrustFlagsWords")]
WordsIn CrustFlagsWordsIn;

// Per pool cell: .x = thickness (km), .y = birth (My), .z = orogenyTime (My), .w = asfloat(orogenyType) (PoolTiles * 64 float4s).
Points CrustState;
[ls_resource_tags("SameAs:CrustState")]
PointsIn CrustStateIn;

// One word per (plate, 8x8 tile): pool tile index, or NoTile if unmapped (PlateCount * PointCount / 64 uints).
Counters TilePageTable;
[ls_resource_tags("SameAs:TilePageTable")]
WordsIn TilePageTableIn;

// Tile pool allocator header + free stack + returned tiles list (4 + 2 * PoolTiles ints).
SignedCounters TileAllocator;

// =============================================================================
// 2. Plate Kinematics & Persistent Per-Plate / Per-Point State
// =============================================================================

// Packed plate kinematics (5 * PlateCount float4s):
//   [0 .. 3*PlateCount)              : Rotations (3 float4 rows per plate)
//   [3*PlateCount .. 4*PlateCount)   : PoleRates (.xyz = pole, .w = rad/My)
//   [4*PlateCount .. 5*PlateCount)   : PlateCapCenters (.xyz = plate-frame cap center, .w = PlateCap* state)
Points PlateMotion;
[ls_resource_tags("SameAs:PlateMotion")]
PointsIn PlateMotionIn;

// 1 - cos(cap radius) as float bits per plate (PlateCount uints).
Counters PlateCapSpread;
[ls_resource_tags("SameAs:PlateCapSpread")]
WordsIn PlateCapSpreadIn;

// Per-plate rift push state: .xyz = rift_axis (zero if inactive), .w = rift_time (My) (PlateCount float4s).
Points PlateRift;
[ls_resource_tags("SameAs:PlateRift")]
PointsIn PlateRiftIn;

// Slab memory: decayed sum of past slab flux in the plate frame (PlateCount float4s).
static const float SlabFluxScale = 4096.0f;
Points PlateSlabMemory;

// Previous best plate id per world point, or -1 (PointCount ints).
Ints PreviousPlate;
[ls_resource_tags("SameAs:PreviousPlate")]
IntsIn PreviousPlateIn;

// Boundary motion class per world point, kept across steps for hysteresis (PointCount ints).
Ints BoundaryClass;
[ls_resource_tags("SameAs:BoundaryClass")]
IntsIn BoundaryClassIn;

// Per-pair (lowPlate * PlateCount + highPlate) earliest step at which the pair may dock again (PlateCount^2 uints).
Words DockCooldown;
[ls_resource_tags("SameAs:DockCooldown")]
WordsIn DockCooldownIn;

// =============================================================================
// 3. Per-Step Counters, Plate Stats & Pair Stats
// =============================================================================

// Consolidated per-plate stats buffer (PlateCount * 32 + 1152 + PlateCount * 2 ints):
//   Region 0 [0 .. PlateCount * 32)                                : 8 aligned int4 rows/plate, cleared by ClearStepCountersCS
//     Row 0 [0..3]   : (PosLowX, PosLowY, PosLowZ, CellCount)
//     Row 1 [4..7]   : (PosHighX, PosHighY, PosHighZ, ContinentalCount)
//     Row 2 [8..11]  : (PullX, PullY, PullZ, pad)
//     Row 3 [12..15] : (SlabFluxX, SlabFluxY, SlabFluxZ, pad)
//     Row 4 [16..19] : (BrakeSpinX, BrakeSpinY, BrakeSpinZ, BrakeWeight)
//     Row 5 [20..23] : (BrakeP0X, BrakeP0Y, BrakeP0Z, pad)
//     Row 6 [24..27] : (BrakeP1X, BrakeP1Y, BrakeP1Z, pad)
//     Row 7 [28..31] : (LiveCursor, FrontPointCount, FrontPointCursor, pad)
//   Region 1 [PlateCount * 32 .. PlateCount * 32 + 1152)           : PassiveMarginStats (32 * 18 low + 576 high), cleared by ClearPassiveMarginsCS
//   Region 2 [PlateCount * 32 + 1152 .. + PlateCount * 2)          : persistent PlateIncubation (float bits) + PlateRiftMode
internal static const uint PlateStatPosLowX = 0u;
internal static const uint PlateStatPosLowY = 1u;
internal static const uint PlateStatPosLowZ = 2u;
internal static const uint PlateStatCellCount = 3u;
internal static const uint PlateStatPosHighX = 4u;
internal static const uint PlateStatPosHighY = 5u;
internal static const uint PlateStatPosHighZ = 6u;
internal static const uint PlateStatContinentalCount = 7u;
internal static const uint PlateStatPullX = 8u;
internal static const uint PlateStatPullY = 9u;
internal static const uint PlateStatPullZ = 10u;
internal static const uint PlateStatSlabFluxX = 12u;
internal static const uint PlateStatSlabFluxY = 13u;
internal static const uint PlateStatSlabFluxZ = 14u;
internal static const uint PlateStatBrakeSpinX = 16u;
internal static const uint PlateStatBrakeSpinY = 17u;
internal static const uint PlateStatBrakeSpinZ = 18u;
internal static const uint PlateStatBrakeWeight = 19u;
internal static const uint PlateStatBrakeP0X = 20u;
internal static const uint PlateStatBrakeP0Y = 21u;
internal static const uint PlateStatBrakeP0Z = 22u;
internal static const uint PlateStatBrakeP1X = 24u;
internal static const uint PlateStatBrakeP1Y = 25u;
internal static const uint PlateStatBrakeP1Z = 26u;
internal static const uint PlateStatLiveCursor = 28u;
internal static const uint PlateStatFrontPointCount = 29u;
internal static const uint PlateStatFrontPointCursor = 30u;
internal static const uint PlateStatStepStride = 32u;
internal static const uint PlateStatVecRowStride = 8u;
internal static const uint PlateStatVecRowPosLow = 0u;
internal static const uint PlateStatVecRowPosHigh = 1u;
internal static const uint PlateStatVecRowPull = 2u;
internal static const uint PlateStatVecRowSlabFlux = 3u;
internal static const uint PlateStatVecRowBrakeSpin = 4u;
internal static const uint PlateStatVecRowBrakeP0 = 5u;
internal static const uint PlateStatVecRowBrakeP1 = 6u;
internal static const uint PlateStatVecRowCursors = 7u;
internal static const uint PassiveMarginStatsWords = 1152u;

SignedCounters PlateStats;
[ls_resource_tags("SameAs:PlateStats")]
IntPointsIn PlateStatsVecIn;

// Consolidated 5 * PlateCount * PlateCount per-pair counters (interleaved pair * 5 + slot):
//   0 = PairVotes, 1 = LowVotes, 2 = CollisionPairCount, 3 = CollisionPairSpeedSum, 4 = CollisionPairDeepCount.
internal static const uint PairStatVotes = 0u;
internal static const uint PairStatLowVotes = 1u;
internal static const uint PairStatCollisionCount = 2u;
internal static const uint PairStatCollisionSpeedSum = 3u;
internal static const uint PairStatCollisionDeepCount = 4u;
internal static const uint PairStatStride = 5u;

Counters PairStats;
[ls_resource_tags("SameAs:PairStats")]
WordsIn PairStatsIn;

// =============================================================================
// 4. Live Cell Compaction & Indirect Dispatch
// =============================================================================

internal static const uint LiveOffsetHeaderWords = 64u;

// Live cell counts per 1024-cell group (PlateCount * ceil(PointCount / 1024) uints).
Words LiveGroupCounts;

// Indirect dispatch arguments: [0..2] 64-thread live groups, [3..5] 2048-cell passive-margin groups (6 uints).
[ls_resource_role("IndirectDispatch")]
[ls_resource_tags("Access:WriteOnly")]
[ls_element_count("6")]
Words LiveDispatch;

// Consolidated live list: [0..63] PlateLiveOffset (PlateCount + 1 uints), [64..) LiveCell flat indices (64 + PoolCells uints).
Words LiveCell;
[ls_resource_tags("SameAs:LiveCell")]
WordsIn LiveCellIn;

// =============================================================================
// 5. Boundaries, Spreading & Subduction Fronts
// =============================================================================

// Two packed words per world point: .x = best (plate, cell), .y = second (plate, cell) (PointCount uint2s).
WordPairs Owners;
[ls_resource_tags("SameAs:Owners")]
WordPairsIn OwnersIn;

// Encoded new crust / keep-existing / copy source per gap point (PointCount ints).
[ls_resource_tags("Access:WriteOnly")]
Ints GapSource;
[ls_resource_tags("SameAs:GapSource")]
IntsIn GapSourceIn;

// Pre-smoothing boundary motion class per world point (PointCount ints).
[ls_resource_tags("Access:WriteOnly")]
Ints BoundaryClassRaw;
[ls_resource_tags("SameAs:BoundaryClassRaw")]
IntsIn BoundaryClassRawIn;

// Edge chains (EdgeChains.slang). Per world point, 3 words: union-find parent, key, piece cell count (PointCount * 3 uints).
Counters EdgeChainWork;
// Per world point: chain slot + 1 (low 16 bits, 0 for none) and chain kind (high 16 bits); kept across steps for the
// match (PointCount ints).
Ints EdgeChainSlot;
[ls_resource_tags("SameAs:EdgeChainSlot")]
IntsIn EdgeChainSlotIn;
// Chain header, sorted roots, rank slots, accumulators and the rank x slot overlap matrix, kept zeroed between steps.
Counters EdgeChainScratch;
// 256 chain slots x 16 words (EdgeChains.slang, ChainState*), kept across steps.
Words EdgeChainState;
[ls_resource_tags("SameAs:EdgeChainState")]
WordsIn EdgeChainStateIn;
// Compact list of boundary world points built by EdgeChainInitCS (up to PointCount uints).
Words EdgeChainBoundaryCells;
[ls_resource_tags("SameAs:EdgeChainBoundaryCells")]
WordsIn EdgeChainBoundaryCellsIn;
// Indirect dispatch arguments for edge-chain passes: [0..2] boundary passes, [3..5] scratch clear (8 uints).
Words EdgeChainDispatch;

// Front state per world point: .x = strength, .y = speed, .z = slabAge, .w = asfloat(frontType) (PointCount float4s).
[ls_resource_tags("Access:WriteOnly")]
Points FrontData;
[ls_resource_tags("SameAs:FrontData")]
PointsIn FrontDataIn;

// Front type per world point (FrontData.w), for readers that need only the 4-byte type (PointCount uints).
Words FrontTypes;
[ls_resource_tags("SameAs:FrontTypes")]
WordsIn FrontTypesIn;

// Per pool cell: .x = nearest front world pixel (-1 if none), .y = asint(distanceKm) (PoolTiles * 64 int2s).
CellPoints CellFronts;

// =============================================================================
// 6. Front Indexing (Legacy Brute-Force Check) & World-Grid JFA
// =============================================================================

Words PlateFrontPointOffset;
[ls_resource_tags("SameAs:PlateFrontPointOffset")]
WordsIn PlateFrontPointOffsetIn;

Points FrontPoints;
Points FrontTileCaps;

[ls_resource_role("IndirectDispatch")]
[ls_resource_tags("Access:WriteOnly")]
[ls_element_count("3")]
Words FrontTileDispatch;

// World-grid Jump-Flood ping-pong buffers (PointCount uints: bits 0:25 = seed pixel, bits 26:31 = plateId).
WordsIn FrontJfaIn;
[ls_resource_tags("Access:WriteOnly")]
Words FrontJfaOut;

// Coarse JFA (order - 2, two words per 4x4 parent cell = PointCount / 8 uints).
WordsIn CoarseJfaIn;
[ls_resource_tags("Access:WriteOnly")]
Words CoarseJfaOut;

// One word per 16x16 world tile: 1 when any best/second owner cell in the tile is continental (PointCount / 256 uints).
Words JfaTileFlags;
[ls_resource_tags("SameAs:JfaTileFlags")]
WordsIn JfaTileFlagsIn;

// Octahedral 16+16 bit unit vector per world pixel center, built once at init (PointCount uints).
Words PositionOct;
[ls_resource_tags("SameAs:PositionOct")]
WordsIn PositionOctIn;

// =============================================================================
// 7. Continental Collision, Terrane BKE & Orogeny Surge
// =============================================================================

// Consolidated collision state (91 uints):
//   [0..15]  CollisionJob (16 uints)
//   [16..23] CollideScratchCounters (8 uints)
//   [24..26] SuturePositionSum (3 ints stored as uints)
//   [27..90] EscapeHistogram (64 uints)
internal static const uint CollisionScratchBase = 16u;
internal static const uint CollisionSuturePosSumBase = 24u;
internal static const uint CollisionEscapeHistBase = 27u;
internal static const uint CollisionStateWords = 91u;

[ls_element_count("91")]
Counters CollisionState;
[ls_resource_tags("SameAs:CollisionState")]
[ls_element_count("91")]
WordsIn CollisionStateIn;

// 4 x {groupCountX, 1, 1} indirect dispatch table at byte offsets 0, 12, 24, 36 (12 uints).
[ls_resource_role("IndirectDispatch")]
[ls_resource_tags("Access:WriteOnly")]
[ls_element_count("12")]
Words CollideDispatch;

// Consolidated Allegretti 2x2 BKE CCL buffers (3 * (PointCount / 2) uints, interleaved block * 3 + slot):
//   0 = Parent, 1 = Mask, 2 = SeedFlag.
internal static const uint BkeSlotParent = 0u;
internal static const uint BkeSlotMask = 1u;
internal static const uint BkeSlotSeedFlag = 2u;
internal static const uint BkeSlotStride = 3u;

Counters BkeState;
[ls_resource_tags("SameAs:BkeState")]
WordsIn BkeStateIn;

Points SuturePoints;
Floats SutureDistance;

// =============================================================================
// 8. Disconnected Shard CCL & Absorption
// =============================================================================

// Consolidated per-pixel shard CCL state (4 * PointCount uints, interleaved pixel * 4 + slot):
//   0 = Parent, 1 = Size, 2 = ContCount, 3 = TargetPlate.
internal static const uint ShardCellParent = 0u;
internal static const uint ShardCellSize = 1u;
internal static const uint ShardCellContCount = 2u;
internal static const uint ShardCellTargetPlate = 3u;
internal static const uint ShardCellStride = 4u;

Counters ShardCells;
[ls_resource_tags("SameAs:ShardCells")]
WordQuadsIn ShardCellsVecIn;

// Consolidated shard job + plate totals (80 uints):
//   [0..63]  ShardPlateTotals (32 totals + 32 continental totals)
//   [64..79] ShardJob (16 uints)
internal static const uint ShardPlateTotalsCount = 64u;
internal static const uint ShardJobBase = 64u;
internal static const uint ShardStateWords = 80u;

[ls_element_count("80")]
Counters ShardState;
[ls_resource_tags("SameAs:ShardState")]
[ls_element_count("80")]
WordsIn ShardStateIn;

[ls_resource_role("IndirectDispatch")]
[ls_resource_tags("Access:WriteOnly")]
[ls_element_count("12")]
Words ShardDispatch;

// =============================================================================
// 9. Erosion
// =============================================================================

// New relief (km) of each live cell by slot in LiveCell, or ErosionUnchanged (PoolTiles * 64 floats).
[ls_resource_tags("Access:WriteOnly")]
Floats ErodedRelief;
[ls_resource_tags("SameAs:ErodedRelief")]
FloatsIn ErodedReliefIn;

// =============================================================================
// 10. Plate Rifting & Passive-Margin Collapse
// =============================================================================

// Rift job descriptor + indirect dispatch arguments (15 uints):
//   [0..11]  RiftJob slots (Active, Source, Target, Seed, First[3], Second[3], Outcome, Mode)
//   [12..14] Indirect dispatch {groupCountX, 1, 1} at byte offset 48
[ls_resource_role("IndirectDispatch")]
[ls_resource_tags("Access:WriteOnly")]
[ls_element_count("15")]
Words RiftJob;
[ls_resource_tags("SameAs:RiftJob")]
[ls_element_count("15")]
WordsIn RiftJobIn;

// =============================================================================
// 11. Old-Ocean Study Diagnostics (Never Read by Simulation)
// =============================================================================

static const uint DiagKillAgeBins = 32u;
static const float DiagKillAgeBinMy = 10.0f;
static const uint DiagLossShardRetired = DiagKillAgeBins + 0u;
static const uint DiagLossShardAbsorbed = DiagKillAgeBins + 1u;
static const uint DiagLossCollisionTerrane = DiagKillAgeBins + 2u;
static const uint DiagLossCollisionOcean = DiagKillAgeBins + 3u;
static const uint DiagKillUnderContinentBase = DiagKillAgeBins + 4u;
static const uint DiagKillBuriedBase = DiagKillUnderContinentBase + DiagKillAgeBins;
static const uint DiagYoungKillTopAgeBase = DiagKillBuriedBase + DiagKillAgeBins;
static const float DiagYoungKillMy = 30.0f;
static const uint DiagKillBoundaryClassBase = DiagYoungKillTopAgeBase + DiagKillAgeBins;
static const uint DiagClosingBins = 18u;
static const float DiagClosingBinKmMy = 5.0f;
static const uint DiagClosingYoungBase = DiagKillBoundaryClassBase + 8u;
static const uint DiagClosingOtherBase = DiagClosingYoungBase + DiagClosingBins;
static const uint DiagCellLossWords = DiagClosingOtherBase + DiagClosingBins;
static const uint DiagPlateForceRows = 4u;

// Consolidated kill diagnostics (PlateCount * DiagCellLossWords + PointCount uints):
//   [0 .. PlateCount * DiagCellLossWords)  : DiagCellLoss
//   [PlateCount * DiagCellLossWords .. +PointCount) : DiagKillMap
Counters DiagKillStats;

[ls_resource_tags("Access:WriteOnly")]
Points DiagPlateForces;

// =============================================================================
// 12. Optional GPU Telemetry & Native 1D HEALPix State Dump
// =============================================================================

[ls_element_count("288")]
Counters TelemetryCounters;
Words TelemetryCellSnap;
// Per pool cell: thickness in meters | continental bit at the last volume cut (PoolTiles * 64 words)
Words TelemetryVolumeSnap;
Words TelemetryTilePrev;
[ls_resource_tags("Access:WriteOnly")]
Words HealpixStateDump;

// =============================================================================
// 13. Track M1a Global QP Solver & Volume-Conserving Suture Blunting
// =============================================================================

// Open-addressed hash table of order-4 HEALPix boundary segments (~407 km) plus per-plate 3x3 basal drag tensors:
//   [0 .. 2047]            : QpRowKeys (0 = empty, else packed 24-bit positive key)
//   [2048 .. 2048+36863]   : QpRowAccum (2048 slots x 18 fixed-point ints)
//   [38912 .. 38912+383]   : QpPlateDrag (32 plates x 12 fixed-point ints: W, Mxx..Mzz, MantleTx..Tz, pad2)
static const uint QpTableSize = 2048u;
static const uint QpRowAccumBase = QpTableSize;
static const uint QpRowAccumStride = 18u;
static const uint QpPlateDragBase = QpRowAccumBase + QpTableSize * QpRowAccumStride;
static const uint QpPlateDragStride = 12u;
static const uint QpWorkspaceWords = QpPlateDragBase + 32u * QpPlateDragStride;
// Persistent warm-start table: word 0 = sorted row count (0..1024), followed by 1024 x (key, asuint(lambda)),
// diagnostics block 1024 x (asuint(lambdaMax), asuint(lengthKm), cells), and 64 x float4 slab graveyard sources.
static const uint QpMaxSolvedRows = 1024u;
static const uint QpWarmDiagBase = 4u + QpMaxSolvedRows * 2u;
static const uint QpWarmDiagStride = 3u;
static const uint QpGraveyardMaxSources = 64u;
static const uint QpGraveyardBase = QpWarmDiagBase + QpMaxSolvedRows * QpWarmDiagStride;
static const uint QpGraveyardStride = 4u;
static const uint QpWarmStateWords = QpGraveyardBase + QpGraveyardMaxSources * QpGraveyardStride;
// Order-3 HEALPix suture volume bank (12 * 4^3 = 768 cells x 2 uints: bankedMeters, beltWeightSum)
static const uint SutureBankOrder = 3u;
static const uint SutureBankCells = 768u;
static const uint SutureBankWords = SutureBankCells * 2u;

[ls_element_count("39296")]
SignedCounters QpWorkspace;
[ls_resource_tags("SameAs:QpWorkspace")]
[ls_element_count("39296")]
IntsIn QpWorkspaceIn;

[ls_element_count("5380")]
Words QpWarmState;

[ls_element_count("1536")]
Counters SutureVolumeBank;
[ls_resource_tags("SameAs:SutureVolumeBank")]
[ls_element_count("1536")]
WordsIn SutureVolumeBankIn;
