implementing PlanetLab;
import LodestoneAttributes;
import LodestoneShims;
//__include PlanetParams;

// The buffer forms of the plate passes. Each buffer is a Lodestone shim, so a spirv cook binds it as a descriptor and a
// spirv-modern cook stores its device address, with no change here.

// The crust flags (alive, continental) take one byte for each cell when the device has 8-bit storage, and one word for
// each cell when it does not. A byte store changes only its own byte, so two threads that write neighbouring cells need
// no atomic in either form. The word form uses four times the memory (and bandwidth, more importantly)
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

Points LatticePoints;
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

// .x = BestPlate, .y = BestCell, .z = SecondPlate, .w = SecondCell
IntPoints Owners;
[ls_resource_tags("SameAs:Owners")]
IntPointsIn OwnersIn;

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
[ls_resource_tags("Access:WriteOnly")]
Words ShardDispatch;

// Per-plate passive-margin and continental-shape accumulators (32 plates x 18 ints low + 576 high words = 1152 ints:
// contSum.xyz, contCount, oldOceanSum.xyz, oldOceanCount, coastAxisSum.xyz, coastEdgeCount,
// contSqSum.(xx,yy,zz), contCrossSum.(xy,xz,yz)).
SignedCounters PassiveMarginStats;
[ls_resource_tags("SameAs:PassiveMarginStats")]
IntsIn PassiveMarginStatsIn;

// Strip-able GPU telemetry and native 1D HEALPix state dump (Telemetry.slang).
// Bound only when PlanetGraphConfig::EnableTelemetry (or EnableStateDump for the dump) is true.
Counters TelemetryCounters;
Words TelemetryCellSnap;
// One word per (plate, 16x16 tile): the occupancy masks of the step before (Telemetry.slang, TelemetryTileOccupancyCS).
Words TelemetryTilePrev;
[ls_resource_tags("Access:WriteOnly")]
Words HealpixStateDump;

internal static const float PlateCapNone = 0.0f;
internal static const float PlateCapValid = 1.0f;
internal static const float PlateCapEmpty = 2.0f;
internal static const uint CrustFlagAlive = 1u << 0u;
internal static const uint CrustFlagContinental = 1u << 1u;
// Set on oceanic cells created by a non-spreading boundary CopyCrust so consecutive boundary gaps cannot
// recursively extrude one frozen birth timestamp into a multi-cell constant-age slab.
internal static const uint CrustFlagCopied = 1u << 2u;
internal static const int OrogenyVolcanic = 4;

// Every flat per-plate cell array takes its index from this function, so that sparse tiles can replace it later.
internal uint PlateCellIndex(uint plate, uint cell, uint pointCount)
{
    return plate * pointCount + cell;
}

internal struct CrustFlagBits
{
    uint Bits;
    bool IsAlive()
    {
        return (Bits & CrustFlagAlive) != 0u;
    }
    bool IsContinental()
    {
        return (Bits & CrustFlagContinental) != 0u;
    }
    bool IsCopied()
    {
        return (Bits & CrustFlagCopied) != 0u;
    }
}

internal CrustFlagBits LoadCrustFlags(uint where)
{
    if (where == NoCell)
    {
        return {0u};
    }

    // using an explicit branch because this is a compile-time static branch
    if (CRUST_FLAG_BYTES)
    {
        return { uint(CrustFlags.Load(where)) };
    }
    else
    {
        return { CrustFlagsWords.Load(where) };
    }
}

internal CrustFlagBits LoadCrustFlagsIn(uint where)
{
    if (where == NoCell)
    {
        return {0u};
    }

    if (CRUST_FLAG_BYTES)
    {
        return { uint(CrustFlagsIn.Load(where)) };
    }
    else
    {
        return { CrustFlagsWordsIn.Load(where) };
    }
}

internal uint PackCrustFlags(bool alive, bool continental)
{
    return (alive ? CrustFlagAlive : 0u) | (continental ? CrustFlagContinental : 0u);
}

internal void StoreCrustFlags(uint where, uint bits)
{
    if (where == NoCell)
    {
        return;
    }

    if (CRUST_FLAG_BYTES)
    {
        CrustFlags.Store(where, uint8_t(bits));
    }
    else
    {
        CrustFlagsWords.Store(where, bits);
    }
}

// Adds a signed value to a 64-bit sum that is stored as two 32-bit words, with the same carry rule as
// Lodestone's BoundAccumulator64Words. The final sum does not depend on the order of the adds.
internal void AddWideSum<L : IAtomicBuffer<int>, H : IAtomicBuffer<int>>(L low, uint low_index, H high, uint high_index, int value)
{
    const uint previousLow = uint(low.Add(low_index, value));
    const uint carry = (previousLow + uint(value)) < previousLow ? 1u : 0u;
    const int highAdd = int(carry) + (value < 0 ? -1 : 0);

    if (highAdd != 0)
    {
        high.Add(high_index, highAdd);
    }
}

// The 64-bit sum as a float. A sum that fits in 32 bits gives the same float as float(int(low)).
internal float WideSumToFloat(int low, int high)
{
    return Wide64.Make(uint(low), uint(high)).ToFloat();
}

internal void AddPlateCounters(uint where, int4 counters)
{
    AddWideSum(PlateCounters, where + 0u, PlatePositionHigh, where + 0u, counters.x);
    AddWideSum(PlateCounters, where + 1u, PlatePositionHigh, where + 1u, counters.y);
    AddWideSum(PlateCounters, where + 2u, PlatePositionHigh, where + 2u, counters.z);
    PlateCounters.Add(where + 3u, counters.w);
}

internal int4 LoadPlateCountersIn(uint where)
{
    return PlateCountersIn.Load(where);
}

// the position sum of a plate in PositionSumScale units, from both words
internal float3 LoadPlatePositionSumIn(uint plate)
{
    const int4 low = PlateCountersIn.Load(plate);
    const int4 high = PlatePositionHighIn.Load(plate);

    return float3(WideSumToFloat(low.x, high.x), WideSumToFloat(low.y, high.y), WideSumToFloat(low.z, high.z));
}

internal void AddPlatePull(uint where, int3 pull)
{
    PlatePull.Add(where, pull.x);
    PlatePull.Add(where + 1u, pull.y);
    PlatePull.Add(where + 2u, pull.z);
}

internal int3 LoadPlatePull(uint where)
{
    int3 pull;
    pull.x = PlatePull.Load(where);
    pull.y = PlatePull.Load(where + 1u);
    pull.z = PlatePull.Load(where + 2u);
    return pull;
}

internal float3x4 LoadRotation(uint plate)
{
    float3x4 rotation;
    rotation[0] = Rotations.Load(plate * 3u + 0u);
    rotation[1] = Rotations.Load(plate * 3u + 1u);
    rotation[2] = Rotations.Load(plate * 3u + 2u);
    return rotation;
}

internal float3 WorldToPlate(in float3 worldPos, in float3x4 rotation)
{
    const float3x3 mat = float3x3(rotation[0].xyz, rotation[1].xyz, rotation[2].xyz);
    return mul(worldPos, mat);
}

internal float3 PlateToWorld(in float3 platePos, in float3x4 rotation)
{
    const float3x3 mat = float3x3(rotation[0].xyz, rotation[1].xyz, rotation[2].xyz);
    return mul(mat, platePos);
}

struct OwnersData
{
    int4 Data;

    int GetBestPlate()
    {
        return Data.x;
    }

    int GetBestCell()
    {
        return Data.y;
    }

    int GetSecondPlate()
    {
        return Data.z;
    }

    int GetSecondCell()
    {
        return Data.w;
    }

};

internal OwnersData LoadOwners(uint where)
{
    return { Owners.Load(where) };
}

internal OwnersData LoadOwnersIn(uint where)
{
    return { OwnersIn.Load(where) };
}

internal void StoreOwners(uint where, int2 best, int2 second)
{
    Owners.Store(where, int4(best.xy, second.xy));
}

internal void StoreOwners(uint where, OwnersData owners)
{
    Owners.Store(where, owners.Data);
}

// CrustState gets an actual struct - it's more complex, and it would be too easy for users to mix up
// the members without direct getters/setters. It's also one of the ones with more tangled read/write
// access, or just singular reads: most of the rest of our coalesced types always work in batches
struct CrustStateData
{
    float4 Data;

    float GetRelief()
    {
        return Data.x;
    }

    [mutating]
    void SetRelief(in float relief)
    {
        Data.x = relief;
    }

    float GetBirth()
    {
        return Data.y;
    }

    [mutating]
    void SetBirth(in float birth)
    {
        Data.y = birth;
    }

    float GetOrogenyTime()
    {
        return Data.z;
    }

    [mutating]
    void SetOrogenyTime(in float orogenyTime)
    {
        Data.z = orogenyTime;
    }

    int GetOrogenyType()
    {
        return asint(Data.w);
    }

    [mutating]
    void SetOrogenyType(in int orogenyType)
    {
        Data.w = asfloat(orogenyType);
    }
};

internal CrustStateData ZeroCrustState()
{
    return { float4(0, 0, 0, 0) };
}

internal CrustStateData LoadCrustState(uint where)
{
    if (where == NoCell)
    {
        return ZeroCrustState();
    }

    return { CrustState.Load(where) };
}

internal CrustStateData LoadCrustStateIn(uint where)
{
    if (where == NoCell)
    {
        return ZeroCrustState();
    }

    return { CrustStateIn.Load(where) };
}

internal void StoreCrustState(uint where, float relief, float birth, float orogenyTime, int orogenyType)
{
    if (where == NoCell)
    {
        return;
    }

    CrustState.Store(where, float4(relief, birth, orogenyTime, asfloat(orogenyType)));
}

internal void StoreCrustState(uint where, CrustStateData crustState)
{
    if (where == NoCell)
    {
        return;
    }

    CrustState.Store(where, crustState.Data);
}

// The share of a sediment layer's thickness by which its load lifts the ocean floor, from isostasy:
// (mantle - sediment) / (mantle - water), with densities 3.3, 2.0 and 1.03 g/cm^3.
static const float SedimentIsostasy = 0.573f;

// The elevation of bare ocean floor of an age, from the curve in ShapingConstants. The legacy preset gives
// max(-(2.6 + 0.345 sqrt(age)), -6), the curve of the reference.
internal float OceanFloorElevationKm(in float oceanAgeMy)
{
    float depthKm = min(ShapingConstants.OceanRidgeDepthKm + ShapingConstants.OceanSubsidenceKm * sqrt(oceanAgeMy),
                        ShapingConstants.OceanMaxDepthKm);

    if (ShapingConstants.OceanPlateDepthKm > 0.0f && oceanAgeMy >= ShapingConstants.OceanPlateModelAgeMy)
    {
        depthKm = ShapingConstants.OceanPlateDepthKm -
                  ShapingConstants.OceanPlateRelaxKm * exp(-oceanAgeMy * ShapingConstants.OceanPlateRelaxPerMy);
    }

    const float sedimentTimeMy = max(ShapingConstants.OceanSedimentTimeMy, 1.0e-3f);
    const float sedimentKm = ShapingConstants.OceanSedimentMaxKm * (1.0f - exp(-oceanAgeMy / sedimentTimeMy));
    return SedimentIsostasy * sedimentKm - depthKm;
}

internal float BaseCrustElevationKm(in bool isContinental, in float birthTimeMy, in float timeMy)
{
    if (isContinental)
    {
        return 0.5f;
    }

    return OceanFloorElevationKm(max(timeMy - birthTimeMy, 0.0f));
}

internal float TectonicCellElevationKm(in CrustFlagBits flags, in CrustStateData state, in float timeMy)
{
    return BaseCrustElevationKm(flags.IsContinental(), state.GetBirth(), timeMy) + state.GetRelief();
}

struct FrontState
{
    float4 Data;

    float GetStrength()
    {
        return Data.x;
    }

    float GetSpeed()
    {
        return Data.y;
    }

    float GetSlabAge()
    {
        return Data.z;
    }

    uint GetSubduction()
    {
        return asuint(Data.w);
    }

    [mutating]
    void SetStrength(in float strength)
    {
        Data.x = strength;
    }

    [mutating]
    void SetSpeed(in float speed)
    {
        Data.y = speed;
    }

    [mutating]
    void SetSlabAge(in float slabAge)
    {
        Data.z = slabAge;
    }

    [mutating]
    void SetSubduction(in uint subduction)
    {
        Data.w = asfloat(subduction);
    }

};

internal FrontState LoadFrontState(uint where)
{
    return { FrontData.Load(where) };
}

internal FrontState LoadFrontStateIn(uint where)
{
    return { FrontDataIn.Load(where) };
}

internal void StoreFrontState(uint where, FrontState frontState)
{
    FrontData.Store(where, frontState.Data);
}

internal FrontState ZeroFrontState()
{
    return { float4(0, 0, 0, 0) };
}

struct CellState
{
    int2 Data;

    int GetFrontPoint()
    {
        return Data.x;
    }

    float GetDistance()
    {
        return asfloat(Data.y);
    }
};

internal CellState LoadCellState(uint where)
{
    return { CellFronts.Load(where) };
}

internal void StoreCellState(uint where, int frontPoint, float distance)
{
    CellFronts.Store(where, int2(frontPoint, asint(distance)));
}

internal uint TilePageEntry(in uint plate, in uint cell, in uint pointCount)
{
    return plate * (pointCount >> TileCellShift) + (cell >> TileCellShift);
}

internal uint TileCellAddress(in uint tile, in uint cell)
{
    return (tile << TileCellShift) | (cell & TileCellMask);
}

internal uint PopFreeTile()
{
    const uint previousTop = TileAllocator.Add(TileSlotTop, -1);

    if (previousTop <= 0)
    {
        TileAllocator.Add(TileSlotTop, 1);
        TileAllocator.Add(TileSlotOverflow, 1);
        return NoTile;
    }

    return FreeTiles.Load(uint(previousTop - 1));
}

internal uint ClaimTile(in uint entry)
{
    const uint mapped = TilePageTable.Load(entry);
    if (mapped != NoTile)
    {
        return mapped;
    }

    const uint freeTile = PopFreeTile();
    if (freeTile == NoTile)
    {
        return NoTile;
    }

    const uint winnerTile = TilePageTable.CompareExchange(entry, NoTile, freeTile);
    if (winnerTile == NoTile)
    {
        return freeTile;
    }

    // another thread claimed the tile before us, release pass pushes the free tile back onto the stack
    const int returnSlot = TileAllocator.Add(TileSlotReturned, 1);
    ReturnedTiles.Store(uint(returnSlot), freeTile);
    return winnerTile;
}

// used by passes that only read the crust. Returns NoCell for a cell in an unmapped tile (means the cell is dead)
internal uint PlateCellReadAddress(in uint plate, in uint cell, in uint pointCount)
{
    const uint tile = TilePageTableIn.Load(TilePageEntry(plate, cell, pointCount));

    if (tile == NoTile)
    {
        return NoCell;
    }

    return TileCellAddress(tile, cell);
}

// for passes that write the crust - use the atomic view 
internal uint PlateCellReadWriteAddress(in uint plate, in uint cell, in uint pointCount)
{
    const uint tile = TilePageTable.Load(TilePageEntry(plate, cell, pointCount));

    if (tile == NoTile)
    {
        return NoCell;
    }

    return TileCellAddress(tile, cell);
}

// for writes that can mark cells as alive, besides just writing the crust data
internal uint PlateCellWriteAddress(in uint plate, in uint cell, in uint pointCount)
{
    const uint entry = TilePageEntry(plate, cell, pointCount);
    const uint tile = ClaimTile(entry);

    if (tile == NoTile)
    {
        return NoCell;
    }

    return TileCellAddress(tile, cell);
}
