implementing PlanetLab;
__include Core.Bindings;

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

// Integer division by a uniform divisor compiles to a slow reciprocal sequence (XU pipe). HEALPix point counts
// are 12 * 4^order = 3 * 2^k, so: floor(x / (3 * 2^k)) = floor((x >> k) / 3), and floor(y / 3) equals
// (y * 0xAAAAAAAB) >> 33 for every 32-bit y. Exact; any other divisor takes the plain division.
internal uint DivideByUniform(uint value, uint divisor)
{
    const uint shift = firstbitlow(divisor);
    const uint odd = divisor >> shift;

    if (odd == 1u)
    {
        return value >> shift;
    }

    if (odd == 3u)
    {
        return uint((uint64_t(value >> shift) * 0xAAAAAAABull) >> 33u);
    }

    return value / divisor;
}

// The plate of a flat per-plate cell index (the inverse of PlateCellIndex).
internal uint PlateOfFlatCell(uint flattened, uint pointCount)
{
    return DivideByUniform(flattened, pointCount);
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

internal void AddPlateCounters(uint plate, int4 counters)
{
    const uint base = plate * PlateStatStepStride;
    AddWideSum(PlateStats, base + PlateStatPosLowX, PlateStats, base + PlateStatPosHighX, counters.x);
    AddWideSum(PlateStats, base + PlateStatPosLowY, PlateStats, base + PlateStatPosHighY, counters.y);
    AddWideSum(PlateStats, base + PlateStatPosLowZ, PlateStats, base + PlateStatPosHighZ, counters.z);
    PlateStats.Add(base + PlateStatCellCount, counters.w);
}

internal int4 LoadPlateCountersIn(uint plate)
{
    const uint base = plate * PlateStatStepStride;
    return int4(PlateStatsIn.Load(base + PlateStatPosLowX),
                PlateStatsIn.Load(base + PlateStatPosLowY),
                PlateStatsIn.Load(base + PlateStatPosLowZ),
                PlateStatsIn.Load(base + PlateStatCellCount));
}

// the position sum of a plate in PositionSumScale units, from both words
internal float3 LoadPlatePositionSumIn(uint plate)
{
    const uint base = plate * PlateStatStepStride;
    const int4 low = LoadPlateCountersIn(plate);
    const int3 high = int3(PlateStatsIn.Load(base + PlateStatPosHighX),
                           PlateStatsIn.Load(base + PlateStatPosHighY),
                           PlateStatsIn.Load(base + PlateStatPosHighZ));

    return float3(WideSumToFloat(low.x, high.x), WideSumToFloat(low.y, high.y), WideSumToFloat(low.z, high.z));
}

internal void AddPlatePull(uint plate, int3 pull)
{
    const uint base = plate * PlateStatStepStride;
    PlateStats.Add(base + PlateStatPullX, pull.x);
    PlateStats.Add(base + PlateStatPullY, pull.y);
    PlateStats.Add(base + PlateStatPullZ, pull.z);
}

internal float3x4 LoadRotation(uint plate)
{
    float3x4 rotation;
    rotation[0] = PlateMotionIn.Load(plate * 3u + 0u);
    rotation[1] = PlateMotionIn.Load(plate * 3u + 1u);
    rotation[2] = PlateMotionIn.Load(plate * 3u + 2u);
    return rotation;
}

internal float3x4 LoadRotationRW(uint plate)
{
    float3x4 rotation;
    rotation[0] = PlateMotion.Load(plate * 3u + 0u);
    rotation[1] = PlateMotion.Load(plate * 3u + 1u);
    rotation[2] = PlateMotion.Load(plate * 3u + 2u);
    return rotation;
}

internal void StoreRotation(uint plate, float4 r0, float4 r1, float4 r2)
{
    PlateMotion.Store(plate * 3u + 0u, r0);
    PlateMotion.Store(plate * 3u + 1u, r1);
    PlateMotion.Store(plate * 3u + 2u, r2);
}

internal float4 LoadPoleRates(uint plate)
{
    return PlateMotionIn.Load(3u * StepParams.PlateCount + plate);
}

internal float4 LoadPoleRatesRW(uint plate)
{
    return PlateMotion.Load(3u * StepParams.PlateCount + plate);
}

internal void StorePoleRates(uint plate, float4 value)
{
    PlateMotion.Store(3u * StepParams.PlateCount + plate, value);
}

internal float4 LoadPlateCapCenter(uint plate)
{
    return PlateMotionIn.Load(4u * StepParams.PlateCount + plate);
}

internal float4 LoadPlateCapCenterRW(uint plate)
{
    return PlateMotion.Load(4u * StepParams.PlateCount + plate);
}

internal void StorePlateCapCenter(uint plate, float4 value)
{
    PlateMotion.Store(4u * StepParams.PlateCount + plate, value);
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

// Owners is stored as two words per point (half the bytes of an int4: the readers are bandwidth-bound). A word is
// (plate + 1) in the top 6 bits and the cell in the low 26 bits; 0 is "no plate" (-1, -1). 26 bits hold every
// cell up to order 11, 6 bits every plate id up to 62. The host side (OwnersPacking.hpp) must match.
internal static const uint OwnerCellBits = 26u;
internal static const uint OwnerCellMask = (1u << OwnerCellBits) - 1u;

internal uint PackOwner(int2 plateCell)
{
    if (plateCell.x < 0)
    {
        return 0u;
    }

    return (uint(plateCell.x + 1) << OwnerCellBits) | (uint(plateCell.y) & OwnerCellMask);
}

internal int2 UnpackOwner(uint word)
{
    const int plate = int(word >> OwnerCellBits) - 1;
    return int2(plate, (plate < 0) ? -1 : int(word & OwnerCellMask));
}

internal OwnersData LoadOwners(uint where)
{
    const uint2 packed = Owners.Load(where);
    return { int4(UnpackOwner(packed.x), UnpackOwner(packed.y)) };
}

internal OwnersData LoadOwnersIn(uint where)
{
    const uint2 packed = OwnersIn.Load(where);
    return { int4(UnpackOwner(packed.x), UnpackOwner(packed.y)) };
}

internal void StoreOwners(uint where, int2 best, int2 second)
{
    Owners.Store(where, uint2(PackOwner(best), PackOwner(second)));
}

internal void StoreOwners(uint where, OwnersData owners)
{
    Owners.Store(where, uint2(PackOwner(owners.Data.xy), PackOwner(owners.Data.zw)));
}

// CrustState gets an actual struct - it's more complex, and it would be too easy for users to mix up
// the members without direct getters/setters. It's also one of the ones with more tangled read/write
// access, or just singular reads: most of the rest of our coalesced types always work in batches
struct CrustStateData
{
    float4 Data;

    float GetThickness()
    {
        return Data.x;
    }

    [mutating]
    void SetThickness(in float thickness_km)
    {
        Data.x = thickness_km;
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

// Used primarily by Uplift.slang
struct ShapingParams
{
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
    // the decay of ocean relief, in the units of ContinentErosion (0 = none)
    float OceanErosion;

    // Erosion.slang: diffusion of land height (km^2/My), and the orogenic collapse above an elevation
    float ErosionDiffusivity;
    float CollapseElevationKm;
    float CollapseTimeMy;
    float ErosionPad;

    // The age-depth curve of the ocean floor (OceanFloorElevationKm), depths below sea level in km. Below
    // OceanPlateModelAgeMy (or at all ages when OceanPlateDepthKm <= 0): OceanRidgeDepthKm + OceanSubsidenceKm *
    // sqrt(age), at most OceanMaxDepthKm. From OceanPlateModelAgeMy when OceanPlateDepthKm > 0: OceanPlateDepthKm -
    // OceanPlateRelaxKm * exp(-age * OceanPlateRelaxPerMy). Sediment, up to OceanSedimentMaxKm with the time constant
    // OceanSedimentTimeMy, then lifts the floor by its isostatic share.
    float OceanRidgeDepthKm;
    float OceanSubsidenceKm;
    float OceanMaxDepthKm;
    float OceanPlateModelAgeMy;

    float OceanPlateDepthKm;
    float OceanPlateRelaxKm;
    float OceanPlateRelaxPerMy;
    float OceanSedimentMaxKm;

    float OceanSedimentTimeMy;
    // Age (My) above which dense oceanic lithosphere initiates subduction at sliding boundaries and
    // passive continental margins (<= 0 disables initiation, keeping legacy/verify behavior).
    float SubductionInitAgeMy;
    float OceanDepthPad1;
    float OceanDepthPad2;

    float4 ProfileLut[4];

    // bulk material densities, populated from planet preset/lithology tables
    float MantleDensity;
    float ContinentalDensity;
    float OceanicDensity;
    float WaterDensity;

    // sediment density (where applicable), and reference crustal thickness
    float SedimentDensity;
    float ContinentalSeaLevelThicknessKm;
    float CratonThicknessKm;
    float OceanicRefThicknessKm;
    
    // bounds to constrain thickness
    float MinCrustThicknessKm;
    float MaxCrustThicknessKm;
    float MaxOceanicCrustThicknessKm;
    float CrustPhysicsPad;
    
    // torque balance and plate dynamics quantities: designed to use presets,
    // to avoid baked in earthlike assumptions just like the rest of the model
    float BasalDragAreaExponent;       // Earth: 1.0 (0.0 = legacy area-independent drag for regressions)
    float DragReferenceAreaFraction;   // Earth: 0.08333333 (1/12 of the sphere)
    float MinDragAreaFraction;         // Earth: 0.015, chosen floor for microplates
    float MinPlateSpeedKmPerMy;        // Earth: 1.0 (replacing hardcoded 10km/My floor)

    float CollisionBrakingStrength;    // Earth: 1.5, dimensionless stokes coupling at collisions. 0 = off
    float SubductionBorderPullWeight;  // Earth: 0.5, pull weight for 1-cell subduction fronts. 0 = off
    float KeelDragScale;               // Earth: 1.5, scaling factor for simulating keel drag of cratons
    float MaxPlateSpeedKmPerMy;        // Default 10.0km/My for max checks

    float RidgePushRatio;              // Earth: 0.2, ridge push at saturation age over full slab pull. 0 = off
    float PlateThickeningAgeMy;        // Earth: 100, where the plate model stops thickening (ridge push and slab mass)
    float SlabSinkTimeMy;              // Earth: 20, time a slab takes to sink through the upper mantle. 0 = no memory
    float SlabFullLengthKm;            // Earth: 800, slab length down to the base of the upper mantle (full pull)

    float TrenchAnchorStrength;        // coupling of the overriding plate to the mantle across a trench. 0 = off
    float SubductionGuardAgeMy;        // probe only, 0 in every preset: younger ocean is not killed unless buried
    float TrenchPad0;
    float TrenchPad1;
};

// surface elevation change per km of crustal thickness for a given rock density
// parameterized on density so future per-cell lithology LUTs Just Work
internal float AiryLandFactor(in float crustDensity)
{
    const float mantle = max(ShapingConstants.MantleDensity, 1.0f);
    return max(mantle - crustDensity, 1.0f) / mantle;
}

internal float AirySubmergedFactor(in float crustDensity)
{
    const float denominator = max(ShapingConstants.MantleDensity - ShapingConstants.WaterDensity, 1.0f);
    return max(ShapingConstants.MantleDensity - crustDensity, 1.0f) / denominator;
}

internal float SedimentIsostasyFactor()
{
    const float denominator = max(ShapingConstants.MantleDensity - ShapingConstants.WaterDensity, 1.0f);
    return max(ShapingConstants.MantleDensity - ShapingConstants.SedimentDensity, 1.0f) / denominator;
}

// The elevation of bare ocean floor of an age, from the curve in ShapingConstants. The legacy preset gives
// max(-(2.6 + 0.345 sqrt(age)), -6), the curve of the reference.
internal float OceanFloorElevationKm(in float oceanAgeMy)
{
    // todo: parametrize this more based on the literature and what we can find in reference docs
    float depthKm = min(ShapingConstants.OceanRidgeDepthKm + ShapingConstants.OceanSubsidenceKm * sqrt(oceanAgeMy),
                        ShapingConstants.OceanMaxDepthKm);

    if (ShapingConstants.OceanPlateDepthKm > 0.0f && oceanAgeMy >= ShapingConstants.OceanPlateModelAgeMy)
    {
        depthKm = ShapingConstants.OceanPlateDepthKm -
                  ShapingConstants.OceanPlateRelaxKm * exp(-oceanAgeMy * ShapingConstants.OceanPlateRelaxPerMy);
    }

    const float sedimentTimeMy = max(ShapingConstants.OceanSedimentTimeMy, 1.0e-3f);
    const float sedimentKm = ShapingConstants.OceanSedimentMaxKm * (1.0f - exp(-oceanAgeMy / sedimentTimeMy));
    return SedimentIsostasyFactor() * sedimentKm - depthKm;
}

internal float ContinentalElevationFromThicknessKm(in float thicknessKm)
{
    const float deltaThickness = thicknessKm - ShapingConstants.ContinentalSeaLevelThicknessKm;
    if (deltaThickness >= 0.0f)
    {
        return deltaThickness * AiryLandFactor(ShapingConstants.ContinentalDensity);
    }
    else
    {
        return deltaThickness * AirySubmergedFactor(ShapingConstants.ContinentalDensity);
    }
}

internal float ContinentalThicknessFromElevationKm(in float elevationKm)
{
    if (elevationKm >= 0.0f)
    {
        return ShapingConstants.ContinentalSeaLevelThicknessKm +
               (elevationKm / AiryLandFactor(ShapingConstants.ContinentalDensity));
    }
    else
    {
        return ShapingConstants.ContinentalSeaLevelThicknessKm +
               (elevationKm / AirySubmergedFactor(ShapingConstants.ContinentalDensity));
    }
}

internal float OceanicElevationFromThicknessKm(in float thicknessKm, in float oceanAgeMy)
{
    const float baseDepthKm = OceanFloorElevationKm(oceanAgeMy);
    const float excessThicknessKm = thicknessKm - ShapingConstants.OceanicRefThicknessKm;
    const float subFactor = AirySubmergedFactor(ShapingConstants.OceanicDensity);
    const float excessToSeaLevelKm = max(-baseDepthKm, 0.0f) / subFactor;

    if (excessThicknessKm <= excessToSeaLevelKm)
    {
        return baseDepthKm + excessThicknessKm * subFactor;
    }
    else
    {
        return (excessThicknessKm - excessToSeaLevelKm) * AiryLandFactor(ShapingConstants.OceanicDensity);
    }
}

// The inverse of OceanicElevationFromThicknessKm.
internal float OceanicThicknessFromElevationKm(in float elevationKm, in float oceanAgeMy)
{
    const float baseDepthKm = OceanFloorElevationKm(oceanAgeMy);
    const float subFactor = AirySubmergedFactor(ShapingConstants.OceanicDensity);
    const float excessToSeaLevelKm = max(-baseDepthKm, 0.0f) / subFactor;

    if (elevationKm <= 0.0f && baseDepthKm < 0.0f)
    {
        return ShapingConstants.OceanicRefThicknessKm + (elevationKm - baseDepthKm) / subFactor;
    }

    return ShapingConstants.OceanicRefThicknessKm + excessToSeaLevelKm +
           max(elevationKm, 0.0f) / AiryLandFactor(ShapingConstants.OceanicDensity);
}

// The thickness after a surface elevation change of `elevationChangeKm`. The Airy factor changes at sea level,
// so the change goes through the elevation curve: a single factor would move a cell that crosses sea level, or
// sits on the other side of it, at the wrong rate (an emerged ocean island, a drowned continental shelf).
internal float ThicknessAfterElevationChangeKm(in bool isContinental,
                                               in float thicknessKm,
                                               in float oceanAgeMy,
                                               in float elevationChangeKm)
{
    if (isContinental)
    {
        return ContinentalThicknessFromElevationKm(ContinentalElevationFromThicknessKm(thicknessKm) + elevationChangeKm);
    }

    const float elevationKm = OceanicElevationFromThicknessKm(thicknessKm, oceanAgeMy);
    return OceanicThicknessFromElevationKm(elevationKm + elevationChangeKm, oceanAgeMy);
}

internal float BaseCrustElevationKm(in bool isContinental, in float birthTimeMy, in float timeMy)
{
    if (isContinental)
    {
        return ContinentalElevationFromThicknessKm(ShapingConstants.CratonThicknessKm);
    }

    return OceanFloorElevationKm(max(timeMy - birthTimeMy, 0.0f));
}

internal float TectonicCellElevationKm(in CrustFlagBits flags, in CrustStateData state, in float timeMy)
{
    const float thicknessKm = state.GetThickness();

    if (flags.IsContinental())
    {
        return ContinentalElevationFromThicknessKm(thicknessKm);
    }

    return OceanicElevationFromThicknessKm(thicknessKm, max(timeMy - state.GetBirth(), 0.0f));
}

// excess surface elevation about a normal baseline crust (km), keeps palettes and render relief + render
// plumes calibrated across different crustal types and oceanic ages (material presets, effectively)
internal float CrustExcessElevationKm(in CrustFlagBits flags, in CrustStateData state, in float timeMy)
{
    const float elevationKm = TectonicCellElevationKm(flags, state, timeMy);
    const float baseKm = BaseCrustElevationKm(flags.IsContinental(), state.GetBirth(), timeMy);
    return max(elevationKm - baseKm, 0.0f);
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
    FrontTypes.Store(where, frontState.GetSubduction());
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
    if (where == NoCell)
    {
        return { int2(-1, asint(asfloat(0x7f800000))) };
    }

    return { CellFronts.Load(where) };
}

internal void StoreCellState(uint where, int frontPoint, float distance)
{
    if (where == NoCell)
    {
        return;
    }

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
    const int previousTop = TileAllocator.Add(TileSlotTop, -1);

    if (previousTop <= 0)
    {
        TileAllocator.Add(TileSlotTop, 1);
        TileAllocator.Add(TileSlotOverflow, 1);
        return NoTile;
    }

    return uint(TileAllocator.Load(TileFreeBase + uint(previousTop - 1)));
}

internal uint ClaimTile(in uint entry)
{
    const uint mapped = TilePageTable.Load(entry);
    if (mapped != NoTile)
    {
        return mapped;
    }

    // Coalesce concurrent claims for the same page entry within the wave so at most one lane per wave
    // pops from FreeTiles for a given entry (avoids burning 32x transient tiles into ReturnedTiles).
    uint result = NoTile;
    bool pending = true;
    while (pending)
    {
        const uint activeEntry = WaveReadLaneFirst(entry);
        if (entry == activeEntry)
        {
            uint claimed = NoTile;
            if (WaveIsFirstLane())
            {
                const uint existing = TilePageTable.Load(activeEntry);
                if (existing != NoTile)
                {
                    claimed = existing;
                }
                else
                {
                    const uint freeTile = PopFreeTile();
                    if (freeTile != NoTile)
                    {
                        const uint winnerTile = TilePageTable.CompareExchange(activeEntry, NoTile, freeTile);
                        if (winnerTile == NoTile)
                        {
                            claimed = freeTile;
                        }
                        else
                        {
                            // another wave claimed the tile before us, release pass pushes the free tile back onto the stack
                            const int returnSlot = TileAllocator.Add(TileSlotReturned, 1);
                            TileAllocator.Store(TileFreeBase + StepParams.PoolTiles + uint(returnSlot), int(freeTile));
                            claimed = winnerTile;
                        }
                    }
                }
            }

            result = WaveReadLaneFirst(claimed);
            pending = false;
        }
    }

    return result;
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

// Translates a logical flat index (PlateCellIndex, e.g. from LiveCell) into a paged read address.
internal uint PlateCellReadAddressFromFlat(in uint flattened, in uint pointCount)
{
    const uint plate = PlateOfFlatCell(flattened, pointCount);
    const uint cell = flattened - plate * pointCount;
    return PlateCellReadAddress(plate, cell, pointCount);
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

// Tons of entrypoints read this, and it's bound as a storage buffer in almost
// every case: Use a wave broadcasting read to avoid having every thread in the
// wave perform the load, since this doesn't seem to be scalarizing as expected
internal uint LoadPlateLiveOffset(uniform uint plate_count)
{
    return WaveReadLaneFirst(LiveCellIn.Load(plate_count));
}

internal uint LoadLiveCell(uint slot)
{
    return LiveCellIn.Load(LiveOffsetHeaderWords + slot);
}
