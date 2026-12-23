implementing ClimateSphere;

// =============================================================================
// Phase 4A-M2: GPU Insolation, Stommel Ocean, EBM Assembly, and Winds
// =============================================================================
// Fragment included by ClimateSphere.slang (imports SolverReductions, SolverDoubleFloat).
// All month-major buffers use index `month * CellCount + cell` (month in 0..11).
// Zero shaderFloat64, zero float atomics (100% WebGPU-safe), no ConstantBuffer named Params.

struct ClimateM2Uniforms
{
    uint CellCount;
    uint RingCount;
    uint PartialCount;
    uint MonthIndex;

    uint Flags;             // bit 0: PinFirstCell, bit 1: TidalLock, bit 2: HasOcean, bit 3: HasWinds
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
    float Pad0;
    float Pad1;
};

internal static const uint k_M2FlagPinFirstCell = 1u;
internal static const uint k_M2FlagTidalLock = 2u;
internal static const uint k_M2FlagHasOcean = 4u;
internal static const uint k_M2FlagHasWinds = 8u;

internal static const uint k_M2Months = 12u;
internal static const uint k_M2LonBins = 72u;
internal static const float k_M2Pi = 3.14159265358979323846f;
internal static const float k_M2TwoPi = 6.28318530717958647692f;
internal static const float k_M2RadToDeg = 57.2957795130823208768f;
internal static const float k_M2OmegaYear = k_M2TwoPi / (365.25f * 86400.0f);
internal static const float k_M2RhoAir = 1.25f;
internal static const float k_M2RhoAirWind = 1.2f;
internal static const float k_M2DragCoeff = 1.0e-3f;
internal static const float k_M2RhoOcean = 1025.0f;
internal static const float k_M2RhoWater = 1025.0f;
internal static const float k_M2CpWater = 3990.0f;
internal static const float k_M2CpAir = 1004.0f;
internal static const float k_M2Gravity = 9.81f;
internal static const float k_M2Lv = 2.5e6f;
internal static const float k_M2EkmanFriction = 2.5e-5f;
internal static const float k_M2SecondsPerDay = 86400.0f;
internal static const float k_M2MaxChannelVelMS = 0.3f;
internal static const float k_M2RefDepthM = 500.0f;
internal static const float k_M2LapseRateKPerKm = 6.5f;
internal static const float k_M2AlphaAdv = 0.2f;
internal static const float k_M2AlphaGyre = 0.5f;
internal static const float k_M2UpwellDeltaT = 5.5f;
internal static const float k_M2MaxUpwellEffMS = 5.0f / 86400.0f;
internal static const float k_M2MaxUpwellCoolWM2 = 150.0f;
internal static const float k_M2AlbedoOcean = 0.24f;
internal static const float k_M2AlbedoLand = 0.30f;
internal static const float k_M2AlbedoIce = 0.58f;
internal static const float k_M2LandFreezeC = 0.0f;
internal static const float k_M2SeaIceFreezeC = -1.8f;
internal static const float k_M2HblM = 3000.0f;
internal static const float k_M2TRefK = 288.0f;
internal static const float k_M2EarthPressurePa = 101325.0f;
internal static const float k_M2ZonalAmpPa = 1000.0f;
internal static const float k_M2ThermalLowPaPerK = (k_M2RhoAirWind * k_M2Gravity * k_M2HblM) / k_M2TRefK;
internal static const float k_M2EpsOcean = 1.0f / (0.5f * 86400.0f);
internal static const float k_M2EpsLand = 1.0f / (0.25f * 86400.0f);
internal static const float k_M2MaxWindSpeedMS = 35.0f;
internal static const float k_M2MseSoftScale = 1000.0f;
internal static const float k_M2HighObliqGlobalThermalWeight = 0.75f;
internal static const float k_M2Rv = 461.5f;
internal static const float k_M2KelvinOffset = 273.15f;

ConstantBuffer<ClimateM2Uniforms> M2Uniforms;

// Static planet geometry (uploaded once per planet).
StructuredBuffer<float4> M2CellDirSinLatIn;    // (dirX, dirY, dirZ, sinLat)
StructuredBuffer<float4> M2CellBasisEastIn;     // (eastX, eastY, eastZ, cosLat)
StructuredBuffer<float4> M2CellBasisNorthIn;    // (northX, northY, northZ, elevKm)
StructuredBuffer<uint> M2CellRingIdxIn;
StructuredBuffer<uint> M2CellMaskFlagsIn;       // bit 0: ConnectedOcean, bit 1: FloodedLake, bit 2: StommelOcean
StructuredBuffer<int> M2IslandIdIn;             // -1 ocean, 0 largest, 1..K islands
StructuredBuffer<uint4> M2EdgeNbrIn;
StructuredBuffer<float4> M2EdgeLenMIn;
StructuredBuffer<uint4> M2LapNbr03In;
StructuredBuffer<uint4> M2LapNbr47In;
StructuredBuffer<float4> M2LapGeom03In;
StructuredBuffer<float4> M2LapGeom47In;

// Precomputed ring & longitude bin lookup tables (uploaded once per planet).
StructuredBuffer<float> M2RingW0In;             // [ring * 12 + m]
StructuredBuffer<float> M2RingW1ReIn;           // [ring * 12 + m]
StructuredBuffer<float> M2RingW1ImIn;           // [ring * 12 + m]
StructuredBuffer<float> M2RingW2ReIn;           // [ring * 12 + m]
StructuredBuffer<float> M2RingW2ImIn;           // [ring * 12 + m]
StructuredBuffer<float> M2TidalQIn;             // [cell]
StructuredBuffer<uint> M2RingStartIn;           // [ring + 1]
StructuredBuffer<uint> M2RingCellsIn;           // [cell]
StructuredBuffer<uint> M2LonBinStartIn;         // [73]
StructuredBuffer<uint> M2LonBinCellsIn;         // [cell]
StructuredBuffer<float2> M2CellLonFracLatIn;    // (binFrac, latDeg)

// M2 intermediate & Picard state buffers.
[ls_resource_tags("SameAs:M2AlbedoMonthly")]
StructuredBuffer<float> M2AlbedoMonthlyIn;
[ls_resource_tags("SameAs:M2AlbedoMonthly")]
RWStructuredBuffer<float> M2AlbedoMonthlyRW;

[ls_resource_tags("SameAs:M2F0")]
StructuredBuffer<float> M2F0In;
[ls_resource_tags("Access:WriteOnly SameAs:M2F0")]
RWStructuredBuffer<float> M2F0Out;
[ls_resource_tags("SameAs:M2F1")]
StructuredBuffer<float2> M2F1In;
[ls_resource_tags("Access:WriteOnly SameAs:M2F1")]
RWStructuredBuffer<float2> M2F1Out;
[ls_resource_tags("SameAs:M2F2")]
StructuredBuffer<float2> M2F2In;
[ls_resource_tags("Access:WriteOnly SameAs:M2F2")]
RWStructuredBuffer<float2> M2F2Out;

[ls_resource_tags("SameAs:M2T0")]
StructuredBuffer<float> M2T0In;
[ls_resource_tags("Access:WriteOnly SameAs:M2T0")]
RWStructuredBuffer<float> M2T0Out;
[ls_resource_tags("SameAs:M2T1")]
StructuredBuffer<float2> M2T1In;
[ls_resource_tags("Access:WriteOnly SameAs:M2T1")]
RWStructuredBuffer<float2> M2T1Out;
[ls_resource_tags("SameAs:M2T2")]
StructuredBuffer<float2> M2T2In;
[ls_resource_tags("Access:WriteOnly SameAs:M2T2")]
RWStructuredBuffer<float2> M2T2Out;

[ls_resource_tags("SameAs:M2CellD")]
StructuredBuffer<float> M2CellDIn;
[ls_resource_tags("Access:WriteOnly SameAs:M2CellD")]
RWStructuredBuffer<float> M2CellDOut;
[ls_resource_tags("SameAs:M2HeatCap")]
StructuredBuffer<float> M2HeatCapIn;
[ls_resource_tags("Access:WriteOnly SameAs:M2HeatCap")]
RWStructuredBuffer<float> M2HeatCapOut;

[ls_resource_tags("SameAs:M2WindStress")]
StructuredBuffer<float2> M2WindStressIn;
[ls_resource_tags("Access:WriteOnly SameAs:M2WindStress")]
RWStructuredBuffer<float2> M2WindStressOut;
[ls_resource_tags("SameAs:M2Ekman")]
StructuredBuffer<float2> M2EkmanIn;
[ls_resource_tags("Access:WriteOnly SameAs:M2Ekman")]
RWStructuredBuffer<float2> M2EkmanOut;
[ls_resource_tags("SameAs:M2GyreVel")]
StructuredBuffer<float2> M2GyreVelIn;
[ls_resource_tags("Access:WriteOnly SameAs:M2GyreVel")]
RWStructuredBuffer<float2> M2GyreVelOut;
[ls_resource_tags("SameAs:M2UpwellingMS")]
StructuredBuffer<float> M2UpwellingMSIn;
[ls_resource_tags("Access:WriteOnly SameAs:M2UpwellingMS")]
RWStructuredBuffer<float> M2UpwellingMSOut;
[ls_resource_tags("SameAs:M2UpwellRhs")]
StructuredBuffer<float> M2UpwellRhsIn;
[ls_resource_tags("Access:WriteOnly SameAs:M2UpwellRhs")]
RWStructuredBuffer<float> M2UpwellRhsOut;
[ls_resource_tags("SameAs:M2UpwellReturnW")]
StructuredBuffer<float> M2UpwellReturnWIn;
[ls_resource_tags("Access:WriteOnly SameAs:M2UpwellReturnW")]
RWStructuredBuffer<float> M2UpwellReturnWOut;
[ls_resource_tags("SameAs:M2UpwellSums")]
StructuredBuffer<float2> M2UpwellSumsIn;
[ls_resource_tags("Access:WriteOnly SameAs:M2UpwellSums")]
RWStructuredBuffer<float2> M2UpwellSumsOut;
[ls_resource_tags("Access:WriteOnly SameAs:M2PartialF2")]
RWStructuredBuffer<float2> M2PartialF2Out;
[ls_resource_tags("SameAs:M2PartialF2")]
StructuredBuffer<float2> M2PartialF2In;

[ls_resource_tags("SameAs:M2TempSlMonthly")]
StructuredBuffer<float> M2TempSlMonthlyIn;
[ls_resource_tags("Access:WriteOnly SameAs:M2TempSlMonthly")]
RWStructuredBuffer<float> M2TempSlMonthlyOut;
[ls_resource_tags("SameAs:M2AnnualWind")]
RWStructuredBuffer<float2> M2AnnualWindRW;
[ls_resource_tags("SameAs:M2AnnualWind")]
StructuredBuffer<float2> M2AnnualWindIn;
[ls_resource_tags("SameAs:M2Pressure")]
StructuredBuffer<float> M2PressureIn;
[ls_resource_tags("Access:WriteOnly SameAs:M2Pressure")]
RWStructuredBuffer<float> M2PressureOut;
[ls_resource_tags("SameAs:M2RingMeanT")]
StructuredBuffer<float> M2RingMeanTIn;
[ls_resource_tags("Access:WriteOnly SameAs:M2RingMeanT")]
RWStructuredBuffer<float> M2RingMeanTOut;
[ls_resource_tags("SameAs:M2RawItcz")]
StructuredBuffer<float> M2RawItczIn;
[ls_resource_tags("Access:WriteOnly SameAs:M2RawItcz")]
RWStructuredBuffer<float> M2RawItczOut;
[ls_resource_tags("SameAs:M2SmoothItcz")]
StructuredBuffer<float> M2SmoothItczIn;
[ls_resource_tags("Access:WriteOnly SameAs:M2SmoothItcz")]
RWStructuredBuffer<float> M2SmoothItczOut;
[ls_resource_tags("SameAs:M2WindScalars")]
StructuredBuffer<float4> M2WindScalarsIn;       // (eqMinusPole/zonalWeight, globalMeanT, meanIceFrac, pad)
[ls_resource_tags("Access:WriteOnly SameAs:M2WindScalars")]
RWStructuredBuffer<float4> M2WindScalarsOut;
[ls_resource_tags("SameAs:M2StommelCombine")]
StructuredBuffer<float> M2StommelCoeffIn;       // 12 island coefficients

// Locked M2 -> M3 Shared GPU Buffer Contract (month-major m * N + i).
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

// Optional Stommel island basis combine slot (bound per island or zero).
StructuredBuffer<float> M2StommelBasisIn;

internal bool M2IsConnectedOcean(uint flags)
{
    return (flags & 1u) != 0u;
}

internal bool M2IsFloodedLake(uint flags)
{
    return (flags & 2u) != 0u;
}

internal bool M2IsStommelOcean(uint flags)
{
    return (flags & 4u) != 0u;
}

internal bool M2IsIceFreeOcean(uint cell)
{
    return M2IsConnectedOcean(M2CellMaskFlagsIn[cell]) && SeaIceFracIn[cell] < 0.5f;
}

internal float M2SaturationVaporPressurePa(float temp_c)
{
    return 611.2f * exp((17.67f * temp_c) / (temp_c + 243.5f));
}

internal float M2SaturationSpecificHumidity(float temp_c, float pressure_pa)
{
    const float tClamped = clamp(temp_c, -80.0f, 60.0f);
    return 0.622f * M2SaturationVaporPressurePa(tClamped) / max(pressure_pa, 100.0f);
}

internal float M2DqStarDT(float temp_k)
{
    const float qStar = 0.622f * M2SaturationVaporPressurePa(temp_k - k_M2KelvinOffset) / k_M2EarthPressurePa;
    return qStar * k_M2Lv / (k_M2Rv * temp_k * temp_k);
}

internal float3 M2ComputeEdgeOutwardUnit(uint cell, uint neighbor)
{
    const float3 chord = M2CellDirSinLatIn[neighbor].xyz - M2CellDirSinLatIn[cell].xyz;
    const float east = dot(chord, M2CellBasisEastIn[cell].xyz);
    const float north = dot(chord, M2CellBasisNorthIn[cell].xyz);
    const float len = sqrt(east * east + north * north);

    if (len <= 1e-12f)
    {
        return float3(0.0f, 0.0f, M2Uniforms.DxM);
    }

    return float3(east / len, north / len, len * M2Uniforms.RadiusM);
}

internal float M2ZonalPressureTemplate(float rel_lat_deg, float hadley_deg, uint band_count)
{
    const float halfWaveDeg = max(hadley_deg, 10.0f);
    const float phase = k_M2Pi * (rel_lat_deg / halfWaveDeg);
    const float envelopeScaleDeg = max(halfWaveDeg * float(band_count), 30.0f);
    const float envelopeArg = rel_lat_deg / envelopeScaleDeg;
    const float envelope = exp(-0.08f * envelopeArg * envelopeArg);
    return -k_M2ZonalAmpPa * cos(phase) * envelope;
}

internal float M2InterpolateItczDeg(float bin_frac)
{
    const float binFloor = floor(bin_frac);
    const float frac = bin_frac - binFloor;
    const int b0 = ((int(binFloor) % int(k_M2LonBins)) + int(k_M2LonBins)) % int(k_M2LonBins);
    const int b1 = (b0 + 1) % int(k_M2LonBins);
    const float itcz0 = M2SmoothItczIn[uint(b0)];
    const float itcz1 = M2SmoothItczIn[uint(b1)];
    return itcz0 + frac * (itcz1 - itcz0);
}

internal float2 M2TangentDivergence(uint cell, StructuredBuffer<float2> vec_in, bool zero_flux_coast)
{
    const float2 v0 = vec_in[cell];
    const uint4 nbrs = M2EdgeNbrIn[cell];
    const float4 lens = M2EdgeLenMIn[cell];
    float fluxSum = 0.0f;

    [unroll]
    for (uint e = 0u; e < 4u; ++e)
    {
        const uint nb = nbrs[e];

        if (zero_flux_coast && !M2IsConnectedOcean(M2CellMaskFlagsIn[nb]))
        {
            continue;
        }

        const float2 vNb = vec_in[nb];
        const float2 mid = 0.5f * (v0 + vNb);
        const float3 unit = M2ComputeEdgeOutwardUnit(cell, nb);
        fluxSum += (mid.x * unit.x + mid.y * unit.y) * lens[e];
    }

    return float2(fluxSum / M2Uniforms.CellAreaM2, 0.0f);
}

// =============================================================================
// 1. Insolation projection (12 x 5 per-ring weight table)
// =============================================================================
[shader("compute")]
[numthreads(256, 1, 1)]
void InsolationProjectCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= M2Uniforms.CellCount)
    {
        return;
    }

    const uint n = M2Uniforms.CellCount;

    if ((M2Uniforms.Flags & k_M2FlagTidalLock) != 0u)
    {
        float meanAlbedo = 0.0f;

        for (uint m = 0u; m < k_M2Months; ++m)
        {
            meanAlbedo += M2AlbedoMonthlyIn[m * n + i];
        }

        meanAlbedo /= 12.0f;
        const float coalbedo = clamp(1.0f - meanAlbedo, 0.0f, 1.0f);
        M2F0Out[i] = M2TidalQIn[i] * coalbedo;
        M2F1Out[i] = float2(0.0f, 0.0f);
        M2F2Out[i] = float2(0.0f, 0.0f);
        return;
    }

    const uint rBase = M2CellRingIdxIn[i] * k_M2Months;
    float f0 = 0.0f;
    float f1Re = 0.0f;
    float f1Im = 0.0f;
    float f2Re = 0.0f;
    float f2Im = 0.0f;

    [unroll]
    for (uint m = 0u; m < k_M2Months; ++m)
    {
        const float coalbedo = 1.0f - clamp(M2AlbedoMonthlyIn[m * n + i], 0.0f, 1.0f);
        const uint rm = rBase + m;
        f0 += M2RingW0In[rm] * coalbedo;
        f1Re += M2RingW1ReIn[rm] * coalbedo;
        f1Im += M2RingW1ImIn[rm] * coalbedo;
        f2Re += M2RingW2ReIn[rm] * coalbedo;
        f2Im += M2RingW2ImIn[rm] * coalbedo;
    }

    M2F0Out[i] = f0;
    M2F1Out[i] = float2(f1Re, f1Im);
    M2F2Out[i] = float2(f2Re, f2Im);
}

// =============================================================================
// 2. Stommel ocean circulation: wind stress, Ekman, curl RHS, assembly, gyre
// =============================================================================
[shader("compute")]
[numthreads(256, 1, 1)]
void StommelWindStressEkmanCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= M2Uniforms.CellCount)
    {
        return;
    }

    if (!M2IsConnectedOcean(M2CellMaskFlagsIn[i]))
    {
        M2WindStressOut[i] = float2(0.0f, 0.0f);
        M2EkmanOut[i] = float2(0.0f, 0.0f);
        return;
    }

    const float2 w = M2AnnualWindIn[i];
    const float speed = sqrt(w.x * w.x + w.y * w.y);
    const float2 tau = (k_M2RhoAir * k_M2DragCoeff * speed) * w;
    M2WindStressOut[i] = tau;

    const float f = 2.0f * M2Uniforms.RotationRateRadS * M2CellDirSinLatIn[i].w;
    const float denom = k_M2RhoOcean * (k_M2EkmanFriction * k_M2EkmanFriction + f * f);
    M2EkmanOut[i] = float2((k_M2EkmanFriction * tau.x + f * tau.y) / denom,
                           (k_M2EkmanFriction * tau.y - f * tau.x) / denom);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void StommelCurlAndUpwellCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= M2Uniforms.CellCount)
    {
        return;
    }

    const uint flags = M2CellMaskFlagsIn[i];

    if (M2IsConnectedOcean(flags))
    {
        const float wE = M2TangentDivergence(i, M2EkmanIn, true).x;
        M2UpwellingMSOut[i] = wE;
        UpwellingMDayOut[i] = wE * k_M2SecondsPerDay;
    }
    else
    {
        M2UpwellingMSOut[i] = 0.0f;
        UpwellingMDayOut[i] = 0.0f;
    }

    if (!M2IsStommelOcean(flags) || (((M2Uniforms.Flags & k_M2FlagPinFirstCell) != 0u) && i == 0u))
    {
        M2F0Out[i] = 0.0f;
        return;
    }

    const uint4 nbrs = M2EdgeNbrIn[i];
    const float4 lens = M2EdgeLenMIn[i];
    const float2 tau0 = M2WindStressIn[i];
    const float2 c0 = float2(tau0.y, -tau0.x);
    float fluxSum = 0.0f;

    [unroll]
    for (uint e = 0u; e < 4u; ++e)
    {
        const uint nb = nbrs[e];
        const float2 tauNb = M2WindStressIn[nb];
        const float2 cNb = float2(tauNb.y, -tauNb.x);
        const float2 mid = 0.5f * (c0 + cNb);
        const float3 unit = M2ComputeEdgeOutwardUnit(i, nb);
        fluxSum += (mid.x * unit.x + mid.y * unit.y) * lens[e];
    }

    const float curl = fluxSum / M2Uniforms.CellAreaM2;
    const float rowScale = M2Uniforms.CellAreaM2 / max(M2Uniforms.FrictionR, 1e-12f);
    M2F0Out[i] = (curl / k_M2RhoOcean) * rowScale;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void StommelAssembleCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= M2Uniforms.CellCount)
    {
        return;
    }

    const uint flags = M2CellMaskFlagsIn[i];
    const bool pinFirst = ((M2Uniforms.Flags & k_M2FlagPinFirstCell) != 0u) && (i == 0u);
    const bool isOcean = M2IsStommelOcean(flags);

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

    const uint4 lNbr03 = M2LapNbr03In[i];
    const uint4 lNbr47 = M2LapNbr47In[i];
    const float4 lGeom03 = M2LapGeom03In[i];
    const float4 lGeom47 = M2LapGeom47In[i];
    const float rowScale = M2Uniforms.CellAreaM2 / max(M2Uniforms.FrictionR, 1e-12f);
    const float scale = M2Uniforms.FrictionR * rowScale;

    float4 off03 = -scale * lGeom03;
    float4 off47 = -scale * lGeom47;
    float diag = dot(scale * lGeom03, float4(1.0f, 1.0f, 1.0f, 1.0f))
        + dot(scale * lGeom47, float4(1.0f, 1.0f, 1.0f, 1.0f));

    // Upwind beta * dpsi/dx mapped onto matching LapNbr slots.
    const float twoOmegaOverR = 2.0f * M2Uniforms.RotationRateRadS / max(M2Uniforms.RadiusM, 1.0f);
    const float beta = twoOmegaOverR * M2CellBasisEastIn[i].w;
    const uint4 edgeNbr = M2EdgeNbrIn[i];
    float dxArr[4];
    float dyArr[4];
    float wArr[4];
    float a00 = 0.0f;
    float a01 = 0.0f;
    float a11 = 0.0f;

    [unroll]
    for (uint e = 0u; e < 4u; ++e)
    {
        const float3 unit = M2ComputeEdgeOutwardUnit(i, edgeNbr[e]);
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

// Writes Dirichlet lift (pk = 1.0 on island_id) into ScalarOuterXOut & ScalarOuterBOut.
[shader("compute")]
[numthreads(256, 1, 1)]
void StommelInitBasisCS(uint3 tid : SV_DispatchThreadID, uniform uint island_id)
{
    const uint i = tid.x;

    if (i >= M2Uniforms.CellCount)
    {
        return;
    }

    const float v = (M2IslandIdIn[i] == int(island_id)) ? 1.0f : 0.0f;
    ScalarOuterXRW[i] = float2(v, 0.0f);
    M2F0Out[i] = v;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void StommelAccumBasisCS(uint3 tid : SV_DispatchThreadID, uniform uint coeff_index)
{
    const uint i = tid.x;

    if (i >= M2Uniforms.CellCount)
    {
        return;
    }

    if (M2IsStommelOcean(M2CellMaskFlagsIn[i]))
    {
        StommelPsiRW[i] += M2StommelCoeffIn[coeff_index] * M2StommelBasisIn[i];
    }
    else
    {
        StommelPsiRW[i] = 0.0f;
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void OceanVelUpwellCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= M2Uniforms.CellCount)
    {
        return;
    }

    const uint flags = M2CellMaskFlagsIn[i];

    if (!M2IsConnectedOcean(flags))
    {
        M2GyreVelOut[i] = float2(0.0f, 0.0f);
        UpwellingMDayOut[i] = 0.0f;
        return;
    }

    float gEast = 0.0f;
    float gNorth = 0.0f;

    if (M2IsStommelOcean(flags))
    {
        const float f0 = StommelPsiIn[i];
        const uint4 nbrs = M2EdgeNbrIn[i];
        float a00 = 0.0f;
        float a01 = 0.0f;
        float a11 = 0.0f;
        float b0 = 0.0f;
        float b1 = 0.0f;

        [unroll]
        for (uint e = 0u; e < 4u; ++e)
        {
            const uint nb = nbrs[e];
            const float3 unit = M2ComputeEdgeOutwardUnit(i, nb);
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
    const float maxTransport = k_M2MaxChannelVelMS * k_M2RefDepthM;
    const float scale = (speed > maxTransport && speed > 1e-12f) ? (maxTransport / speed) : 1.0f;
    M2GyreVelOut[i] = float2(ve * scale, vn * scale);
    UpwellingMDayOut[i] = M2UpwellingMSIn[i] * k_M2SecondsPerDay;
}

// =============================================================================
// 3. EBM diffusivity, heat capacity, energy-conserving upwelling, assembly
// =============================================================================
[shader("compute")]
[numthreads(256, 1, 1)]
void EbmDiffHeatCapCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= M2Uniforms.CellCount)
    {
        return;
    }

    float dVal = (M2Uniforms.UseMoistD != 0u) ? M2Uniforms.DryDiffusivityForMoist : M2Uniforms.BaseDiffusivity;

    if (M2Uniforms.UseMoistD != 0u)
    {
        const float tempK = clamp(M2T0In[i] + k_M2KelvinOffset, 200.0f, 360.0f);
        const float moistFactor = (k_M2Lv * M2Uniforms.RelHumidity / k_M2CpAir) * M2DqStarDT(tempK);
        dVal *= (1.0f + max(0.0f, moistFactor));
    }

    M2CellDOut[i] = clamp(dVal * M2Uniforms.DiffusivityScale, 0.05f, M2Uniforms.DiffusivityCap);

    const uint flags = M2CellMaskFlagsIn[i];
    const float cLand = M2Uniforms.LandHeatCapJPerM2K;
    const float cOcean = k_M2RhoWater * k_M2CpWater * M2Uniforms.OceanMixedLayerM;
    const float cLake = k_M2RhoWater * k_M2CpWater * M2Uniforms.ShallowLakeM;

    if (M2IsConnectedOcean(flags))
    {
        const float iceF = SeaIceFracIn[i];
        M2HeatCapOut[i] = (1.0f - iceF) * cOcean + iceF * (2.0f * cLand);
    }
    else
    {
        M2HeatCapOut[i] = M2IsFloodedLake(flags) ? cLake : cLand;
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void EbmUpwellPartialCS(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    const uint i = tid.x;
    float cool = 0.0f;
    float retW = 0.0f;

    if (i < M2Uniforms.CellCount)
    {
        float rhs = 0.0f;

        if (((M2Uniforms.Flags & k_M2FlagHasOcean) != 0u) && M2IsIceFreeOcean(i))
        {
            const float wE = M2UpwellingMSIn[i];

            if (wE > 0.0f)
            {
                const float wEff = min(wE, k_M2MaxUpwellEffMS);
                const float coolWM2 = min(k_M2RhoWater * k_M2CpWater * wEff * k_M2UpwellDeltaT, k_M2MaxUpwellCoolWM2);
                rhs = -coolWM2;
                cool = coolWM2;
            }
            else
            {
                retW = min(-wE, k_M2MaxUpwellEffMS) + 1.0e-7f;
            }
        }

        M2UpwellRhsOut[i] = rhs;
        M2UpwellReturnWOut[i] = retW;
    }

    const float2 sum = SolverWorkgroupSumDf(float2(cool, retW), gtid.x);

    if (gtid.x == 0u)
    {
        M2PartialF2Out[gid.x] = sum;
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void EbmUpwellFinishCS(uint3 gtid : SV_GroupThreadID)
{
    const float2 sum = SolverFinishSumDf(M2PartialF2In, M2Uniforms.PartialCount, gtid.x);

    if (gtid.x == 0u)
    {
        M2UpwellSumsOut[0] = sum;
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void EbmUpwellApplyCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= M2Uniforms.CellCount)
    {
        return;
    }

    const float2 sums = M2UpwellSumsIn[0];

    if (sums.x > 0.0f && sums.y > 0.0f)
    {
        const float retW = M2UpwellReturnWIn[i];

        if (retW > 0.0f)
        {
            M2UpwellRhsOut[i] = retW * (sums.x / sums.y);
        }
    }
}

internal void M2BuildEbmRow(uint i,
                            out float out_diag,
                            out uint4 out_nbr03,
                            out uint4 out_nbr47,
                            out float4 out_off03,
                            out float4 out_off47)
{
    const float radiusSq = M2Uniforms.RadiusM * M2Uniforms.RadiusM;
    const float kI = M2CellDIn[i] * radiusSq;
    out_nbr03 = M2LapNbr03In[i];
    out_nbr47 = M2LapNbr47In[i];
    const float4 g03 = M2LapGeom03In[i];
    const float4 g47 = M2LapGeom47In[i];
    out_diag = M2Uniforms.OlrB;

    [unroll]
    for (uint s = 0u; s < 4u; ++s)
    {
        const float kNb = M2CellDIn[out_nbr03[s]] * radiusSq;
        const float kEdge = (kI + kNb > 0.0f) ? ((2.0f * kI * kNb) / (kI + kNb)) : 0.0f;
        const float w = kEdge * g03[s];
        out_off03[s] = -w;
        out_diag += w;
    }

    [unroll]
    for (uint s = 0u; s < 4u; ++s)
    {
        const float kNb = M2CellDIn[out_nbr47[s]] * radiusSq;
        const float kEdge = (kI + kNb > 0.0f) ? ((2.0f * kI * kNb) / (kI + kNb)) : 0.0f;
        const float w = kEdge * g47[s];
        out_off47[s] = -w;
        out_diag += w;
    }

    const bool hasWinds = (M2Uniforms.Flags & k_M2FlagHasWinds) != 0u;
    const bool hasOcean = (M2Uniforms.Flags & k_M2FlagHasOcean) != 0u;
    const bool oceanActive = hasOcean && M2IsIceFreeOcean(i);

    if (!hasWinds && !oceanActive)
    {
        return;
    }

    const float atmCap = k_M2AlphaAdv * (M2Uniforms.SurfacePressurePa / k_M2Gravity) * k_M2CpAir;
    const float rhoCpOcean = k_M2RhoWater * k_M2CpWater;
    const float invArea = 1.0f / M2Uniforms.CellAreaM2;
    const uint4 edgeNbr = M2EdgeNbrIn[i];
    const float4 edgeLen = M2EdgeLenMIn[i];

    [unroll]
    for (uint e = 0u; e < 4u; ++e)
    {
        const uint nb = edgeNbr[e];
        const float3 unit = M2ComputeEdgeOutwardUnit(i, nb);
        const float edgeScale = edgeLen[e] * invArea;
        float flux = 0.0f;

        if (hasWinds)
        {
            const float2 wMid = 0.5f * (M2AnnualWindIn[i] + M2AnnualWindIn[nb]);
            flux += atmCap * (wMid.x * unit.x + wMid.y * unit.y) * edgeScale;
        }

        if (oceanActive && M2IsIceFreeOcean(nb))
        {
            const float2 gv = 0.5f * (M2GyreVelIn[i] + M2GyreVelIn[nb]) * k_M2AlphaGyre;
            const float2 ev = 0.5f * (M2EkmanIn[i] + M2EkmanIn[nb]);
            const float2 ov = gv + ev;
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

    if (i >= M2Uniforms.CellCount)
    {
        return;
    }

    float diag;
    uint4 nbr03;
    uint4 nbr47;
    float4 off03;
    float4 off47;
    M2BuildEbmRow(i, diag, nbr03, nbr47, off03, off47);

    ScalarDiagOut[i] = diag;
    Nbr03Out[i] = nbr03;
    Nbr47Out[i] = nbr47;
    ScalarOff03Out[i] = off03;
    ScalarOff47Out[i] = off47;
    ActiveMaskOut[i] = 1u;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void EbmAssembleBlock2CS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= M2Uniforms.CellCount)
    {
        return;
    }

    float diag;
    uint4 nbr03;
    uint4 nbr47;
    float4 off03;
    float4 off47;
    M2BuildEbmRow(i, diag, nbr03, nbr47, off03, off47);

    const float wC = M2Uniforms.Harmonic * k_M2OmegaYear * M2HeatCapIn[i];
    BlockDiagOut[i] = float4(diag, -wC, wC, diag);
    Nbr03Out[i] = nbr03;
    Nbr47Out[i] = nbr47;
    BlockOff00_03Out[i] = off03;
    BlockOff00_47Out[i] = off47;
}

// =============================================================================
// 4. Monthly temperature reconstruction & albedo / sea-ice update
// =============================================================================
[shader("compute")]
[numthreads(256, 1, 1)]
void EbmMonthlyTempCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= M2Uniforms.CellCount)
    {
        return;
    }

    const uint n = M2Uniforms.CellCount;
    const float t0 = M2T0In[i];
    const float2 t1 = M2T1In[i];
    const float2 t2 = M2T2In[i];
    const float elevPos = max(M2CellBasisNorthIn[i].w, 0.0f);
    const float lapseDrop = k_M2LapseRateKPerKm * elevPos;

    TempMeanCOut[i] = t0 - lapseDrop;
    TempAmpCOut[i] = 2.0f * sqrt(t1.x * t1.x + t1.y * t1.y);

    [unroll]
    for (uint m = 0u; m < k_M2Months; ++m)
    {
        const float phase = (k_M2TwoPi * float(m)) / 12.0f;
        const float tSl = t0 + (t1.x * cos(phase) - t1.y * sin(phase))
            + (t2.x * cos(2.0f * phase) - t2.y * sin(2.0f * phase));
        const uint idx = m * n + i;
        M2TempSlMonthlyOut[idx] = tSl;
        MonthlyTempCOut[idx] = tSl - lapseDrop;
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void AlbedoUpdatePartialCS(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    const uint i = tid.x;
    float iceMonths = 0.0f;

    if (i < M2Uniforms.CellCount)
    {
        const uint n = M2Uniforms.CellCount;
        const bool isOcean = M2IsConnectedOcean(M2CellMaskFlagsIn[i]);
        const float threshold = isOcean ? k_M2SeaIceFreezeC : k_M2LandFreezeC;
        const float iceFreeAlbedo = isOcean ? k_M2AlbedoOcean : k_M2AlbedoLand;
        const float relax = M2Uniforms.AlbedoRelax;

        [unroll]
        for (uint m = 0u; m < k_M2Months; ++m)
        {
            const uint idx = m * n + i;
            const bool frozen = MonthlyTempCIn[idx] < threshold;
            const float target = frozen ? k_M2AlbedoIce : iceFreeAlbedo;
            const float cur = M2AlbedoMonthlyRW[idx];
            M2AlbedoMonthlyRW[idx] = cur + relax * (target - cur);
            MonthlySeaIceOut[idx] = (isOcean && frozen) ? 1.0f : 0.0f;
            iceMonths += frozen ? 1.0f : 0.0f;
        }

        SeaIceFracOut[i] = isOcean ? (iceMonths / 12.0f) : 0.0f;
    }

    const float totalIce = SolverWorkgroupSumFloat(iceMonths, gtid.x);

    if (gtid.x == 0u)
    {
        M2PartialF2Out[gid.x] = float2(totalIce, 0.0f);
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void AlbedoUpdateFinishCS(uint3 gtid : SV_GroupThreadID)
{
    const float2 total = SolverFinishSumDf(M2PartialF2In, M2Uniforms.PartialCount, gtid.x);

    if (gtid.x == 0u)
    {
        const float denom = max(12.0f * float(M2Uniforms.CellCount), 1.0f);
        M2WindScalarsOut[0] = float4(M2WindScalarsIn[0].x, M2WindScalarsIn[0].y, total.x / denom, 0.0f);
    }
}

// =============================================================================
// 5. Atmosphere winds (high-obliquity polar taper + T_eq - T_pole blend)
// =============================================================================
[shader("compute")]
[numthreads(256, 1, 1)]
void WindsGlobalPartialCS(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    const uint i = tid.x;
    const uint n = M2Uniforms.CellCount;
    const uint mBase = M2Uniforms.MonthIndex * n;
    float tVal = 0.0f;

    if (i < n)
    {
        tVal = M2TempSlMonthlyIn[mBase + i];
    }

    const float sum = SolverWorkgroupSumFloat(tVal, gtid.x);

    if (gtid.x == 0u)
    {
        M2PartialF2Out[gid.x] = float2(sum, 0.0f);
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void WindsGlobalFinishCS(uint3 gtid : SV_GroupThreadID)
{
    const float2 sum = SolverFinishSumDf(M2PartialF2In, M2Uniforms.PartialCount, gtid.x);

    if (gtid.x == 0u)
    {
        const float meanT = (M2Uniforms.CellCount > 0u) ? (sum.x / float(M2Uniforms.CellCount)) : 0.0f;
        const float4 cur = M2WindScalarsIn[0];
        M2WindScalarsOut[0] = float4(cur.x, meanT, cur.z, 0.0f);
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void WindsRingMeanCS(uint3 tid : SV_DispatchThreadID)
{
    const uint r = tid.x;

    if (r >= M2Uniforms.RingCount)
    {
        return;
    }

    const uint begin = M2RingStartIn[r];
    const uint end = M2RingStartIn[r + 1u];
    const uint mBase = M2Uniforms.MonthIndex * M2Uniforms.CellCount;
    float sum = 0.0f;

    for (uint e = begin; e < end; ++e)
    {
        sum += M2TempSlMonthlyIn[mBase + M2RingCellsIn[e]];
    }

    M2RingMeanTOut[r] = sum / max(float(end - begin), 1.0f);
}

// 1 workgroup per longitude bin (72 workgroups): zero atomics, exact softmax MSE latitude.
[shader("compute")]
[numthreads(1, 1, 1)]
void WindsRawItczCS(uint3 gid : SV_GroupID)
{
    const uint b = gid.x;

    if (b >= k_M2LonBins)
    {
        return;
    }

    const uint begin = M2LonBinStartIn[b];
    const uint end = M2LonBinStartIn[b + 1u];
    const uint mBase = M2Uniforms.MonthIndex * M2Uniforms.CellCount;
    float maxMse = -1.0e30f;

    for (uint e = begin; e < end; ++e)
    {
        const uint cell = M2LonBinCellsIn[e];
        const float tSl = M2TempSlMonthlyIn[mBase + cell];
        const float qSat = M2SaturationSpecificHumidity(tSl, k_M2EarthPressurePa);
        const float mse = k_M2CpAir * (tSl + k_M2KelvinOffset) + k_M2Lv * M2Uniforms.RelHumidity * qSat;
        maxMse = max(maxMse, mse);
    }

    float latNum = 0.0f;
    float latDen = 0.0f;

    for (uint e = begin; e < end; ++e)
    {
        const uint cell = M2LonBinCellsIn[e];
        const float tSl = M2TempSlMonthlyIn[mBase + cell];
        const float qSat = M2SaturationSpecificHumidity(tSl, k_M2EarthPressurePa);
        const float mse = k_M2CpAir * (tSl + k_M2KelvinOffset) + k_M2Lv * M2Uniforms.RelHumidity * qSat;
        const float delta = (mse - maxMse) / k_M2MseSoftScale;

        if (delta < -30.0f)
        {
            continue;
        }

        const float w = exp(delta);
        latNum += w * M2CellLonFracLatIn[cell].y;
        latDen += w;
    }

    M2RawItczOut[b] = (latDen > 0.0f) ? (latNum / latDen) : 0.0f;
}

[shader("compute")]
[numthreads(72, 1, 1)]
void WindsSmoothItczCS(uint3 tid : SV_DispatchThreadID)
{
    const uint b = tid.x;

    if (b >= k_M2LonBins)
    {
        return;
    }

    const float sigma = max(M2Uniforms.ItczSigmaBins, 1.0f);
    const int radius = M2Uniforms.ItczRadius;
    float wSum = 0.0f;
    float vSum = 0.0f;

    for (int d = -radius; d <= radius; ++d)
    {
        const float off = float(d) / sigma;
        const float w = exp(-0.5f * off * off);
        const uint idx = uint((int(b) + d + int(k_M2LonBins)) % int(k_M2LonBins));
        wSum += w;
        vSum += w * M2RawItczIn[idx];
    }

    const float smoothRaw = vSum / max(wSum, 1e-12f);
    const float limitDeg = max(M2Uniforms.HadleyWidthDeg, 1.0f);
    const float ratio = smoothRaw / limitDeg;
    const float r2 = ratio * ratio;
    M2SmoothItczOut[b] = smoothRaw / pow(1.0f + r2 * r2, 0.25f);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void WindsPressureCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= M2Uniforms.CellCount)
    {
        return;
    }

    const uint mBase = M2Uniforms.MonthIndex * M2Uniforms.CellCount;
    const float2 lonLat = M2CellLonFracLatIn[i];
    const float itczDeg = M2InterpolateItczDeg(lonLat.x);
    const float absSin = abs(M2CellDirSinLatIn[i].w);
    const float pT = clamp((absSin - 0.80f) / 0.18f, 0.0f, 1.0f);
    const float polarTaper = 1.0f - (pT * pT * (3.0f - 2.0f * pT));
    const float itczEff = itczDeg * polarTaper;

    const float zonalWeight = M2WindScalarsIn[0].x;
    const float globalMeanT = M2WindScalarsIn[0].y;
    const float globalBlend = (1.0f - zonalWeight) * k_M2HighObliqGlobalThermalWeight;
    const float ringMean = M2RingMeanTIn[M2CellRingIdxIn[i]];
    const float tVal = M2TempSlMonthlyIn[mBase + i];
    const float tAnomRing = clamp(tVal - ringMean, -25.0f, 25.0f);
    const float tAnomGlobal = clamp(tVal - globalMeanT, -35.0f, 35.0f);
    const float tAnom = (1.0f - globalBlend) * tAnomRing + globalBlend * tAnomGlobal;
    const float pThermal = -k_M2ThermalLowPaPerK * tAnom;

    float pZonal = 0.0f;

    if ((M2Uniforms.Flags & k_M2FlagTidalLock) == 0u)
    {
        pZonal = zonalWeight * M2ZonalPressureTemplate(lonLat.y - itczEff, M2Uniforms.HadleyWidthDeg, M2Uniforms.BandCount);
    }

    M2PressureOut[i] = pZonal + pThermal;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void WindsGeostrophicCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= M2Uniforms.CellCount)
    {
        return;
    }

    const float p0 = M2PressureIn[i];
    const uint4 nbrs = M2EdgeNbrIn[i];
    float a00 = 0.0f;
    float a01 = 0.0f;
    float a11 = 0.0f;
    float b0 = 0.0f;
    float b1 = 0.0f;

    [unroll]
    for (uint e = 0u; e < 4u; ++e)
    {
        const uint nb = nbrs[e];
        const float3 chord = M2CellDirSinLatIn[nb].xyz - M2CellDirSinLatIn[i].xyz;
        const float dx = dot(chord, M2CellBasisEastIn[i].xyz) * M2Uniforms.RadiusM;
        const float dy = dot(chord, M2CellBasisNorthIn[i].xyz) * M2Uniforms.RadiusM;
        const float dp = M2PressureIn[nb] - p0;
        const float w = 1.0f / max(dx * dx + dy * dy, 1.0f);
        a00 += w * dx * dx;
        a01 += w * dx * dy;
        a11 += w * dy * dy;
        b0 += w * dx * dp;
        b1 += w * dy * dp;
    }

    const float det = a00 * a11 - a01 * a01;
    float gx = 0.0f;
    float gy = 0.0f;

    if (det > 1e-18f)
    {
        gx = -((a11 * b0 - a01 * b1) / det) / k_M2RhoAirWind;
        gy = -((-a01 * b0 + a00 * b1) / det) / k_M2RhoAirWind;
    }

    const float coriolis = 2.0f * M2Uniforms.RotationRateRadS * M2CellDirSinLatIn[i].w;
    const float friction = M2IsConnectedOcean(M2CellMaskFlagsIn[i]) ? k_M2EpsOcean : k_M2EpsLand;
    const float denom = friction * friction + coriolis * coriolis;
    float ue = (friction * gx + coriolis * gy) / denom;
    float un = (friction * gy - coriolis * gx) / denom;
    const float speed = sqrt(ue * ue + un * un);

    if (speed > k_M2MaxWindSpeedMS)
    {
        const float scale = k_M2MaxWindSpeedMS / speed;
        ue *= scale;
        un *= scale;
    }

    const uint mIdx = M2Uniforms.MonthIndex * M2Uniforms.CellCount + i;
    MonthlyWindEastOut[mIdx] = ue;
    MonthlyWindNorthOut[mIdx] = un;
    M2AnnualWindRW[i] += float2(ue / 12.0f, un / 12.0f);
}
