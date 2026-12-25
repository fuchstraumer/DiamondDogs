implementing ClimateSphere;

// =============================================================================
// GPU Insolation Projection, Stommel Ocean Circulation, and EBM Assembly
// =============================================================================
// Fragment included by ClimateSphere.slang (imports SolverReductions, SolverDoubleFloat).
// All month-major buffers use index `month * CellCount + cell` (month in 0..11).
// Zero shaderFloat64, zero float atomics (100% WebGPU-safe), no ConstantBuffer named Params.

struct ClimateEnergyWindsUniforms
{
    uint CellCount;
    uint RingCount;
    uint PartialCount;
    uint MonthIndex;

    uint Flags;             // bit 0: PinFirstCell, bit 1: TidalLock, bit 2: HasOcean, bit 3: HasWinds, bit 4: IceStartCold
    uint BandCount;
    uint IslandCount;
    uint ActiveIslandId;

    float RadiusM;
    float CellAreaM2;
    float DxM;
    float RotationRateRadS;

    float SurfacePressurePa;
    float GreenhouseA;
    float OlrB;
    float RelHumidity;

    float BaseDiffusivity;
    float DryDiffusivityForMoist;
    float OceanMixedLayerM;
    float LandHeatCapJPerM2K;

    float ShallowLakeM;
    float DiffusivityScale;
    float DiffusivityCap;
    float FrictionR;

    float HadleyWidthDeg;
    float ItczSigmaBins;
    float Harmonic;
    float AlbedoRelax;

    uint UseMoistD;
    int ItczRadius;
    float LandAlbedo;
    float IceAlbedo;

    float OmegaOrbRadS;
    float GravityMS2;
    float RhoAirKgM3;
    float SpecificHeatCp;

    float WaterAirMolarRatio;
    float LapseRateKPerKm;
    float ReferenceTempK;
    float ThermalLowPaPerK;

    float ObliquityDeg;
    float ScaleHeightM;
    float DryLapseRateKPerKm;
    float EadyThermalWindCoeff;

    float GasConstantRd;
    float PadWind0;
    float PadWind1;
    float PadWind2;
};

internal static const uint k_EwFlagPinFirstCell = 1u;
internal static const uint k_EwFlagTidalLock = 2u;
internal static const uint k_EwFlagHasOcean = 4u;
internal static const uint k_EwFlagHasWinds = 8u;
internal static const uint k_EwFlagIceStartCold = 16u;

internal static const uint k_EwMonths = 12u;
internal static const uint k_EwLonBins = 72u;
internal static const float k_EwPi = 3.14159265358979323846f;
internal static const float k_EwTwoPi = 6.28318530717958647692f;
internal static const float k_EwHalfPi = 1.57079632679489661923f;
internal static const float k_EwRadToDeg = 57.2957795130823208768f;
internal static const float k_EwDegToRad = 0.01745329251994329577f;
internal static const float k_EwSqrt2 = 1.41421356237309504880f;
internal static const float k_EwStefanBoltzmann = 5.670374419e-8f;
internal static const float k_EwTropopauseScaleFactor = 1.6f;
internal static const float k_EwNominalTauLw = 1.0f;
internal static const float k_EwDragCoeff = 1.0e-3f;
internal static const float k_EwDragLand = 4.0e-3f;
internal static const float k_EwRhoOcean = 1025.0f;
internal static const float k_EwRhoWater = 1025.0f;
internal static const float k_EwCpWater = 3990.0f;
internal static const float k_EwLv = 2.5e6f;
internal static const float k_EwEkmanFriction = 2.5e-5f;
internal static const float k_EwSecondsPerDay = 86400.0f;
internal static const float k_EwMaxChannelVelMS = 0.3f;
internal static const float k_EwRefDepthM = 500.0f;
internal static const float k_EwAlphaAdv = 0.2f;
internal static const float k_EwAlphaGyre = 0.5f;
internal static const float k_EwUpwellDeltaT = 5.5f;
internal static const float k_EwMaxUpwellEffMS = 5.0f / 86400.0f;
internal static const float k_EwMaxUpwellCoolWM2 = 150.0f;
internal static const float k_EwAlbedoOcean = 0.257f;
internal static const float k_EwLandFreezeC = 0.0f;
internal static const float k_EwSeaIceFreezeC = -1.8f;
internal static const float k_EwEpsOcean = 1.0f / (0.5f * 86400.0f);
internal static const float k_EwEpsLand = 1.0f / (0.25f * 86400.0f);
internal static const float k_EwMaxWindSpeedMS = 35.0f;
internal static const float k_EwMaxAnomSpeedMS = 18.0f;
internal static const float k_EwMseSoftScale = 1000.0f;
internal static const float k_EwRv = 461.5f;
internal static const float k_EwKelvinOffset = 273.15f;

ConstantBuffer<ClimateEnergyWindsUniforms> EwUniforms;

// Static planet geometry (uploaded once per planet).
StructuredBuffer<float4> EwCellDirSinLatIn;    // (dirX, dirY, dirZ, sinLat)
StructuredBuffer<float4> EwCellBasisEastIn;     // (eastX, eastY, eastZ, cosLat)
StructuredBuffer<float4> EwCellBasisNorthIn;    // (northX, northY, northZ, elevKm)
StructuredBuffer<uint> EwCellRingIdxIn;
StructuredBuffer<uint> EwCellMaskFlagsIn;       // bit 0: ConnectedOcean, bit 1: FloodedLake, bit 2: StommelOcean
StructuredBuffer<int> EwIslandIdIn;             // -1 ocean, 0 largest, 1..K islands
StructuredBuffer<uint4> EwEdgeNbrIn;
StructuredBuffer<float4> EwEdgeLenMIn;
StructuredBuffer<uint4> EwLapNbr03In;
StructuredBuffer<uint4> EwLapNbr47In;
StructuredBuffer<float4> EwLapGeom03In;
StructuredBuffer<float4> EwLapGeom47In;

// Precomputed ring & longitude bin lookup tables (uploaded once per planet).
StructuredBuffer<float> EwRingW0In;             // [ring * 12 + m]
StructuredBuffer<float> EwRingW1ReIn;           // [ring * 12 + m]
StructuredBuffer<float> EwRingW1ImIn;           // [ring * 12 + m]
StructuredBuffer<float> EwRingW2ReIn;           // [ring * 12 + m]
StructuredBuffer<float> EwRingW2ImIn;           // [ring * 12 + m]
StructuredBuffer<float> EwTidalQIn;             // [cell]
StructuredBuffer<uint> EwRingStartIn;           // [ring + 1]
StructuredBuffer<uint> EwRingCellsIn;           // [cell]
StructuredBuffer<float> EwRingSinLatIn;         // [ring]
StructuredBuffer<uint> EwLonBinStartIn;         // [73]
StructuredBuffer<uint> EwLonBinCellsIn;         // [cell]
StructuredBuffer<float2> EwCellLonFracLatIn;    // (binFrac, latDeg)

// Energy and winds intermediate & Picard state buffers.
[ls_resource_tags("SameAs:EwAlbedoMonthly")]
StructuredBuffer<float> EwAlbedoMonthlyIn;
[ls_resource_tags("SameAs:EwAlbedoMonthly")]
RWStructuredBuffer<float> EwAlbedoMonthlyRW;

[ls_resource_tags("SameAs:EwF0")]
StructuredBuffer<float> EwF0In;
[ls_resource_tags("Access:WriteOnly SameAs:EwF0")]
RWStructuredBuffer<float> EwF0Out;
[ls_resource_tags("SameAs:EwF1")]
StructuredBuffer<float2> EwF1In;
[ls_resource_tags("Access:WriteOnly SameAs:EwF1")]
RWStructuredBuffer<float2> EwF1Out;
[ls_resource_tags("SameAs:EwF2")]
StructuredBuffer<float2> EwF2In;
[ls_resource_tags("Access:WriteOnly SameAs:EwF2")]
RWStructuredBuffer<float2> EwF2Out;

[ls_resource_tags("SameAs:EwT0")]
StructuredBuffer<float> EwT0In;
[ls_resource_tags("Access:WriteOnly SameAs:EwT0")]
RWStructuredBuffer<float> EwT0Out;
[ls_resource_tags("SameAs:EwT1")]
StructuredBuffer<float2> EwT1In;
[ls_resource_tags("Access:WriteOnly SameAs:EwT1")]
RWStructuredBuffer<float2> EwT1Out;
[ls_resource_tags("SameAs:EwT2")]
StructuredBuffer<float2> EwT2In;
[ls_resource_tags("Access:WriteOnly SameAs:EwT2")]
RWStructuredBuffer<float2> EwT2Out;

[ls_resource_tags("SameAs:EwCellD")]
StructuredBuffer<float> EwCellDIn;
[ls_resource_tags("Access:WriteOnly SameAs:EwCellD")]
RWStructuredBuffer<float> EwCellDOut;
[ls_resource_tags("SameAs:EwHeatCap")]
StructuredBuffer<float> EwHeatCapIn;
[ls_resource_tags("Access:WriteOnly SameAs:EwHeatCap")]
RWStructuredBuffer<float> EwHeatCapOut;

[ls_resource_tags("SameAs:EwWindStress")]
StructuredBuffer<float2> EwWindStressIn;
[ls_resource_tags("Access:WriteOnly SameAs:EwWindStress")]
RWStructuredBuffer<float2> EwWindStressOut;
[ls_resource_tags("SameAs:EwEkman")]
StructuredBuffer<float2> EwEkmanIn;
[ls_resource_tags("Access:WriteOnly SameAs:EwEkman")]
RWStructuredBuffer<float2> EwEkmanOut;
[ls_resource_tags("SameAs:EwGyreVel")]
StructuredBuffer<float2> EwGyreVelIn;
[ls_resource_tags("Access:WriteOnly SameAs:EwGyreVel")]
RWStructuredBuffer<float2> EwGyreVelOut;
[ls_resource_tags("SameAs:EwUpwellingMS")]
StructuredBuffer<float> EwUpwellingMSIn;
[ls_resource_tags("Access:WriteOnly SameAs:EwUpwellingMS")]
RWStructuredBuffer<float> EwUpwellingMSOut;
[ls_resource_tags("SameAs:EwUpwellRhs")]
StructuredBuffer<float> EwUpwellRhsIn;
[ls_resource_tags("Access:WriteOnly SameAs:EwUpwellRhs")]
RWStructuredBuffer<float> EwUpwellRhsOut;
[ls_resource_tags("SameAs:EwUpwellReturnW")]
StructuredBuffer<float> EwUpwellReturnWIn;
[ls_resource_tags("Access:WriteOnly SameAs:EwUpwellReturnW")]
RWStructuredBuffer<float> EwUpwellReturnWOut;
[ls_resource_tags("SameAs:EwUpwellSums")]
StructuredBuffer<float2> EwUpwellSumsIn;
[ls_resource_tags("Access:WriteOnly SameAs:EwUpwellSums")]
RWStructuredBuffer<float2> EwUpwellSumsOut;
[ls_resource_tags("Access:WriteOnly SameAs:EwPartialF4")]
RWStructuredBuffer<float4> EwPartialF4Out;
[ls_resource_tags("SameAs:EwPartialF4")]
StructuredBuffer<float4> EwPartialF4In;

[ls_resource_tags("SameAs:EwTempSlMonthly")]
StructuredBuffer<float> EwTempSlMonthlyIn;
[ls_resource_tags("Access:WriteOnly SameAs:EwTempSlMonthly")]
RWStructuredBuffer<float> EwTempSlMonthlyOut;
[ls_resource_tags("SameAs:EwAnnualWind")]
RWStructuredBuffer<float2> EwAnnualWindRW;
[ls_resource_tags("SameAs:EwAnnualWind")]
StructuredBuffer<float2> EwAnnualWindIn;
[ls_resource_tags("SameAs:EwPressure")]
StructuredBuffer<float> EwPressureIn;
[ls_resource_tags("Access:WriteOnly SameAs:EwPressure")]
RWStructuredBuffer<float> EwPressureOut;
[ls_resource_tags("SameAs:EwRingMeanT")]
StructuredBuffer<float> EwRingMeanTIn;
[ls_resource_tags("Access:WriteOnly SameAs:EwRingMeanT")]
RWStructuredBuffer<float> EwRingMeanTOut;
[ls_resource_tags("SameAs:EwRawItcz")]
StructuredBuffer<float> EwRawItczIn;
[ls_resource_tags("Access:WriteOnly SameAs:EwRawItcz")]
RWStructuredBuffer<float> EwRawItczOut;
[ls_resource_tags("SameAs:EwSmoothItcz")]
StructuredBuffer<float> EwSmoothItczIn;
[ls_resource_tags("Access:WriteOnly SameAs:EwSmoothItcz")]
RWStructuredBuffer<float> EwSmoothItczOut;
[ls_resource_tags("SameAs:EwRingZonalTauV")]
StructuredBuffer<float2> EwRingZonalTauVIn;
[ls_resource_tags("Access:WriteOnly SameAs:EwRingZonalTauV")]
RWStructuredBuffer<float2> EwRingZonalTauVOut;
[ls_resource_tags("SameAs:EwRingRawTauMean")]
StructuredBuffer<float> EwRingRawTauMeanIn;
[ls_resource_tags("Access:WriteOnly SameAs:EwRingRawTauMean")]
RWStructuredBuffer<float> EwRingRawTauMeanOut;
[ls_resource_tags("SameAs:EwAnnualZonalWind")]
StructuredBuffer<float4> EwAnnualZonalWindIn;   // (ringMeanE, ringMeanN, oceanEqMeanE, oceanEqMeanN)
[ls_resource_tags("Access:WriteOnly SameAs:EwAnnualZonalWind")]
RWStructuredBuffer<float4> EwAnnualZonalWindOut;
[ls_resource_tags("SameAs:EwRawStress")]
StructuredBuffer<float2> EwRawStressIn;
[ls_resource_tags("Access:WriteOnly SameAs:EwRawStress")]
RWStructuredBuffer<float2> EwRawStressOut;
[ls_resource_tags("SameAs:EwAnnualSurfaceTau")]
RWStructuredBuffer<float2> EwAnnualSurfaceTauRW;
[ls_resource_tags("SameAs:EwWindScalars")]
StructuredBuffer<float4> EwWindScalarsIn;       // (hadleyEffDeg, globalMeanT, meanIceFrac, maxTempC/torqueDelta)
[ls_resource_tags("SameAs:EwWindScalars")]
RWStructuredBuffer<float4> EwWindScalarsRW;
[ls_resource_tags("SameAs:EwStommelCombine")]
StructuredBuffer<float> EwStommelCoeffIn;       // 12 island coefficients
[ls_resource_tags("Access:WriteOnly SameAs:EwItczMonthly")]
RWStructuredBuffer<float> EwItczMonthlyOut;     // [month * CellCount + cell]

// Shared Thermal/Winds/Ocean -> Moisture GPU Buffer Contract (month-major m * N + i).
[ls_resource_tags("SameAs:MonthlyTempC")]
StructuredBuffer<float> MonthlyTempCIn;
[ls_resource_tags("Access:WriteOnly SameAs:MonthlyTempC")]
RWStructuredBuffer<float> MonthlyTempCOut;
[ls_resource_tags("Access:WriteOnly SameAs:MonthlyWindEast")]
RWStructuredBuffer<float> MonthlyWindEastOut;
[ls_resource_tags("Access:WriteOnly SameAs:MonthlyWindNorth")]
RWStructuredBuffer<float> MonthlyWindNorthOut;
[ls_resource_tags("Access:WriteOnly SameAs:MonthlySeaIce")]
RWStructuredBuffer<float> MonthlySeaIceOut;
[ls_resource_tags("SameAs:SeaIceFrac")]
StructuredBuffer<float> SeaIceFracIn;
[ls_resource_tags("Access:WriteOnly SameAs:SeaIceFrac")]
RWStructuredBuffer<float> SeaIceFracOut;
[ls_resource_tags("Access:WriteOnly SameAs:UpwellingMDay")]
RWStructuredBuffer<float> UpwellingMDayOut;
[ls_resource_tags("SameAs:StommelPsi")]
StructuredBuffer<float> StommelPsiIn;
[ls_resource_tags("SameAs:StommelPsi")]
RWStructuredBuffer<float> StommelPsiRW;
[ls_resource_tags("Access:WriteOnly SameAs:TempMeanC")]
RWStructuredBuffer<float> TempMeanCOut;
[ls_resource_tags("Access:WriteOnly SameAs:TempAmpC")]
RWStructuredBuffer<float> TempAmpCOut;

// Stommel island basis bank [12 * CellCount] (stored once on A3, reused on A9).
[ls_resource_tags("SameAs:EwStommelBasis")]
StructuredBuffer<float> EwStommelBasisIn;
[ls_resource_tags("SameAs:EwStommelBasis")]
RWStructuredBuffer<float> EwStommelBasisRW;

internal float2 EwWorkgroupSumFloat2(float2 value, uint gtid)
{
    const float sx = SolverWorkgroupSumFloat(value.x, gtid);
    GroupMemoryBarrierWithGroupSync();
    const float sy = SolverWorkgroupSumFloat(value.y, gtid);
    return float2(sx, sy);
}

internal float4 EwWorkgroupSumFloat4(float4 value, uint gtid)
{
    const float sx = SolverWorkgroupSumFloat(value.x, gtid);
    GroupMemoryBarrierWithGroupSync();
    const float sy = SolverWorkgroupSumFloat(value.y, gtid);
    GroupMemoryBarrierWithGroupSync();
    const float sz = SolverWorkgroupSumFloat(value.z, gtid);
    GroupMemoryBarrierWithGroupSync();
    const float sw = SolverWorkgroupSumFloat(value.w, gtid);
    return float4(sx, sy, sz, sw);
}

internal bool EwIsConnectedOcean(uint flags)
{
    return (flags & 1u) != 0u;
}

internal bool EwIsFloodedLake(uint flags)
{
    return (flags & 2u) != 0u;
}

internal bool EwIsStommelOcean(uint flags)
{
    return (flags & 4u) != 0u;
}

internal bool EwIsIceFreeOcean(uint cell)
{
    return EwIsConnectedOcean(EwCellMaskFlagsIn[cell]) && SeaIceFracIn[cell] < 0.5f;
}

internal float EwSaturationVaporPressurePa(float temp_c)
{
    return 611.2f * exp((17.67f * temp_c) / (temp_c + 243.5f));
}

internal float EwSaturationSpecificHumidity(float temp_c, float pressure_pa, float molar_ratio)
{
    const float tClamped = clamp(temp_c, -80.0f, 60.0f);
    return molar_ratio * EwSaturationVaporPressurePa(tClamped) / max(pressure_pa, 100.0f);
}

internal float EwDqStarDT(float temp_k, float pressure_pa, float molar_ratio)
{
    const float qStar = molar_ratio * EwSaturationVaporPressurePa(temp_k - k_EwKelvinOffset) / max(pressure_pa, 100.0f);
    return qStar * k_EwLv / (k_EwRv * temp_k * temp_k);
}

internal float3 EwComputeEdgeOutwardUnit(uint cell, uint neighbor)
{
    const float3 chord = EwCellDirSinLatIn[neighbor].xyz - EwCellDirSinLatIn[cell].xyz;
    const float east = dot(chord, EwCellBasisEastIn[cell].xyz);
    const float north = dot(chord, EwCellBasisNorthIn[cell].xyz);
    const float len = sqrt(east * east + north * north);

    if (len <= 1e-12f)
    {
        return float3(0.0f, 0.0f, EwUniforms.DxM);
    }

    return float3(east / len, north / len, len * EwUniforms.RadiusM);
}

internal float EwInterpolateItczDeg(float bin_frac)
{
    const float binFloor = floor(bin_frac);
    const float frac = bin_frac - binFloor;
    const int b0 = ((int(binFloor) % int(k_EwLonBins)) + int(k_EwLonBins)) % int(k_EwLonBins);
    const int b1 = (b0 + 1) % int(k_EwLonBins);
    const float itcz0 = EwSmoothItczIn[uint(b0)];
    const float itcz1 = EwSmoothItczIn[uint(b1)];
    return itcz0 + frac * (itcz1 - itcz0);
}

internal float2 EwTangentDivergence(uint cell, StructuredBuffer<float2> vec_in, bool zero_flux_coast)
{
    const float2 v0 = vec_in[cell];
    const uint4 nbrs = EwEdgeNbrIn[cell];
    const float4 lens = EwEdgeLenMIn[cell];
    float fluxSum = 0.0f;

    [unroll]
    for (uint e = 0u; e < 4u; ++e)
    {
        const uint nb = nbrs[e];

        if (zero_flux_coast && !EwIsConnectedOcean(EwCellMaskFlagsIn[nb]))
        {
            continue;
        }

        const float2 vNb = vec_in[nb];
        const float2 mid = 0.5f * (v0 + vNb);
        const float3 unit = EwComputeEdgeOutwardUnit(cell, nb);
        fluxSum += (mid.x * unit.x + mid.y * unit.y) * lens[e];
    }

    return float2(fluxSum / EwUniforms.CellAreaM2, 0.0f);
}

// =============================================================================
// 0. Initial Picard state & zonal pressure (A2)
// =============================================================================
[shader("compute")]
[numthreads(256, 1, 1)]
void EwInitStateCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= EwUniforms.CellCount)
    {
        return;
    }

    const uint n = EwUniforms.CellCount;
    const bool isOcean = EwIsConnectedOcean(EwCellMaskFlagsIn[i]);
    const bool iceCold = (EwUniforms.Flags & k_EwFlagIceStartCold) != 0u;
    const float iceFreeAlbedo = isOcean ? k_EwAlbedoOcean : EwUniforms.LandAlbedo;
    const float initAlbedo = iceCold ? EwUniforms.IceAlbedo : iceFreeAlbedo;

    [unroll]
    for (uint m = 0u; m < k_EwMonths; ++m)
    {
        EwAlbedoMonthlyRW[m * n + i] = initAlbedo;
    }

    SeaIceFracOut[i] = iceCold ? 1.0f : 0.0f;
    EwT0Out[i] = 15.0f;
    EwT1Out[i] = float2(0.0f, 0.0f);
    EwT2Out[i] = float2(0.0f, 0.0f);
}

// =============================================================================
// 1. Insolation projection (12 x 5 per-ring weight table)
// =============================================================================
[shader("compute")]
[numthreads(256, 1, 1)]
void InsolationProjectCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= EwUniforms.CellCount)
    {
        return;
    }

    const uint n = EwUniforms.CellCount;

    if ((EwUniforms.Flags & k_EwFlagTidalLock) != 0u)
    {
        float meanAlbedo = 0.0f;

        for (uint m = 0u; m < k_EwMonths; ++m)
        {
            meanAlbedo += EwAlbedoMonthlyIn[m * n + i];
        }

        meanAlbedo /= 12.0f;
        const float coalbedo = clamp(1.0f - meanAlbedo, 0.0f, 1.0f);
        EwF0Out[i] = EwTidalQIn[i] * coalbedo;
        EwF1Out[i] = float2(0.0f, 0.0f);
        EwF2Out[i] = float2(0.0f, 0.0f);
        return;
    }

    const uint rBase = EwCellRingIdxIn[i] * k_EwMonths;
    float f0 = 0.0f;
    float f1Re = 0.0f;
    float f1Im = 0.0f;
    float f2Re = 0.0f;
    float f2Im = 0.0f;

    [unroll]
    for (uint m = 0u; m < k_EwMonths; ++m)
    {
        const float coalbedo = 1.0f - clamp(EwAlbedoMonthlyIn[m * n + i], 0.0f, 1.0f);
        const uint rm = rBase + m;
        f0 += EwRingW0In[rm] * coalbedo;
        f1Re += EwRingW1ReIn[rm] * coalbedo;
        f1Im += EwRingW1ImIn[rm] * coalbedo;
        f2Re += EwRingW2ReIn[rm] * coalbedo;
        f2Im += EwRingW2ImIn[rm] * coalbedo;
    }

    EwF0Out[i] = f0;
    EwF1Out[i] = float2(f1Re, f1Im);
    EwF2Out[i] = float2(f2Re, f2Im);
}

// =============================================================================
// 2. Stommel ocean circulation: wind stress, Ekman, curl RHS, assembly, gyre
// =============================================================================
[shader("compute")]
[numthreads(256, 1, 1)]
void StommelWindStressEkmanCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= EwUniforms.CellCount)
    {
        return;
    }

    if (!EwIsConnectedOcean(EwCellMaskFlagsIn[i]))
    {
        EwWindStressOut[i] = float2(0.0f, 0.0f);
        EwEkmanOut[i] = float2(0.0f, 0.0f);
        return;
    }

    const float2 w = EwAnnualWindIn[i];
    const float speed = sqrt(w.x * w.x + w.y * w.y);
    const float2 tau = (EwUniforms.RhoAirKgM3 * k_EwDragCoeff * speed) * w;
    EwWindStressOut[i] = tau;

    const float f = 2.0f * EwUniforms.RotationRateRadS * EwCellDirSinLatIn[i].w;
    const float denom = k_EwRhoOcean * (k_EwEkmanFriction * k_EwEkmanFriction + f * f);
    EwEkmanOut[i] = float2((k_EwEkmanFriction * tau.x + f * tau.y) / denom,
                           (k_EwEkmanFriction * tau.y - f * tau.x) / denom);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void StommelCurlAndUpwellCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= EwUniforms.CellCount)
    {
        return;
    }

    const uint flags = EwCellMaskFlagsIn[i];

    if (EwIsConnectedOcean(flags))
    {
        const float wE = EwTangentDivergence(i, EwEkmanIn, true).x;
        EwUpwellingMSOut[i] = wE;
        UpwellingMDayOut[i] = wE * k_EwSecondsPerDay;
    }
    else
    {
        EwUpwellingMSOut[i] = 0.0f;
        UpwellingMDayOut[i] = 0.0f;
    }

    if (!EwIsStommelOcean(flags) || (((EwUniforms.Flags & k_EwFlagPinFirstCell) != 0u) && i == 0u))
    {
        ScalarOuterBOut[i] = 0.0f;
        ScalarOuterXRW[i] = float2(0.0f, 0.0f);
        return;
    }

    const uint4 nbrs = EwEdgeNbrIn[i];
    const float4 lens = EwEdgeLenMIn[i];
    const float2 tau0 = EwWindStressIn[i];
    const float2 c0 = float2(tau0.y, -tau0.x);
    float fluxSum = 0.0f;

    [unroll]
    for (uint e = 0u; e < 4u; ++e)
    {
        const uint nb = nbrs[e];
        const float2 tauNb = EwWindStressIn[nb];
        const float2 cNb = float2(tauNb.y, -tauNb.x);
        const float2 mid = 0.5f * (c0 + cNb);
        const float3 unit = EwComputeEdgeOutwardUnit(i, nb);
        fluxSum += (mid.x * unit.x + mid.y * unit.y) * lens[e];
    }

    const float curl = fluxSum / EwUniforms.CellAreaM2;
    const float rowScale = EwUniforms.CellAreaM2 / max(EwUniforms.FrictionR, 1e-12f);
    ScalarOuterBOut[i] = (curl / k_EwRhoOcean) * rowScale;
    ScalarOuterXRW[i] = float2(0.0f, 0.0f);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void StommelAssembleCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= EwUniforms.CellCount)
    {
        return;
    }

    const uint flags = EwCellMaskFlagsIn[i];
    const bool pinFirst = ((EwUniforms.Flags & k_EwFlagPinFirstCell) != 0u) && (i == 0u);
    const bool isOcean = EwIsStommelOcean(flags);

    if (!isOcean || pinFirst)
    {
        ScalarDiagOut[i] = 1.0f;
        Nbr03Out[i] = uint4(i, i, i, i);
        Nbr47Out[i] = uint4(i, i, i, i);
        ScalarOff03Out[i] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        ScalarOff47Out[i] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        ActiveMaskOut[i] = pinFirst ? 1u : 0u;
        return;
    }

    const uint4 lNbr03 = EwLapNbr03In[i];
    const uint4 lNbr47 = EwLapNbr47In[i];
    const float4 lGeom03 = EwLapGeom03In[i];
    const float4 lGeom47 = EwLapGeom47In[i];
    const float rowScale = EwUniforms.CellAreaM2 / max(EwUniforms.FrictionR, 1e-12f);
    const float scale = EwUniforms.FrictionR * rowScale;

    float4 off03 = -scale * lGeom03;
    float4 off47 = -scale * lGeom47;
    float diag = dot(scale * lGeom03, float4(1.0f, 1.0f, 1.0f, 1.0f))
        + dot(scale * lGeom47, float4(1.0f, 1.0f, 1.0f, 1.0f));

    // Upwind beta * dpsi/dx mapped onto matching LapNbr slots.
    const float twoOmegaOverR = 2.0f * EwUniforms.RotationRateRadS / max(EwUniforms.RadiusM, 1.0f);
    const float beta = twoOmegaOverR * EwCellBasisEastIn[i].w;
    const uint4 edgeNbr = EwEdgeNbrIn[i];
    float dxArr[4];
    float dyArr[4];
    float wArr[4];
    float a00 = 0.0f;
    float a01 = 0.0f;
    float a11 = 0.0f;

    [unroll]
    for (uint e = 0u; e < 4u; ++e)
    {
        const float3 unit = EwComputeEdgeOutwardUnit(i, edgeNbr[e]);
        const float dx = unit.x * unit.z;
        const float dy = unit.y * unit.z;
        const float w = 1.0f / max(unit.z * unit.z, 1.0f);
        dxArr[e] = dx;
        dyArr[e] = dy;
        wArr[e] = w;
        a00 += w * dx * dx;
        a01 += w * dx * dy;
        a11 += w * dy * dy;
    }

    const float det = a00 * a11 - a01 * a01;

    if (det > 1e-18f)
    {
        [unroll]
        for (uint e = 0u; e < 4u; ++e)
        {
            const float gradCoeff = (a11 * dxArr[e] - a01 * dyArr[e]) * wArr[e] / det;
            const float c = beta * gradCoeff * rowScale;

            if (c >= 0.0f)
            {
                continue;
            }

            const float upwindC = 2.0f * c;
            const uint nb = edgeNbr[e];
            bool found = false;

            [unroll]
            for (uint s = 0u; s < 4u; ++s)
            {
                if (!found && lNbr03[s] == nb)
                {
                    off03[s] += upwindC;
                    diag -= upwindC;
                    found = true;
                }
            }

            [unroll]
            for (uint s = 0u; s < 4u; ++s)
            {
                if (!found && lNbr47[s] == nb)
                {
                    off47[s] += upwindC;
                    diag -= upwindC;
                    found = true;
                }
            }
        }
    }

    ScalarDiagOut[i] = diag;
    Nbr03Out[i] = lNbr03;
    Nbr47Out[i] = lNbr47;
    ScalarOff03Out[i] = off03;
    ScalarOff47Out[i] = off47;
    ActiveMaskOut[i] = 1u;
}

// Copies solved psi0 from ScalarOuterX into StommelPsi (masked to Stommel ocean).
[shader("compute")]
[numthreads(256, 1, 1)]
void StommelCopyPsi0CS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= EwUniforms.CellCount)
    {
        return;
    }

    const float2 v = ScalarOuterXIn[i];
    StommelPsiRW[i] = EwIsStommelOcean(EwCellMaskFlagsIn[i]) ? (v.x + v.y) : 0.0f;
}

// Writes Dirichlet lift (pk = 1.0 on ActiveIslandId) into ScalarOuterXRW & ScalarOuterBOut.
[shader("compute")]
[numthreads(256, 1, 1)]
void StommelInitBasisCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= EwUniforms.CellCount)
    {
        return;
    }

    const float v = (EwIslandIdIn[i] == int(EwUniforms.ActiveIslandId)) ? 1.0f : 0.0f;
    ScalarOuterXRW[i] = float2(v, 0.0f);
    ScalarOuterBOut[i] = v;
}

// Stores solved island basis pk into EwStommelBasisRW[(ActiveIslandId - 1) * N + i].
[shader("compute")]
[numthreads(256, 1, 1)]
void StommelStoreBasisCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= EwUniforms.CellCount)
    {
        return;
    }

    const uint slot = (EwUniforms.ActiveIslandId - 1u) * EwUniforms.CellCount + i;
    const float2 v = ScalarOuterXIn[i];
    EwStommelBasisRW[slot] = v.x + v.y;
}

// Combines cached island basis solutions into StommelPsiRW (which starts with psi0).
[shader("compute")]
[numthreads(256, 1, 1)]
void StommelCombineBasisCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= EwUniforms.CellCount)
    {
        return;
    }

    if (!EwIsStommelOcean(EwCellMaskFlagsIn[i]))
    {
        StommelPsiRW[i] = 0.0f;
        return;
    }

    float psi = StommelPsiRW[i];
    const uint n = EwUniforms.CellCount;
    const uint count = EwUniforms.IslandCount;

    for (uint k = 0u; k < count; ++k)
    {
        psi += EwStommelCoeffIn[k] * EwStommelBasisIn[k * n + i];
    }

    StommelPsiRW[i] = psi;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void OceanVelUpwellCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= EwUniforms.CellCount)
    {
        return;
    }

    const uint flags = EwCellMaskFlagsIn[i];

    if (!EwIsConnectedOcean(flags))
    {
        EwGyreVelOut[i] = float2(0.0f, 0.0f);
        UpwellingMDayOut[i] = 0.0f;
        return;
    }

    float gEast = 0.0f;
    float gNorth = 0.0f;

    if (EwIsStommelOcean(flags))
    {
        const float f0 = StommelPsiIn[i];
        const uint4 nbrs = EwEdgeNbrIn[i];
        float a00 = 0.0f;
        float a01 = 0.0f;
        float a11 = 0.0f;
        float b0 = 0.0f;
        float b1 = 0.0f;

        [unroll]
        for (uint e = 0u; e < 4u; ++e)
        {
            const uint nb = nbrs[e];
            const float3 unit = EwComputeEdgeOutwardUnit(i, nb);
            const float dx = unit.x * unit.z;
            const float dy = unit.y * unit.z;
            const float df = StommelPsiIn[nb] - f0;
            const float w = 1.0f / max(unit.z * unit.z, 1.0f);
            a00 += w * dx * dx;
            a01 += w * dx * dy;
            a11 += w * dy * dy;
            b0 += w * dx * df;
            b1 += w * dy * df;
        }

        const float det = a00 * a11 - a01 * a01;

        if (det > 1e-18f)
        {
            gEast = (a11 * b0 - a01 * b1) / det;
            gNorth = (-a01 * b0 + a00 * b1) / det;
        }
    }

    const float ve = -gNorth;
    const float vn = gEast;
    const float speed = sqrt(ve * ve + vn * vn);
    const float maxTransport = k_EwMaxChannelVelMS * k_EwRefDepthM;
    const float scale = (speed > maxTransport && speed > 1e-12f) ? (maxTransport / speed) : 1.0f;
    EwGyreVelOut[i] = float2(ve * scale, vn * scale);
    UpwellingMDayOut[i] = EwUpwellingMSIn[i] * k_EwSecondsPerDay;
}

// =============================================================================
// 3. EBM diffusivity, heat capacity, energy-conserving upwelling, assembly
// =============================================================================
[shader("compute")]
[numthreads(256, 1, 1)]
void EbmDiffHeatCapCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= EwUniforms.CellCount)
    {
        return;
    }

    float dVal = (EwUniforms.UseMoistD != 0u) ? EwUniforms.DryDiffusivityForMoist : EwUniforms.BaseDiffusivity;

    if (EwUniforms.UseMoistD != 0u)
    {
        const float tempK = clamp(EwT0In[i] + k_EwKelvinOffset, 200.0f, 360.0f);
        const float dqDt = EwDqStarDT(tempK, EwUniforms.SurfacePressurePa, EwUniforms.WaterAirMolarRatio);
        const float moistFactor = (k_EwLv * EwUniforms.RelHumidity / EwUniforms.SpecificHeatCp) * dqDt;
        dVal *= (1.0f + max(0.0f, moistFactor));
    }

    EwCellDOut[i] = clamp(dVal * EwUniforms.DiffusivityScale, 0.05f, EwUniforms.DiffusivityCap);

    const uint flags = EwCellMaskFlagsIn[i];
    const float cLand = EwUniforms.LandHeatCapJPerM2K;
    const float cOcean = k_EwRhoWater * k_EwCpWater * EwUniforms.OceanMixedLayerM;
    const float cLake = k_EwRhoWater * k_EwCpWater * EwUniforms.ShallowLakeM;

    if (EwIsConnectedOcean(flags))
    {
        const float iceF = SeaIceFracIn[i];
        EwHeatCapOut[i] = (1.0f - iceF) * cOcean + iceF * (2.0f * cLand);
    }
    else
    {
        EwHeatCapOut[i] = EwIsFloodedLake(flags) ? cLake : cLand;
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void EbmUpwellPartialCS(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    const uint i = tid.x;
    float cool = 0.0f;
    float retW = 0.0f;

    if (i < EwUniforms.CellCount)
    {
        float rhs = 0.0f;

        if (((EwUniforms.Flags & k_EwFlagHasOcean) != 0u) && EwIsIceFreeOcean(i))
        {
            const float wE = EwUpwellingMSIn[i];

            if (wE > 0.0f)
            {
                const float wEff = min(wE, k_EwMaxUpwellEffMS);
                const float coolWM2 = min(k_EwRhoWater * k_EwCpWater * wEff * k_EwUpwellDeltaT, k_EwMaxUpwellCoolWM2);
                rhs = -coolWM2;
                cool = coolWM2;
            }
            else
            {
                retW = min(-wE, k_EwMaxUpwellEffMS) + 1.0e-7f;
            }
        }

        EwUpwellRhsOut[i] = rhs;
        EwUpwellReturnWOut[i] = retW;
    }

    const float2 sum = EwWorkgroupSumFloat2(float2(cool, retW), gtid.x);

    if (gtid.x == 0u)
    {
        EwPartialF4Out[gid.x] = float4(sum.x, sum.y, 0.0f, 0.0f);
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void EbmUpwellFinishCS(uint3 gtid : SV_GroupThreadID)
{
    float2 acc = float2(0.0f, 0.0f);

    for (uint idx = gtid.x; idx < EwUniforms.PartialCount; idx += 256u)
    {
        acc += EwPartialF4In[idx].xy;
    }

    const float2 sum = EwWorkgroupSumFloat2(acc, gtid.x);

    if (gtid.x == 0u)
    {
        EwUpwellSumsOut[0] = sum;
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void EbmUpwellApplyCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= EwUniforms.CellCount)
    {
        return;
    }

    const float2 sums = EwUpwellSumsIn[0];

    if (sums.x > 0.0f && sums.y > 0.0f)
    {
        const float retW = EwUpwellReturnWIn[i];

        if (retW > 0.0f)
        {
            EwUpwellRhsOut[i] = retW * (sums.x / sums.y);
        }
    }
}

// Preserves divergence-free ring-mean zonal wind (u_ring_mean, 0) and applies geostrophic projection only
// to the non-zonal pressure-gradient anomaly (matches ComputeHeatWind on CPU).
internal float2 EwHeatWind(uint i)
{
    const float2 wind = EwAnnualWindIn[i];
    const float4 ringStats = EwAnnualZonalWindIn[EwCellRingIdxIn[i]];
    const bool isOcean = EwIsConnectedOcean(EwCellMaskFlagsIn[i]);
    const float invDragW = isOcean ? 1.0f : sqrt(k_EwDragCoeff / k_EwDragLand);
    const float2 anom = wind - ringStats.zw * invDragW;
    const float coriolis = 2.0f * EwUniforms.RotationRateRadS * EwCellDirSinLatIn[i].w;
    const float friction = isOcean ? k_EwEpsOcean : k_EwEpsLand;
    const float scale = coriolis / (friction * friction + coriolis * coriolis);
    return float2(ringStats.x, 0.0f)
        + scale * float2(coriolis * anom.x + friction * anom.y, coriolis * anom.y - friction * anom.x);
}

internal void EwBuildEbmRow(uint i,
                            out float out_diag,
                            out uint4 out_nbr03,
                            out uint4 out_nbr47,
                            out float4 out_off03,
                            out float4 out_off47)
{
    const float radiusSq = EwUniforms.RadiusM * EwUniforms.RadiusM;
    const float kI = EwCellDIn[i] * radiusSq;
    out_nbr03 = EwLapNbr03In[i];
    out_nbr47 = EwLapNbr47In[i];
    const float4 g03 = EwLapGeom03In[i];
    const float4 g47 = EwLapGeom47In[i];
    out_diag = EwUniforms.OlrB;

    [unroll]
    for (uint s = 0u; s < 4u; ++s)
    {
        const float kNb = EwCellDIn[out_nbr03[s]] * radiusSq;
        const float kEdge = (kI + kNb > 0.0f) ? ((2.0f * kI * kNb) / (kI + kNb)) : 0.0f;
        const float w = kEdge * g03[s];
        out_off03[s] = -w;
        out_diag += w;
    }

    [unroll]
    for (uint s = 0u; s < 4u; ++s)
    {
        const float kNb = EwCellDIn[out_nbr47[s]] * radiusSq;
        const float kEdge = (kI + kNb > 0.0f) ? ((2.0f * kI * kNb) / (kI + kNb)) : 0.0f;
        const float w = kEdge * g47[s];
        out_off47[s] = -w;
        out_diag += w;
    }

    const bool hasWinds = (EwUniforms.Flags & k_EwFlagHasWinds) != 0u;
    const bool hasOcean = (EwUniforms.Flags & k_EwFlagHasOcean) != 0u;
    const bool oceanActive = hasOcean && EwIsIceFreeOcean(i);

    if (!hasWinds && !oceanActive)
    {
        return;
    }

    const float atmCap = k_EwAlphaAdv * (EwUniforms.SurfacePressurePa / EwUniforms.GravityMS2) * EwUniforms.SpecificHeatCp;
    const float rhoCpOcean = k_EwRhoWater * k_EwCpWater;
    const float invArea = 1.0f / EwUniforms.CellAreaM2;
    const uint4 edgeNbr = EwEdgeNbrIn[i];
    const float4 edgeLen = EwEdgeLenMIn[i];
    const float2 heatWind = EwHeatWind(i);

    [unroll]
    for (uint e = 0u; e < 4u; ++e)
    {
        const uint nb = edgeNbr[e];
        const float3 unit = EwComputeEdgeOutwardUnit(i, nb);
        const float edgeScale = edgeLen[e] * invArea;
        float flux = 0.0f;

        if (hasWinds)
        {
            const float2 wMid = 0.5f * (heatWind + EwHeatWind(nb));
            flux += atmCap * (wMid.x * unit.x + wMid.y * unit.y) * edgeScale;
        }

        if (oceanActive && EwIsIceFreeOcean(nb))
        {
            // the Ekman drift returns at depth, so it carries no heat here (EdgeAdvectionFluxWPerK on the CPU)
            const float2 ov = 0.5f * (EwGyreVelIn[i] + EwGyreVelIn[nb]) * k_EwAlphaGyre;
            flux += rhoCpOcean * (ov.x * unit.x + ov.y * unit.y) * edgeScale;
        }

        if (flux >= 0.0f)
        {
            continue;
        }

        bool found = false;

        [unroll]
        for (uint s = 0u; s < 4u; ++s)
        {
            if (!found && out_nbr03[s] == nb)
            {
                out_off03[s] += flux;
                out_diag -= flux;
                found = true;
            }
        }

        [unroll]
        for (uint s = 0u; s < 4u; ++s)
        {
            if (!found && out_nbr47[s] == nb)
            {
                out_off47[s] += flux;
                out_diag -= flux;
                found = true;
            }
        }
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void EbmAssembleScalarCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= EwUniforms.CellCount)
    {
        return;
    }

    float diag;
    uint4 nbr03;
    uint4 nbr47;
    float4 off03;
    float4 off47;
    EwBuildEbmRow(i, diag, nbr03, nbr47, off03, off47);

    ScalarDiagOut[i] = diag;
    Nbr03Out[i] = nbr03;
    Nbr47Out[i] = nbr47;
    ScalarOff03Out[i] = off03;
    ScalarOff47Out[i] = off47;
    ActiveMaskOut[i] = 1u;
    ScalarOuterBOut[i] = EwF0In[i] - EwUniforms.GreenhouseA + EwUpwellRhsIn[i];
    ScalarOuterXRW[i] = float2(EwT0In[i], 0.0f);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void EbmStoreT0CS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= EwUniforms.CellCount)
    {
        return;
    }

    const float2 v = ScalarOuterXIn[i];
    EwT0Out[i] = v.x + v.y;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void EbmAssembleBlock2CS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= EwUniforms.CellCount)
    {
        return;
    }

    float diag;
    uint4 nbr03;
    uint4 nbr47;
    float4 off03;
    float4 off47;
    EwBuildEbmRow(i, diag, nbr03, nbr47, off03, off47);

    const float wC = EwUniforms.Harmonic * EwUniforms.OmegaOrbRadS * EwHeatCapIn[i];
    BlockDiagOut[i] = float4(diag, -wC, wC, diag);
    Nbr03Out[i] = nbr03;
    Nbr47Out[i] = nbr47;
    BlockOff00_03Out[i] = off03;
    BlockOff00_47Out[i] = off47;

    const bool firstHarmonic = (EwUniforms.Harmonic < 1.5f);
    BlockOuterBOut[i] = firstHarmonic ? EwF1In[i] : EwF2In[i];
    const float2 warmT = firstHarmonic ? EwT1In[i] : EwT2In[i];
    BlockOuterXRW[i] = float4(warmT.x, 0.0f, warmT.y, 0.0f);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void EbmStoreT1CS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= EwUniforms.CellCount)
    {
        return;
    }

    const float4 v = BlockOuterXIn[i];
    EwT1Out[i] = float2(v.x + v.y, v.z + v.w);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void EbmStoreT2CS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= EwUniforms.CellCount)
    {
        return;
    }

    const float4 v = BlockOuterXIn[i];
    EwT2Out[i] = float2(v.x + v.y, v.z + v.w);
}

// =============================================================================
// 4. Monthly temperature reconstruction & albedo / sea-ice update
// =============================================================================
[shader("compute")]
[numthreads(256, 1, 1)]
void EbmMonthlyTempCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= EwUniforms.CellCount)
    {
        return;
    }

    const uint n = EwUniforms.CellCount;
    const float t0 = EwT0In[i];
    const float2 t1 = EwT1In[i];
    const float2 t2 = EwT2In[i];
    const float elevPos = max(EwCellBasisNorthIn[i].w, 0.0f);
    const float lapseDrop = EwUniforms.LapseRateKPerKm * elevPos;

    TempMeanCOut[i] = t0 - lapseDrop;
    TempAmpCOut[i] = 2.0f * sqrt(t1.x * t1.x + t1.y * t1.y);

    [unroll]
    for (uint m = 0u; m < k_EwMonths; ++m)
    {
        const float phase = (k_EwTwoPi * float(m)) / 12.0f;
        const float tSl = t0 + (t1.x * cos(phase) - t1.y * sin(phase))
            + (t2.x * cos(2.0f * phase) - t2.y * sin(2.0f * phase));
        const uint idx = m * n + i;
        EwTempSlMonthlyOut[idx] = tSl;
        MonthlyTempCOut[idx] = tSl - lapseDrop;
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void AlbedoUpdatePartialCS(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    const uint i = tid.x;
    float iceMonths = 0.0f;

    if (i < EwUniforms.CellCount)
    {
        const uint n = EwUniforms.CellCount;
        const bool isOcean = EwIsConnectedOcean(EwCellMaskFlagsIn[i]);
        const float threshold = isOcean ? k_EwSeaIceFreezeC : k_EwLandFreezeC;
        const float iceFreeAlbedo = isOcean ? k_EwAlbedoOcean : EwUniforms.LandAlbedo;
        const float relax = EwUniforms.AlbedoRelax;

        [unroll]
        for (uint m = 0u; m < k_EwMonths; ++m)
        {
            const uint idx = m * n + i;
            const bool frozen = MonthlyTempCIn[idx] < threshold;
            const float target = frozen ? EwUniforms.IceAlbedo : iceFreeAlbedo;
            const float cur = EwAlbedoMonthlyRW[idx];
            EwAlbedoMonthlyRW[idx] = cur + relax * (target - cur);
            MonthlySeaIceOut[idx] = (isOcean && frozen) ? 1.0f : 0.0f;
            iceMonths += frozen ? 1.0f : 0.0f;
        }

        SeaIceFracOut[i] = isOcean ? (iceMonths / 12.0f) : 0.0f;
    }

    const float totalIce = SolverWorkgroupSumFloat(iceMonths, gtid.x);

    if (gtid.x == 0u)
    {
        EwPartialF4Out[gid.x] = float4(totalIce, 0.0f, 0.0f, 0.0f);
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void AlbedoUpdateFinishCS(uint3 gtid : SV_GroupThreadID)
{
    float acc = 0.0f;

    for (uint idx = gtid.x; idx < EwUniforms.PartialCount; idx += 256u)
    {
        acc += EwPartialF4In[idx].x;
    }

    const float total = SolverWorkgroupSumFloat(acc, gtid.x);

    if (gtid.x == 0u)
    {
        const float denom = max(12.0f * float(EwUniforms.CellCount), 1.0f);
        EwWindScalarsRW[0].z = total / denom;
    }
}
