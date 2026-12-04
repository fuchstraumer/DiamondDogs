implementing PlanetLab;
import LodestoneAttributes;
import LodestoneShims;
// We try to use byte-sized flags when possible primarily to reduce bandwidth, but 
// it needs int8 atomic support so has to be gated
[ls_axis_boolean][ls_axis_kind("Capability")]
extern static const bool CRUST_FLAG_BYTES = true;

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

// stores alive and continental bits: bit 0 = alive, bit 1 = continental
FlagBytes CrustFlags;
[ls_resource_tags("SameAs:CrustFlags")]
FlagBytesIn CrustFlagsIn;
[ls_resource_tags("SameAs:CrustFlags")]
WordsIn CrustFlagsPackedIn;

Words CrustFlagsWords;
[ls_resource_tags("SameAs:CrustFlagsWords")]
WordsIn CrustFlagsWordsIn;

// Sparse tile resources and constants. One 8x8 tile is 64 cells in nested HEALPix order
internal static const uint TileCellShift = 6u;
internal static const uint TileCells = 64u;
internal static const uint TileCellMask = TileCells - 1u;
internal static const uint NoTile = 0xFFFFFFFFu;
internal static const uint NoCell = 0xFFFFFFFFu;

// TileAllocator words
internal static const uint TileSlotTop = 0u; // count of free tiles; FreeTiles[0...top] are free
internal static const uint TileSlotOverflow = 1u; // pops that found no free tile
internal static const uint TileSlotReturned = 2u; // tiles that have been returned to the free list
// One word per (plate, tile): the pool tile that stores it, or NoTile if it is not currently allocated
Counters TilePageTable;
[ls_resource_tags("SameAs:TilePageTable")]
WordsIn TilePageTableIn;

SignedCounters TileAllocator;
Words FreeTiles;
Words ReturnedTiles;

Counters PlateLiveCursor;
Words PlateLiveOffset;
Words LiveCell;
[ls_resource_tags("Access:WriteOnly")]
Words LiveDispatch;
Words LiveGroupCounts;
// PlateCounters stores per-plate counters into what is effectively an int4 array, indexed
// as scalar only because of the atomics required. xyz = PlatePositionSum, w = PlateCellCount
SignedCounters PlateCounters;
[ls_resource_tags("SameAs:PlateCounters")]
IntPointsIn PlateCountersIn;
// the high words of the PlateCounters position sums (xyz; w is not used), so that each sum is a 64-bit integer.
// A plate with more than 131,071 cells overflows a 32-bit sum at PositionSumScale.
SignedCounters PlatePositionHigh;
[ls_resource_tags("SameAs:PlatePositionHigh")]
IntPointsIn PlatePositionHighIn;
SignedCounters PlatePull;

// 12 * PlateCount ints. Stored as int4x3:
// [0..2] : RHS coupled braking spin, [3] : brakeWeight sum
// [4..6] : sum(c_i * (px*px, px*py, px*pz)), [7] : padding for alignment
// [8..10]: sum(c_i * (py*py, py*pz, pz*pz)), [11]: padding for alignment
SignedCounters PlateBrake;
[ls_resource_tags("SameAs:PlateBrake")]
IntPoints PlateBrakeRW;

// Slab memory: a slab keeps pulling after it goes down, while it sinks through the upper mantle. Both are in the
// plate frame, so they move with the plate. PlateSlabFlux: the slab that this step's trench kills sent down, 3
// fixed-point ints per plate (an axis sum at SlabFluxScale, in PlatePull units), written by KillSubductedCS and
// cleared by MovePlatesAndClearCountersCS. PlateSlabMemory: the decayed sum of past flux, float4 per plate (xyz).
static const float SlabFluxScale = 4096.0f;
SignedCounters PlateSlabFlux;
Points PlateSlabMemory;

Counters PlateContinentalCount;
// stores per-plate rotations as float4x3s, so we only need 3 loads
PointsIn Rotations;
[ls_resource_tags("SameAs:Rotations")]
Points RotationsRW; // written by MovePlatesAndClearCountersCS

// `PlateCapCenter` stores the central "cap" of each plate around its live cells, in the plates frame.
// LiveCells.slang writes it, and then OwnersCS of the next tick reads it - so the first pass of OwnersCS
// will be *much* slower before this exists, but once it does successive ticks should be much faster
Points PlateCapCenters;
// 1-cos(cap radius) as float bits: it's never negative, so an atomic max on the uint bits is safely
// the same as atomic max on a float (which we can't really do in shaders at all)
Counters PlateCapSpread;

// this tag tells us to make this an alis of PlateCapSpread - but without the atomic instructions to read
// from it, since the Owners.slang is just trying to *only* read without needing atomicity
[ls_resource_tags("SameAs:PlateCapSpread")]
WordsIn PlateCapSpreadIn; // read by OwnersCS
[ls_resource_tags("SameAs:PlateFrontPointCount")]
WordsIn PlateFrontPointCountIn; // read by OffsetFrontPointsCS
[ls_resource_tags("SameAs:PairVotes")]
WordsIn PairVotesIn; // read by SwapToMajorityCS
[ls_resource_tags("SameAs:LowVotes")]
WordsIn LowVotesIn; // read by SwapToMajorityCS

// Used by Owners.slang (readonly via PreviousPlateIn) and FillGapsCS (updated in-place for next tick)
Ints PreviousPlate;
[ls_resource_tags("SameAs:PreviousPlate")]
IntsIn PreviousPlateIn;

// ClassifyGapsCS writes it and FillSpreadingGapsCS reads it, for gap points only: encoded new crust or encoded
// keep-existing (each with the chosen plate), or the flat index of the lattice cell whose crust the gap copies.
[ls_resource_tags("Access:WriteOnly")]
Ints GapSource;
[ls_resource_tags("SameAs:GapSource")]
IntsIn GapSourceIn;

// The boundary motion class of each world point (Crust.slang: ClassifyBoundariesCS, SmoothBoundaryClassCS). It is
// kept from step to step, for hysteresis. Bits 0-1: 0 none, 1 closing, 2 spreading, 3 transform. Bits 8-12: the
// other plate. The init pass zeroes it.
Ints BoundaryClass;
[ls_resource_tags("SameAs:BoundaryClass")]
IntsIn BoundaryClassIn;
// The class of one step before the smoothing along the boundary
[ls_resource_tags("Access:WriteOnly")]
Ints BoundaryClassRaw;
[ls_resource_tags("SameAs:BoundaryClassRaw")]
IntsIn BoundaryClassRawIn;

// Two packed words per world point: .x = best (plate, cell), .y = second (plate, cell). See PackOwner in Types.slang.
// OwnersData unpacks them to the int4 (BestPlate, BestCell, SecondPlate, SecondCell) that the passes use.
WordPairs Owners;
[ls_resource_tags("SameAs:Owners")]
WordPairsIn OwnersIn;

// Used by Front.slang
// P * P integer counts, indexed by low * PlateCount + high. The host clears both to zero before the first dispatch.
// Each vote is one plain atomic add, not AtomicAddWaveAggregated: the pair changes from lane to lane, and about one
// lane in a wave votes (808 of 100 000 points in the reference capture).
Counters PairVotes;
Counters LowVotes;

// Used by Crust.slang entrypoints (FillGapsCS, RemoveSubductedCS, and related functions)
[ls_resource_tags("SameAs:PoleRates")]
PointsIn PoleRatesIn; // readonly view for Crust.slang
[ls_resource_tags("SameAs:PoleRates")]
Points PoleRatesRW; // written by MovePlatesAndClearCountersCS
// per-plate rift push state: .xyz = rift_axis (zero if inactive), .w = rift_time (My)
[ls_resource_tags("SameAs:PlateRift")]
PointsIn PlateRiftIn;
Points CrustState;
[ls_resource_tags("SameAs:CrustState")]
PointsIn CrustStateIn;

[ls_resource_tags("Access:WriteOnly")]
Points FrontData;
[ls_resource_tags("SameAs:FrontData")]
PointsIn FrontDataIn;
// The front type of each world point (FrontData .w), written with FrontData. Readers that need only the type
// load 4 bytes here in place of the 16-byte FrontData.
Words FrontTypes;
[ls_resource_tags("SameAs:FrontTypes")]
WordsIn FrontTypesIn;

// Used by FrontPoints.slang and Uplift.slang
Counters PlateFrontPointCount;
Counters PlateFrontPointCursor;
Words PlateFrontPointOffset;
[ls_resource_tags("SameAs:PlateFrontPointOffset")]
WordsIn PlateFrontPointOffsetIn; // read by SortFrontPointsCS


CellPoints CellFronts;
Points FrontPoints;
Points FrontTileCaps;
[ls_resource_tags("Access:WriteOnly")]
Words FrontTileDispatch;

// Used by Collide.slang (Phase 2: Pure-GPU Continental Collision & Allegretti 2x2 BKE CCL)
// Per-pair P * P tables indexed by lowPlate * PlateCount + highPlate, cleared each tick.
Counters CollisionPairCount;
Counters CollisionPairSpeedSum;
Counters CollisionPairDeepCount;
[ls_resource_tags("SameAs:CollisionPairCount")]
WordsIn CollisionPairCountIn;
[ls_resource_tags("SameAs:CollisionPairSpeedSum")]
WordsIn CollisionPairSpeedSumIn;
[ls_resource_tags("SameAs:CollisionPairDeepCount")]
WordsIn CollisionPairDeepCountIn;

// Per pair (lowPlate * PlateCount + highPlate), the first step at which the pair may dock again. A dock that is too
// large to transfer writes it, so the same pair does not take the collision job every step. Persistent.
Words DockCooldown;
[ls_resource_tags("SameAs:DockCooldown")]
WordsIn DockCooldownIn;

// 16-word selected collision job descriptor (see Collide.slang JobSlot* constants).
Words CollisionJob;
[ls_resource_tags("SameAs:CollisionJob")]
WordsIn CollisionJobIn;

// 12-word indirect dispatch table: 4 x {groupCountX, 1, 1} at byte offsets 0, 12, 24, 36.
// [0..2]  = 16x16 tile passes (2 * NumTiles_16x16)
// [3..5]  = 2x2 block passes  (ceil(2 * (PointCount / 4) / 64))
// [6..8]  = cell passes       (ceil(PointCount / 64))
// [9..11] = single-group passes (1)
[ls_resource_tags("Access:WriteOnly")]
Words CollideDispatch;

// Allegretti 2x2 BKE CCL buffers (2 * (PointCount / 4) = PointCount / 2 entries across PlateA & PlateB).
Counters BkeParent;
Words BkeMask;
Words BkeSeedFlag;

// Per-collision counters, suture anchors, geodesic suture distance, and 64-bin escape histogram.
Counters CollideScratchCounters;
SignedCounters SuturePositionSum;
Points SuturePoints;
Floats SutureDistance;
Counters EscapeHistogram;

// Disconnected shard absorption and tiny-plate retirement (ShardAbsorb.slang).
Counters ShardParent;
[ls_resource_tags("SameAs:ShardParent")]
WordsIn ShardParentIn;
Counters ShardSize;
[ls_resource_tags("SameAs:ShardSize")]
WordsIn ShardSizeIn;
Counters ShardContCount;
[ls_resource_tags("SameAs:ShardContCount")]
WordsIn ShardContCountIn;
Counters ShardPlateTotals;
[ls_resource_tags("SameAs:ShardPlateTotals")]
WordsIn ShardPlateTotalsIn;
Counters ShardTargetPlate;
[ls_resource_tags("SameAs:ShardTargetPlate")]
WordsIn ShardTargetPlateIn;
Counters ShardJob;
[ls_resource_tags("SameAs:ShardJob")]
WordsIn ShardJobIn;
Words ShardDispatch;

// Per-plate passive-margin and continental-shape accumulators (32 plates x 18 ints low + 576 high words = 1152 ints:
// contSum.xyz, contCount, oldOceanSum.xyz, oldOceanCount, coastAxisSum.xyz, coastEdgeCount,
// contSqSum.(xx,yy,zz), contCrossSum.(xy,xz,yz)).
SignedCounters PassiveMarginStats;
[ls_resource_tags("SameAs:PassiveMarginStats")]
IntsIn PassiveMarginStatsIn;

// Diagnostics for the old-ocean study. The sim never reads these buffers, so they cannot change a result.
// DiagCellLoss: DiagCellLossWords cumulative words per plate. Words 0 to DiagKillAgeBins - 1: the ocean cells that
// KillSubductedCS removed, by crust age. Then the cells that other passes cleared, one word per cause. Then two more
// age-binned blocks of the same kills: those under a continent, and those by the buried rule. Then the kills of
// ocean younger than DiagYoungKillMy under ocean, binned by the age of the ocean on top. Then 8 words: the kills by
// the boundary class at the kill point (none, closing, spreading, transform), young cells first, then older ones.
// Then two closing-speed histograms (DiagClosingBins of DiagClosingBinKmMy; the last bin is "no boundary normal",
// the buried rule): young-under-young kills, then all other kills. DiagKillMap: one cumulative word per world point,
// the young-under-young kills there.
// DiagPlateForces: DiagPlateForceRows float4 per plate, written by MovePlatesAndClearCountersCS every step.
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
Counters DiagCellLoss;
Counters DiagKillMap;
[ls_resource_tags("Access:WriteOnly")]
Points DiagPlateForces;

// Strip-able GPU telemetry and native 1D HEALPix state dump (Telemetry.slang).
// Bound only when PlanetGraphConfig::EnableTelemetry (or EnableStateDump for the dump) is true.
Counters TelemetryCounters;
Words TelemetryCellSnap;
// One word per (plate, 16x16 tile): the occupancy masks of the step before (Telemetry.slang, TelemetryTileOccupancyCS).
Words TelemetryTilePrev;
[ls_resource_tags("Access:WriteOnly")]
Words HealpixStateDump;

// World-grid Jump-Flood distance Transform ping-pong buffers, used in Surface/FrontJfa.slang
// Packed uint32 per world pixel.
// bits 0:25 = nearest front world pixel (0x03FFFFFF used for NoSeed)
// bits 26:31 = plateId, (0x3F used for NoPlate)
WordsIn FrontJfaIn;
[ls_resource_tags("Access:WriteOnly")]
Words FrontJfaOut;

// Coarse JFA (order - 2, one cell per 4x4 fine parent): two packed JFA words per coarse cell, at 2 * cell and
// 2 * cell + 1, for the two most common plates in the parent. Seeds are FINE front pixels.
WordsIn CoarseJfaIn;
[ls_resource_tags("Access:WriteOnly")]
Words CoarseJfaOut;

// One word per 16x16 world tile (JfaSeedFrontsCS group): 1 when a best or second owner cell in the tile is
// continental. JfaTailCS uses it to pick the uplift reach for its cull test.
Words JfaTileFlags;
[ls_resource_tags("SameAs:JfaTileFlags")]
WordsIn JfaTileFlagsIn;

// Octahedral 16+16 bit unit vector of each world pixel centre (OctEncodeUnit). Built once at init; JFA only.
Words PositionOct;
[ls_resource_tags("SameAs:PositionOct")]
WordsIn PositionOctIn;
