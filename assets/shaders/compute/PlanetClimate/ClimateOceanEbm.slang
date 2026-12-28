implementing ClimateSphere;

// =============================================================================
// GPU Insolation Projection, Bhatnagar (2026) 2-Layer Dynamical Slab Ocean, and EBM Assembly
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
    float SeaIceFreezeC;
    float OceanInitMode;    // 1.0 on A3 initial pass (use init temp 15 C), 0.0 on Picard/A9 (use EwT0In)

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
    float OceanDeepLayerM;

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
    float MgC2TauRad;
    float MgAlphaOcean;
    float MgAlphaLand;

    float ClearSkyOceanAlbedo;
    float ClearSkyLandAlbedo;
    float ClearSkyBlueIceAlbedo;
    float ClearSkySnowAlbedo;

    float RadLnTauCo2Base;
    float RadLnTauH2oRh;
    float RadInvCntDenom;
    float RadGreyFloorEpsSigma;

    float RadExtraLwWM2;
    float RadAerosolSwTrans;
    float RadMarineSulfateDelta;
    float RadCloudLwMaxWM2;

    float RadSlowDeck;
    float RadInvMaxTidalQ;
    float RadInvMidPressurePa;
    float RadDryGammaLr;

    float RadLvOverRd;
    float RadLv2OverCpRv;
    float RadInvAreaM2;
    float HadleyWindScale;
};

internal static const uint k_EwFlagPinFirstCell = 1u;
internal static const uint k_EwFlagTidalLock = 2u;
internal static const uint k_EwFlagHasOcean = 4u;
internal static const uint k_EwFlagHasWinds = 8u;
internal static const uint k_EwFlagIceStartCold = 16u;
internal static const uint k_EwFlagBroadcastAnnual = 32u;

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
internal static const float k_EwRhoOcean = 1026.0f;
internal static const float k_EwRhoWater = 1025.0f;
internal static const float k_EwCpOcean = 3994.0f;
internal static const float k_EwCpWater = 3990.0f;
internal static const float k_EwLv = 2.5e6f;
internal static const float k_EwEkmanEps = 2.0e-5f;
internal static const float k_EwKappaGm = 2000.0f;
internal static const float k_EwSigmaMax = 0.002f;
internal static const float k_EwDOcean = 8000.0f;
internal static const float k_EwDeepDtMin = 1.0f;
internal static const float k_EwMaxSvTransport = 1.0e4f;
internal static const float k_EwMaxMassFlux = 2.0e4f;
internal static const float k_EwMaxHeatFluxWM2 = 180.0f;
internal static const float k_EwDeepRelaxSeconds = 14.0f * 86400.0f;
internal static const float k_EwSecondsPerDay = 86400.0f;
internal static const float k_EwCullumKappa = 1.0e-4f;
internal static const float k_EwCullumAlpha = 2.0e-4f;
internal static const float k_EwCullumRefSinLat = 0.573576436f;
internal static const float k_EwCullumCoeff = 0.50f;
internal static const float k_EwCullumEarthBasinScale = 0.35f;
internal static const float k_EwAlphaAdv = 0.2f;
internal static const float k_EwAlbedoOcean = 0.257f;
internal static const float k_EwLandFreezeC = 0.0f;
internal static const float k_EwSeaIceFreezeC = -1.8f;
internal static const float k_EwMaxWindSpeedMS = 35.0f;
internal static const float k_EwMaxAnomSpeedMS = 18.0f;
internal static const float k_EwMseSoftScale = 1000.0f;
internal static const float k_EwRv = 461.5f;
internal static const float k_EwKelvinOffset = 273.15f;

ConstantBuffer<ClimateEnergyWindsUniforms> EwUniforms;

struct EnergyWindsBuffers
{
    ReadBuffer<float4> CellDirSinLat;
    ReadBuffer<float4> CellBasisEast;
    ReadBuffer<float4> CellBasisNorth;
    ReadBuffer<uint> CellRingIdx;
    ReadBuffer<uint> CellMaskFlags;
    ReadBuffer<float2> SurfaceProps;
    ReadBuffer<uint4> EdgeNbr;
    ReadBuffer<float4> EdgeLenM;
    ReadBuffer<float4> EdgeDistM;
    ReadBuffer<float4> EdgeGeom;
    ReadBuffer<float4> EdgeNormX;
    ReadBuffer<float4> EdgeNormY;
    ReadBuffer<float4> EdgeNormZ;
    ReadBuffer<uint4> LapNbr03;
    ReadBuffer<uint4> LapNbr47;
    ReadBuffer<float4> LapGeom03;
    ReadBuffer<float4> LapGeom47;

    [ls_resource_tags("Access:WriteOnly SameAs:EnergyWinds.PartialF4")]
    ReadWriteBuffer<float4> PartialF4Out;
    [ls_resource_tags("SameAs:EnergyWinds.PartialF4")]
    ReadBuffer<float4> PartialF4In;
};

struct ThermalBuffers
{
    ReadBuffer<float> RingW0;
    ReadBuffer<float> RingW1Re;
    ReadBuffer<float> RingW1Im;
    ReadBuffer<float> RingW2Re;
    ReadBuffer<float> RingW2Im;
    ReadBuffer<float> TidalQ;

    [ls_resource_tags("SameAs:Thermal.AlbedoMonthly")]
    ReadBuffer<float> AlbedoMonthlyIn;
    [ls_resource_tags("SameAs:Thermal.AlbedoMonthly")]
    ReadWriteBuffer<float> AlbedoMonthlyRW;

    [ls_resource_tags("SameAs:Thermal.F0")]
    ReadBuffer<float> F0In;
    [ls_resource_tags("Access:WriteOnly SameAs:Thermal.F0")]
    ReadWriteBuffer<float> F0Out;
    [ls_resource_tags("SameAs:Thermal.F1")]
    ReadBuffer<float2> F1In;
    [ls_resource_tags("Access:WriteOnly SameAs:Thermal.F1")]
    ReadWriteBuffer<float2> F1Out;
    [ls_resource_tags("SameAs:Thermal.F2")]
    ReadBuffer<float2> F2In;
    [ls_resource_tags("Access:WriteOnly SameAs:Thermal.F2")]
    ReadWriteBuffer<float2> F2Out;

    [ls_resource_tags("SameAs:Thermal.T0")]
    ReadBuffer<float> T0In;
    [ls_resource_tags("Access:WriteOnly SameAs:Thermal.T0")]
    ReadWriteBuffer<float> T0Out;
    [ls_resource_tags("SameAs:Thermal.T1")]
    ReadBuffer<float2> T1In;
    [ls_resource_tags("Access:WriteOnly SameAs:Thermal.T1")]
    ReadWriteBuffer<float2> T1Out;
    [ls_resource_tags("SameAs:Thermal.T2")]
    ReadBuffer<float2> T2In;
    [ls_resource_tags("Access:WriteOnly SameAs:Thermal.T2")]
    ReadWriteBuffer<float2> T2Out;

    [ls_resource_tags("SameAs:Thermal.CellD")]
    ReadBuffer<float> CellDIn;
    [ls_resource_tags("Access:WriteOnly SameAs:Thermal.CellD")]
    ReadWriteBuffer<float> CellDOut;
    [ls_resource_tags("SameAs:Thermal.HeatCap")]
    ReadBuffer<float> HeatCapIn;
    [ls_resource_tags("Access:WriteOnly SameAs:Thermal.HeatCap")]
    ReadWriteBuffer<float> HeatCapOut;
    [ls_resource_tags("SameAs:Thermal.Beff")]
    ReadBuffer<float> BeffIn;
    [ls_resource_tags("Access:WriteOnly SameAs:Thermal.Beff")]
    ReadWriteBuffer<float> BeffOut;
    [ls_resource_tags("SameAs:Thermal.PrevT0")]
    ReadBuffer<float> PrevT0In;
    [ls_resource_tags("Access:WriteOnly SameAs:Thermal.PrevT0")]
    ReadWriteBuffer<float> PrevT0Out;
    [ls_resource_tags("SameAs:Thermal.CloudFracMean")]
    ReadBuffer<float> CloudFracMeanIn;
    [ls_resource_tags("SameAs:Thermal.CloudFracMean")]
    ReadWriteBuffer<float> CloudFracMeanRW;
    [ls_resource_tags("SameAs:Thermal.OlrMeanWM2")]
    ReadBuffer<float> OlrMeanIn;
    [ls_resource_tags("SameAs:Thermal.OlrMeanWM2")]
    ReadWriteBuffer<float> OlrMeanRW;

    [ls_resource_tags("SameAs:Thermal.TempSlMonthly")]
    ReadBuffer<float> TempSlMonthlyIn;
    [ls_resource_tags("Access:WriteOnly SameAs:Thermal.TempSlMonthly")]
    ReadWriteBuffer<float> TempSlMonthlyOut;

    [ls_resource_tags("SameAs:Thermal.MonthlyTempC")]
    ReadBuffer<float> MonthlyTempCIn;
    [ls_resource_tags("Access:WriteOnly SameAs:Thermal.MonthlyTempC")]
    ReadWriteBuffer<float> MonthlyTempCOut;
    [ls_resource_tags("Access:WriteOnly SameAs:Thermal.MonthlySeaIce")]
    ReadWriteBuffer<float> MonthlySeaIceOut;
    [ls_resource_tags("SameAs:Thermal.SeaIceFrac")]
    ReadBuffer<float> SeaIceFracIn;
    [ls_resource_tags("Access:WriteOnly SameAs:Thermal.SeaIceFrac")]
    ReadWriteBuffer<float> SeaIceFracOut;
    [ls_resource_tags("Access:WriteOnly SameAs:Thermal.TempMeanC")]
    ReadWriteBuffer<float> TempMeanCOut;
    [ls_resource_tags("Access:WriteOnly SameAs:Thermal.TempAmpC")]
    ReadWriteBuffer<float> TempAmpCOut;
};

struct OceanBuffers
{
    [ls_resource_tags("SameAs:Ocean.WindStress")]
    ReadBuffer<float2> WindStressIn;
    [ls_resource_tags("Access:WriteOnly SameAs:Ocean.WindStress")]
    ReadWriteBuffer<float2> WindStressOut;
    [ls_resource_tags("SameAs:Ocean.Ekman")]
    ReadBuffer<float2> EkmanIn;
    [ls_resource_tags("Access:WriteOnly SameAs:Ocean.Ekman")]
    ReadWriteBuffer<float2> EkmanOut;
    [ls_resource_tags("SameAs:Ocean.MassFlux")]
    ReadBuffer<float2> MassFluxIn;
    [ls_resource_tags("SameAs:Ocean.MassFlux")]
    ReadWriteBuffer<float2> MassFluxRW;
    [ls_resource_tags("SameAs:Ocean.DeepTempC")]
    ReadBuffer<float> DeepTempCIn;
    [ls_resource_tags("SameAs:Ocean.DeepTempC")]
    ReadWriteBuffer<float> DeepTempCRW;
    [ls_resource_tags("SameAs:Ocean.DeepTempNext")]
    ReadBuffer<float> DeepTempNextIn;
    [ls_resource_tags("Access:WriteOnly SameAs:Ocean.DeepTempNext")]
    ReadWriteBuffer<float> DeepTempNextOut;
    [ls_resource_tags("SameAs:Ocean.HeatFluxWM2")]
    ReadBuffer<float> HeatFluxWM2In;
    [ls_resource_tags("SameAs:Ocean.HeatFluxWM2")]
    ReadWriteBuffer<float> HeatFluxWM2RW;
    [ls_resource_tags("SameAs:Ocean.Stats")]
    ReadBuffer<float4> StatsIn;
    [ls_resource_tags("SameAs:Ocean.Stats")]
    ReadWriteBuffer<float4> StatsRW;
    [ls_resource_tags("SameAs:Ocean.UpwellingMS")]
    ReadBuffer<float> UpwellingMSIn;
    [ls_resource_tags("Access:WriteOnly SameAs:Ocean.UpwellingMS")]
    ReadWriteBuffer<float> UpwellingMSOut;
    [ls_resource_tags("Access:WriteOnly SameAs:Ocean.UpwellingMDay")]
    ReadWriteBuffer<float> UpwellingMDayOut;
};

struct WindsBuffers
{
    ReadBuffer<uint> RingStart;
    ReadBuffer<uint> RingCells;
    ReadBuffer<float> RingSinLat;
    ReadBuffer<uint> LonBinStart;
    ReadBuffer<uint> LonBinCells;
    ReadBuffer<float2> CellLonFracLat;

    [ls_resource_tags("SameAs:Winds.AnnualWind")]
    ReadWriteBuffer<float2> AnnualWindRW;
    [ls_resource_tags("SameAs:Winds.AnnualWind")]
    ReadBuffer<float2> AnnualWindIn;
    [ls_resource_tags("SameAs:Winds.RingMeanT")]
    ReadBuffer<float> RingMeanTIn;
    [ls_resource_tags("Access:WriteOnly SameAs:Winds.RingMeanT")]
    ReadWriteBuffer<float> RingMeanTOut;
    [ls_resource_tags("SameAs:Winds.RawItcz")]
    ReadBuffer<float> RawItczIn;
    [ls_resource_tags("Access:WriteOnly SameAs:Winds.RawItcz")]
    ReadWriteBuffer<float> RawItczOut;
    [ls_resource_tags("SameAs:Winds.SmoothItcz")]
    ReadBuffer<float> SmoothItczIn;
    [ls_resource_tags("Access:WriteOnly SameAs:Winds.SmoothItcz")]
    ReadWriteBuffer<float> SmoothItczOut;
    [ls_resource_tags("SameAs:Winds.RingZonalTauV")]
    ReadBuffer<float2> RingZonalTauVIn;
    [ls_resource_tags("Access:WriteOnly SameAs:Winds.RingZonalTauV")]
    ReadWriteBuffer<float2> RingZonalTauVOut;
    [ls_resource_tags("SameAs:Winds.RingRawTauMean")]
    ReadBuffer<float> RingRawTauMeanIn;
    [ls_resource_tags("Access:WriteOnly SameAs:Winds.RingRawTauMean")]
    ReadWriteBuffer<float> RingRawTauMeanOut;
    [ls_resource_tags("SameAs:Winds.AnnualZonalWind")]
    ReadBuffer<float4> AnnualZonalWindIn;
    [ls_resource_tags("Access:WriteOnly SameAs:Winds.AnnualZonalWind")]
    ReadWriteBuffer<float4> AnnualZonalWindOut;
    [ls_resource_tags("SameAs:Winds.RawStress")]
    ReadBuffer<float2> RawStressIn;
    [ls_resource_tags("Access:WriteOnly SameAs:Winds.RawStress")]
    ReadWriteBuffer<float2> RawStressOut;
    [ls_resource_tags("SameAs:Winds.AnnualSurfaceTau")]
    ReadWriteBuffer<float2> AnnualSurfaceTauRW;
    [ls_resource_tags("SameAs:Winds.Scalars")]
    ReadBuffer<float4> ScalarsIn;
    [ls_resource_tags("SameAs:Winds.Scalars")]
    ReadWriteBuffer<float4> ScalarsRW;
    [ls_resource_tags("Access:WriteOnly SameAs:Winds.ItczMonthly")]
    ReadWriteBuffer<float> ItczMonthlyOut;
    [ls_resource_tags("SameAs:Winds.MonthlyWindEast")]
    ReadBuffer<float> MonthlyWindEastIn;
    [ls_resource_tags("Access:WriteOnly SameAs:Winds.MonthlyWindEast")]
    ReadWriteBuffer<float> MonthlyWindEastOut;
    [ls_resource_tags("SameAs:Winds.MonthlyWindNorth")]
    ReadBuffer<float> MonthlyWindNorthIn;
    [ls_resource_tags("Access:WriteOnly SameAs:Winds.MonthlyWindNorth")]
    ReadWriteBuffer<float> MonthlyWindNorthOut;
};

[ls_resource_tags("energy_winds")]
BindingGroup<EnergyWindsBuffers> EnergyWinds;

[ls_resource_tags("thermal")]
BindingGroup<ThermalBuffers> Thermal;

[ls_resource_tags("ocean")]
BindingGroup<OceanBuffers> Ocean;

[ls_resource_tags("winds")]
BindingGroup<WindsBuffers> Winds;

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

internal bool EwIsIceFreeOcean(uint cell)
{
    return EwIsConnectedOcean(EnergyWinds.CellMaskFlags[cell]) && Thermal.SeaIceFracIn[cell] < 0.5f;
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
    const float3 chord = EnergyWinds.CellDirSinLat[neighbor].xyz - EnergyWinds.CellDirSinLat[cell].xyz;
    const float east = dot(chord, EnergyWinds.CellBasisEast[cell].xyz);
    const float north = dot(chord, EnergyWinds.CellBasisNorth[cell].xyz);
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
    const float itcz0 = Winds.SmoothItczIn[uint(b0)];
    const float itcz1 = Winds.SmoothItczIn[uint(b1)];
    return itcz0 + frac * (itcz1 - itcz0);
}

internal float2 EwTangentDivergence(uint cell, ReadBuffer<float2> vec_in, bool zero_flux_coast)
{
    const float2 v0 = vec_in[cell];
    const uint4 nbrs = EnergyWinds.EdgeNbr[cell];
    const float4 lens = EnergyWinds.EdgeLenM[cell];
    float fluxSum = 0.0f;

    [unroll]
    for (uint e = 0u; e < 4u; ++e)
    {
        const uint nb = nbrs[e];

        if (zero_flux_coast && !EwIsConnectedOcean(EnergyWinds.CellMaskFlags[nb]))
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
    const bool isOcean = EwIsConnectedOcean(EnergyWinds.CellMaskFlags[i]);
    const bool iceCold = (EwUniforms.Flags & k_EwFlagIceStartCold) != 0u;
    const bool lockedToStar = (EwUniforms.Flags & k_EwFlagTidalLock) != 0u;
    const float cloudAlb = lockedToStar
        ? (k_RadCloudAlbedoLockedFast + k_RadCloudAlbedoLockedSlowDelta * EwUniforms.RadSlowDeck)
        : k_RadCloudAlbedoRotating;
    const float cloudAlbOcean = clamp(cloudAlb + EwUniforms.RadMarineSulfateDelta, 0.05f, 0.92f);

    float initAlbedo;
    float initCloud;

    if (iceCold)
    {
        const float raw = EwUniforms.ClearSkySnowAlbedo;
        initAlbedo = clamp(1.0f - (1.0f - raw) * EwUniforms.RadAerosolSwTrans, 0.05f, 0.95f);
        initCloud = 0.15f;
    }
    else
    {
        const float landAlb = clamp(EnergyWinds.SurfaceProps[i].x, 0.05f, 0.85f);
        const float clearAlb = isOcean ? EwUniforms.ClearSkyOceanAlbedo : landAlb;
        initCloud = isOcean ? 0.55f : 0.40f;
        const float effCloudAlb = isOcean ? cloudAlbOcean : cloudAlb;
        const float raw = clearAlb + initCloud * (effCloudAlb - clearAlb);
        initAlbedo = clamp(1.0f - (1.0f - raw) * EwUniforms.RadAerosolSwTrans, 0.05f, 0.95f);
    }

    [unroll]
    for (uint m = 0u; m < k_EwMonths; ++m)
    {
        Thermal.AlbedoMonthlyRW[m * n + i] = initAlbedo;
    }

    Thermal.SeaIceFracOut[i] = iceCold ? 1.0f : 0.0f;
    Thermal.CloudFracMeanRW[i] = initCloud;
    Thermal.T0Out[i] = 15.0f;
    Ocean.DeepTempCRW[i] = EwUniforms.SeaIceFreezeC;
    Thermal.T1Out[i] = float2(0.0f, 0.0f);
    Thermal.T2Out[i] = float2(0.0f, 0.0f);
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
            meanAlbedo += Thermal.AlbedoMonthlyIn[m * n + i];
        }

        meanAlbedo /= 12.0f;
        const float coalbedo = clamp(1.0f - meanAlbedo, 0.0f, 1.0f);
        Thermal.F0Out[i] = Thermal.TidalQ[i] * coalbedo;
        Thermal.F1Out[i] = float2(0.0f, 0.0f);
        Thermal.F2Out[i] = float2(0.0f, 0.0f);
        return;
    }

    const uint rBase = EnergyWinds.CellRingIdx[i] * k_EwMonths;
    float f0 = 0.0f;
    float f1Re = 0.0f;
    float f1Im = 0.0f;
    float f2Re = 0.0f;
    float f2Im = 0.0f;

    [unroll]
    for (uint m = 0u; m < k_EwMonths; ++m)
    {
        const float coalbedo = 1.0f - clamp(Thermal.AlbedoMonthlyIn[m * n + i], 0.0f, 1.0f);
        const uint rm = rBase + m;
        f0 += Thermal.RingW0[rm] * coalbedo;
        f1Re += Thermal.RingW1Re[rm] * coalbedo;
        f1Im += Thermal.RingW1Im[rm] * coalbedo;
        f2Re += Thermal.RingW2Re[rm] * coalbedo;
        f2Im += Thermal.RingW2Im[rm] * coalbedo;
    }

    Thermal.F0Out[i] = f0;
    Thermal.F1Out[i] = float2(f1Re, f1Im);
    Thermal.F2Out[i] = float2(f2Re, f2Im);
}

// =============================================================================
// 2. Bhatnagar (2026) 2-layer dynamical slab ocean + Cullum (2014) MOC
// =============================================================================
internal static groupshared float s_EwMinShared[256];

internal float EwWorkgroupMinFloat(float value, uint gtid)
{
    s_EwMinShared[gtid] = value;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint stride = 128u; stride > 0u; stride >>= 1u)
    {
        if (gtid < stride)
        {
            s_EwMinShared[gtid] = min(s_EwMinShared[gtid], s_EwMinShared[gtid + stride]);
        }

        GroupMemoryBarrierWithGroupSync();
    }

    return s_EwMinShared[0];
}

[shader("compute")]
[numthreads(256, 1, 1)]
void OceanWindStressEkmanCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= EwUniforms.CellCount)
    {
        return;
    }

    if (!EwIsConnectedOcean(EnergyWinds.CellMaskFlags[i]))
    {
        Ocean.WindStressOut[i] = float2(0.0f, 0.0f);
        Ocean.EkmanOut[i] = float2(0.0f, 0.0f);
        return;
    }

    const float2 w = Winds.AnnualWindIn[i];
    const float speed = sqrt(w.x * w.x + w.y * w.y);
    const float2 tau = (EwUniforms.RhoAirKgM3 * k_EwDragCoeff * speed) * w;
    Ocean.WindStressOut[i] = tau;

    const float f = 2.0f * EwUniforms.RotationRateRadS * EnergyWinds.CellDirSinLat[i].w;
    const float epsSq = k_EwEkmanEps * k_EwEkmanEps;
    const float denom = epsSq + f * f;
    Ocean.EkmanOut[i] = float2((k_EwEkmanEps * tau.x + f * tau.y) / denom,
                           (k_EwEkmanEps * tau.y - f * tau.x) / denom);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void OceanSverdrupBlendCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= EwUniforms.CellCount)
    {
        return;
    }

    if (!EwIsConnectedOcean(EnergyWinds.CellMaskFlags[i]))
    {
        Ocean.MassFluxRW[i] = float2(0.0f, 0.0f);
        return;
    }

    const float2 tau0 = Ocean.WindStressIn[i];
    const float3 east0 = EnergyWinds.CellBasisEast[i].xyz;
    const float3 north0 = EnergyWinds.CellBasisNorth[i].xyz;
    const float3 c0 = tau0.y * east0 - tau0.x * north0;
    const uint4 nbrs = EnergyWinds.EdgeNbr[i];
    const float4 lens = EnergyWinds.EdgeLenM[i];
    const float4 nx4 = EnergyWinds.EdgeNormX[i];
    const float4 ny4 = EnergyWinds.EdgeNormY[i];
    const float4 nz4 = EnergyWinds.EdgeNormZ[i];
    float fluxSum = 0.0f;

    [unroll]
    for (uint e = 0u; e < 4u; ++e)
    {
        const uint nb = nbrs[e];

        if (!EwIsConnectedOcean(EnergyWinds.CellMaskFlags[nb]))
        {
            continue;
        }

        const float2 tau1 = Ocean.WindStressIn[nb];
        const float3 c1 = tau1.y * EnergyWinds.CellBasisEast[nb].xyz - tau1.x * EnergyWinds.CellBasisNorth[nb].xyz;
        const float3 edgeNorm = float3(nx4[e], ny4[e], nz4[e]);
        fluxSum += dot(0.5f * (c0 + c1), edgeNorm) * lens[e];
    }

    const float curl = fluxSum / max(EwUniforms.CellAreaM2, 1.0f);
    const float twoOmega = 2.0f * EwUniforms.RotationRateRadS;
    const float invRadius = 1.0f / max(EwUniforms.RadiusM, 1.0f);
    const float f = twoOmega * EnergyWinds.CellDirSinLat[i].w;
    const float beta = (twoOmega * invRadius) * EnergyWinds.CellBasisEast[i].w;
    const float betaFloor = 0.25f * k_EwEkmanEps * invRadius;
    const float mSvRaw = (curl * beta) / (beta * beta + betaFloor * betaFloor);
    const float mSv = clamp(mSvRaw, -k_EwMaxSvTransport, k_EwMaxSvTransport);
    const float wSv = exp(-(f * f) / (k_EwEkmanEps * k_EwEkmanEps));

    const float2 mEk = Ocean.EkmanIn[i];
    Ocean.MassFluxRW[i] = float2(mEk.x, (1.0f - wSv) * mEk.y + wSv * mSv);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void OceanAddGmFluxCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= EwUniforms.CellCount)
    {
        return;
    }

    if (!EwIsConnectedOcean(EnergyWinds.CellMaskFlags[i]))
    {
        return;
    }

    const bool initMode = (EwUniforms.OceanInitMode > 0.5f);
    const float tFreeze = EwUniforms.SeaIceFreezeC;
    const float tS0 = max(initMode ? 15.0f : Thermal.T0In[i], tFreeze);
    const float tD0 = Ocean.DeepTempCIn[i];
    const uint4 nbrs = EnergyWinds.EdgeNbr[i];
    const float4 lens = EnergyWinds.EdgeLenM[i];
    const float4 nx4 = EnergyWinds.EdgeNormX[i];
    const float4 ny4 = EnergyWinds.EdgeNormY[i];
    const float4 nz4 = EnergyWinds.EdgeNormZ[i];
    float3 g3 = float3(0.0f, 0.0f, 0.0f);

    [unroll]
    for (uint e = 0u; e < 4u; ++e)
    {
        const uint nb = nbrs[e];

        if (!EwIsConnectedOcean(EnergyWinds.CellMaskFlags[nb]))
        {
            continue;
        }

        const float tS1 = max(initMode ? 15.0f : Thermal.T0In[nb], tFreeze);
        const float w = 0.5f * (tS1 - tS0) * lens[e];
        g3 += w * float3(nx4[e], ny4[e], nz4[e]);
    }

    const float invArea = 1.0f / max(EwUniforms.CellAreaM2, 1.0f);
    g3 *= invArea;

    const float dTdx = dot(g3, EnergyWinds.CellBasisEast[i].xyz);
    const float dTdy = dot(g3, EnergyWinds.CellBasisNorth[i].xyz);
    const float hS = max(EwUniforms.OceanMixedLayerM, 10.0f);
    const float hD = max(EwUniforms.OceanDeepLayerM, 30.0f);
    const float hTherm = 1.5f * (hS + hD);
    const float dTvert = max(tS0 - tD0, k_EwDeepDtMin);
    const float2 sig = float2(dTdx, dTdy) * (-hTherm / dTvert);
    const float sigMag = length(sig);
    const float isoCap = k_EwSigmaMax / sqrt(sigMag * sigMag + k_EwSigmaMax * k_EwSigmaMax);
    const float2 mGm = (k_EwRhoOcean * k_EwKappaGm * isoCap) * sig;

    Ocean.MassFluxRW[i] = Ocean.MassFluxRW[i] + mGm;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void OceanStatsAndAbyssCS(uint3 gtid : SV_GroupThreadID)
{
    const uint n = EwUniforms.CellCount;
    const bool initMode = (EwUniforms.OceanInitMode > 0.5f);
    float localMinT = 1.0e9f;
    float localOceanCnt = 0.0f;
    float localEqSum = 0.0f;
    float localEqCnt = 0.0f;
    float localPoleSum = 0.0f;
    float localPoleCnt = 0.0f;

    for (uint i = gtid.x; i < n; i += 256u)
    {
        if (!EwIsConnectedOcean(EnergyWinds.CellMaskFlags[i]))
        {
            continue;
        }

        const float tS = initMode ? 15.0f : Thermal.T0In[i];
        const float absSin = abs(EnergyWinds.CellDirSinLat[i].w);
        localMinT = min(localMinT, tS);
        localOceanCnt += 1.0f;

        if (absSin < 0.25f)
        {
            localEqSum += tS;
            localEqCnt += 1.0f;
        }
        else if (absSin > 0.70f)
        {
            localPoleSum += tS;
            localPoleCnt += 1.0f;
        }
    }

    const float minT = EwWorkgroupMinFloat(localMinT, gtid.x);
    GroupMemoryBarrierWithGroupSync();
    const float4 sums0 = EwWorkgroupSumFloat4(float4(localOceanCnt, localEqSum, localEqCnt, localPoleSum), gtid.x);
    GroupMemoryBarrierWithGroupSync();
    const float poleCnt = SolverWorkgroupSumFloat(localPoleCnt, gtid.x);

    if (gtid.x == 0u)
    {
        const float oceanFrac = sums0.x / max(float(n), 1.0f);
        const float barrierFactor = clamp((1.0f - oceanFrac) / 0.15f, 0.0f, 1.0f);
        const float tEq = (sums0.z > 0.0f) ? (sums0.y / sums0.z) : 25.0f;
        const float tPole = (poleCnt > 0.0f) ? (sums0.w / poleCnt) : 0.0f;
        const float deltaT = max(tEq - tPole, 0.0f);
        float mocEffPW = 0.0f;

        if (barrierFactor > 1.0e-4f && sums0.x > 0.0f && deltaT > 0.5f)
        {
            const float omega = max(abs(EwUniforms.RotationRateRadS), 1.0e-9f);
            const float fRef = 2.0f * omega * k_EwCullumRefSinLat;
            const float dt = clamp(deltaT, 1.0f, 80.0f);
            const float len = 1.0e7f * max(EwUniforms.RadiusM / 6371000.0f, 0.1f);
            const float g = max(EwUniforms.GravityMS2, 0.1f);
            const float l2 = len * len;
            const float dt2 = dt * dt;
            const float numer = (k_EwCullumKappa * k_EwCullumKappa) * g * k_EwCullumAlpha * (l2 * l2) * (dt2 * dt2);
            const float qFullPW = k_EwCullumCoeff * k_EwRhoOcean * k_EwCpOcean
                * pow(max(numer / fRef, 0.0f), 1.0f / 3.0f) * 1.0e-15f;
            mocEffPW = qFullPW * k_EwCullumEarthBasinScale * barrierFactor;
        }

        const float abyssT = (sums0.x > 0.0f) ? clamp(minT, -1.8f, 12.0f) : EwUniforms.SeaIceFreezeC;
        Ocean.StatsRW[0] = float4(abyssT, sums0.x, mocEffPW, 0.0f);
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void OceanDeepInitCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= EwUniforms.CellCount)
    {
        return;
    }

    const float tFreeze = EwUniforms.SeaIceFreezeC;

    if (!EwIsConnectedOcean(EnergyWinds.CellMaskFlags[i]))
    {
        Ocean.DeepTempCRW[i] = tFreeze;
        return;
    }

    const bool initMode = (EwUniforms.OceanInitMode > 0.5f);
    const float tS = max(initMode ? 15.0f : Thermal.T0In[i], tFreeze);
    const float abyssT = Ocean.StatsIn[0].x;
    const float tTarget = clamp(0.45f * tS + 0.55f * abyssT, tFreeze, tS);
    const float tInit = initMode ? tTarget : clamp(Ocean.DeepTempCRW[i], tFreeze, tS);
    Ocean.DeepTempCRW[i] = 0.5f * (tInit + tTarget);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void OceanSlabFluxDivCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= EwUniforms.CellCount)
    {
        return;
    }

    const float tFreeze = EwUniforms.SeaIceFreezeC;

    if (!EwIsConnectedOcean(EnergyWinds.CellMaskFlags[i]))
    {
        Ocean.UpwellingMSOut[i] = 0.0f;
        Ocean.UpwellingMDayOut[i] = 0.0f;
        Ocean.HeatFluxWM2RW[i] = 0.0f;
        Ocean.DeepTempNextOut[i] = tFreeze;
        return;
    }

    const bool initMode = (EwUniforms.OceanInitMode > 0.5f);
    const float tS0 = max(initMode ? 15.0f : Thermal.T0In[i], tFreeze);
    const float tD0 = Ocean.DeepTempCIn[i];
    const float2 mf0 = Ocean.MassFluxIn[i];
    const float3 m3_0 = mf0.x * EnergyWinds.CellBasisEast[i].xyz + mf0.y * EnergyWinds.CellBasisNorth[i].xyz;
    const uint4 nbrs = EnergyWinds.EdgeNbr[i];
    const float4 lens = EnergyWinds.EdgeLenM[i];
    const float4 geoms = EnergyWinds.EdgeGeom[i];
    const float4 nx4 = EnergyWinds.EdgeNormX[i];
    const float4 ny4 = EnergyWinds.EdgeNormY[i];
    const float4 nz4 = EnergyWinds.EdgeNormZ[i];

    const float hS = max(EwUniforms.OceanMixedLayerM, 10.0f);
    const float hD = max(EwUniforms.OceanDeepLayerM, 30.0f);
    const float diffCoeffS = k_EwRhoOcean * k_EwCpOcean * hS * k_EwDOcean;
    const float diffCoeffD = k_EwRhoOcean * k_EwCpOcean * hD * k_EwDOcean;
    const float cDeep = k_EwRhoOcean * k_EwCpOcean * hD;

    float massDivSum = 0.0f;
    float divQNetSum = 0.0f;
    float divQdSum = 0.0f;
    float coeffSum = 0.0f;

    [unroll]
    for (uint e = 0u; e < 4u; ++e)
    {
        const uint nb = nbrs[e];

        if (!EwIsConnectedOcean(EnergyWinds.CellMaskFlags[nb]))
        {
            continue;
        }

        const float2 mf1 = Ocean.MassFluxIn[nb];
        const float3 m3_1 = mf1.x * EnergyWinds.CellBasisEast[nb].xyz + mf1.y * EnergyWinds.CellBasisNorth[nb].xyz;
        const float3 edgeNorm = float3(nx4[e], ny4[e], nz4[e]);
        const float mRawFace = dot(0.5f * (m3_0 + m3_1), edgeNorm);

        const float edgeGeomArea = geoms[e] * EwUniforms.CellAreaM2;
        const float tS1 = max(initMode ? 15.0f : Thermal.T0In[nb], tFreeze);
        const float tD1 = Ocean.DeepTempCIn[nb];
        const float mFace = clamp(mRawFace, -k_EwMaxMassFlux, k_EwMaxMassFlux);
        const float edgeLen = lens[e];

        massDivSum += mFace * edgeLen;

        // Upwind two-layer heat flux: surface carries +M * T_s, deep return carries -M * T_d.
        const float tUpS = (mFace >= 0.0f) ? tS0 : tS1;
        const float tUpD = (mFace >= 0.0f) ? tD1 : tD0;
        const float qAdvNet = mFace * k_EwCpOcean * (tUpS - tUpD) * edgeLen;
        const float qAdvD = -mFace * k_EwCpOcean * tUpD * edgeLen;
        const float qDiffS = -diffCoeffS * edgeGeomArea * (tS1 - tS0);
        const float qDiffD = -diffCoeffD * edgeGeomArea * (tD1 - tD0);

        divQNetSum += qAdvNet + qDiffS + qDiffD;
        divQdSum += qAdvD + qDiffD;
        coeffSum += max(-mFace, 0.0f) * k_EwCpOcean * edgeLen + diffCoeffD * edgeGeomArea;
    }

    const float invArea = 1.0f / max(EwUniforms.CellAreaM2, 1.0f);
    const float wMS = (massDivSum * invArea) / k_EwRhoOcean;
    Ocean.UpwellingMSOut[i] = wMS;
    Ocean.UpwellingMDayOut[i] = wMS * k_EwSecondsPerDay;

    float fO = -(divQNetSum * invArea);
    const float mocEffPW = Ocean.StatsIn[0].z;

    if (mocEffPW > 0.0f)
    {
        const float sinLat = clamp(EnergyWinds.CellDirSinLat[i].w, -1.0f, 1.0f);
        const float cosLat = max(EnergyWinds.CellBasisEast[i].w, 0.05f);
        const float lat = asin(sinLat);
        const float sgn = (lat >= 0.0f) ? 1.0f : -1.0f;
        const float qMocW = mocEffPW * 1.0e15f;
        const float dQdLat = 2.0f * qMocW * sgn * sin(4.0f * lat);
        const float denomBase = k_EwTwoPi * EwUniforms.RadiusM * EwUniforms.RadiusM;
        fO += -dQdLat / (denomBase * cosLat);
    }

    Ocean.HeatFluxWM2RW[i] = clamp(fO, -k_EwMaxHeatFluxWM2, k_EwMaxHeatFluxWM2);

    const float tHat = (wMS >= 0.0f) ? tD0 : tS0;
    const float qVert = k_EwRhoOcean * k_EwCpOcean * wMS * tHat;
    const float diagDamp = coeffSum * invArea + max(k_EwRhoOcean * k_EwCpOcean * wMS, 0.0f);
    const float deltaDeep = ((-(divQdSum * invArea) - qVert) * k_EwDeepRelaxSeconds)
        / (cDeep + diagDamp * k_EwDeepRelaxSeconds);
    Ocean.DeepTempNextOut[i] = clamp(tD0 + deltaDeep, tFreeze, max(tS0, tFreeze));
}

[shader("compute")]
[numthreads(256, 1, 1)]
void OceanMeanAndCopyDeepCS(uint3 gtid : SV_GroupThreadID)
{
    const uint n = EwUniforms.CellCount;
    float localSum = 0.0f;
    float localCnt = 0.0f;

    for (uint i = gtid.x; i < n; i += 256u)
    {
        if (EwIsConnectedOcean(EnergyWinds.CellMaskFlags[i]))
        {
            localSum += Ocean.HeatFluxWM2RW[i];
            localCnt += 1.0f;
        }
    }

    const float2 sumCnt = EwWorkgroupSumFloat2(float2(localSum, localCnt), gtid.x);

    if (gtid.x == 0u)
    {
        const float meanFo = (sumCnt.y > 0.0f) ? (sumCnt.x / sumCnt.y) : 0.0f;
        Ocean.StatsRW[1] = float4(meanFo, sumCnt.y, 0.0f, 0.0f);
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void OceanApplyMeanAndCopyDeepCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= EwUniforms.CellCount)
    {
        return;
    }

    if (EwIsConnectedOcean(EnergyWinds.CellMaskFlags[i]))
    {
        Ocean.HeatFluxWM2RW[i] = Ocean.HeatFluxWM2RW[i] - Ocean.StatsIn[1].x;
        Ocean.DeepTempCRW[i] = Ocean.DeepTempNextIn[i];
    }
    else
    {
        Ocean.HeatFluxWM2RW[i] = 0.0f;
        Ocean.DeepTempCRW[i] = EwUniforms.SeaIceFreezeC;
    }
}

// =============================================================================
// 3. EBM diffusivity, heat capacity, assembly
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
        const float tempK = clamp(Thermal.T0In[i] + k_EwKelvinOffset, 200.0f, 360.0f);
        const float dqDt = EwDqStarDT(tempK, EwUniforms.SurfacePressurePa, EwUniforms.WaterAirMolarRatio);
        const float moistFactor = (k_EwLv * EwUniforms.RelHumidity / EwUniforms.SpecificHeatCp) * dqDt;
        dVal *= (1.0f + max(0.0f, moistFactor));
    }

    Thermal.CellDOut[i] = clamp(dVal * EwUniforms.DiffusivityScale, 0.05f, EwUniforms.DiffusivityCap);

    const uint flags = EnergyWinds.CellMaskFlags[i];
    const float cLand = EwUniforms.LandHeatCapJPerM2K;
    const float cOcean = k_EwRhoWater * k_EwCpWater * EwUniforms.OceanMixedLayerM;
    const float cLake = k_EwRhoWater * k_EwCpWater * EwUniforms.ShallowLakeM;

    if (EwIsConnectedOcean(flags))
    {
        const float iceF = Thermal.SeaIceFracIn[i];
        Thermal.HeatCapOut[i] = (1.0f - iceF) * cOcean + iceF * (2.0f * cLand);
    }
    else
    {
        Thermal.HeatCapOut[i] = EwIsFloodedLake(flags) ? cLake : cLand;
    }

    const float t0 = Thermal.T0In[i];
    const float elevPosKm = max(EnergyWinds.CellBasisNorth[i].w, 0.0f);
    const float tSurfC = t0 - EwUniforms.LapseRateKPerKm * elevPosKm;
    const float zOverH = clamp((elevPosKm * 1000.0f) / max(EwUniforms.ScaleHeightM, 100.0f), 0.0f, 4.0f);
    const float2 olrBeff = RadEvalNetOlrAndBeff(tSurfC,
                                                Thermal.CloudFracMeanIn[i],
                                                EwUniforms.RadDryGammaLr,
                                                EwUniforms.RadLnTauCo2Base - 2.0f * zOverH,
                                                EwUniforms.RadLnTauH2oRh - zOverH,
                                                EwUniforms.RadInvCntDenom,
                                                EwUniforms.RadGreyFloorEpsSigma,
                                                EwUniforms.RadCloudLwMaxWM2,
                                                EwUniforms.RadExtraLwWM2);
    Thermal.OlrMeanRW[i] = olrBeff.x;
    Thermal.BeffOut[i] = olrBeff.y;
    Thermal.PrevT0Out[i] = t0;
}

// Preserves divergence-free ring-mean zonal wind (u_ring_mean, 0) and applies geostrophic projection only
// to the non-zonal pressure-gradient anomaly (matches ComputeHeatWind on CPU).
internal float2 EwHeatWind(uint i)
{
    const float2 wind = Winds.AnnualWindIn[i];
    const float4 ringStats = Winds.AnnualZonalWindIn[EnergyWinds.CellRingIdx[i]];
    const bool isOcean = EwIsConnectedOcean(EnergyWinds.CellMaskFlags[i]);
    const float invDragW = isOcean ? 1.0f : sqrt(k_EwDragCoeff / k_EwDragLand);
    const float2 anom = wind - ringStats.zw * invDragW;
    const float coriolis = 2.0f * EwUniforms.RotationRateRadS * EnergyWinds.CellDirSinLat[i].w;
    const float friction = isOcean ? EwUniforms.MgAlphaOcean : EwUniforms.MgAlphaLand;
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
    const float kI = Thermal.CellDIn[i] * radiusSq;
    out_nbr03 = EnergyWinds.LapNbr03[i];
    out_nbr47 = EnergyWinds.LapNbr47[i];
    const float4 g03 = EnergyWinds.LapGeom03[i];
    const float4 g47 = EnergyWinds.LapGeom47[i];
    out_diag = Thermal.BeffIn[i];

    [unroll]
    for (uint s = 0u; s < 4u; ++s)
    {
        const float kNb = Thermal.CellDIn[out_nbr03[s]] * radiusSq;
        const float kEdge = (kI + kNb > 0.0f) ? ((2.0f * kI * kNb) / (kI + kNb)) : 0.0f;
        const float w = kEdge * g03[s];
        out_off03[s] = -w;
        out_diag += w;
    }

    [unroll]
    for (uint s = 0u; s < 4u; ++s)
    {
        const float kNb = Thermal.CellDIn[out_nbr47[s]] * radiusSq;
        const float kEdge = (kI + kNb > 0.0f) ? ((2.0f * kI * kNb) / (kI + kNb)) : 0.0f;
        const float w = kEdge * g47[s];
        out_off47[s] = -w;
        out_diag += w;
    }

    const bool hasWinds = (EwUniforms.Flags & k_EwFlagHasWinds) != 0u;

    if (!hasWinds)
    {
        return;
    }

    const float atmCap = k_EwAlphaAdv * (EwUniforms.SurfacePressurePa / EwUniforms.GravityMS2) * EwUniforms.SpecificHeatCp;
    const float invArea = 1.0f / EwUniforms.CellAreaM2;
    const uint4 edgeNbr = EnergyWinds.EdgeNbr[i];
    const float4 edgeLen = EnergyWinds.EdgeLenM[i];
    const float2 heatWind = EwHeatWind(i);

    [unroll]
    for (uint e = 0u; e < 4u; ++e)
    {
        const uint nb = edgeNbr[e];
        const float3 unit = EwComputeEdgeOutwardUnit(i, nb);
        const float edgeScale = edgeLen[e] * invArea;
        const float2 wMid = 0.5f * (heatWind + EwHeatWind(nb));
        const float flux = atmCap * (wMid.x * unit.x + wMid.y * unit.y) * edgeScale;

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

    float4 hOff03;
    float4 hOff47;
    ReorderOffToHealpix(i, HealpixOrderFromCellCount(EwUniforms.CellCount), nbr03, nbr47, off03, off47, hOff03, hOff47);

    ScalarLevel.DiagOut[i] = diag;
    ScalarLevel.Off03Out[i] = hOff03;
    ScalarLevel.Off47Out[i] = hOff47;
    ScalarLevel.ActiveMaskOut[i] = 1u;
    const float t0 = Thermal.T0In[i];
    ScalarBicg.OuterBOut[i] = Thermal.F0In[i] + Ocean.HeatFluxWM2In[i] - Thermal.OlrMeanIn[i] + Thermal.BeffIn[i] * t0;
    ScalarBicg.OuterXRW[i] = float2(t0, 0.0f);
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

    const float2 v = ScalarBicg.OuterXIn[i];
    const float tNew = v.x + v.y;
    Thermal.T0Out[i] = tNew;

    const float elevPosKm = max(EnergyWinds.CellBasisNorth[i].w, 0.0f);
    const float tSurfC = tNew - EwUniforms.LapseRateKPerKm * elevPosKm;
    const float zOverH = clamp((elevPosKm * 1000.0f) / max(EwUniforms.ScaleHeightM, 100.0f), 0.0f, 4.0f);
    const float2 olrBeff = RadEvalNetOlrAndBeff(tSurfC,
                                                Thermal.CloudFracMeanIn[i],
                                                EwUniforms.RadDryGammaLr,
                                                EwUniforms.RadLnTauCo2Base - 2.0f * zOverH,
                                                EwUniforms.RadLnTauH2oRh - zOverH,
                                                EwUniforms.RadInvCntDenom,
                                                EwUniforms.RadGreyFloorEpsSigma,
                                                EwUniforms.RadCloudLwMaxWM2,
                                                EwUniforms.RadExtraLwWM2);
    Thermal.OlrMeanRW[i] = olrBeff.x;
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

    float4 hOff03;
    float4 hOff47;
    ReorderOffToHealpix(i, HealpixOrderFromCellCount(EwUniforms.CellCount), nbr03, nbr47, off03, off47, hOff03, hOff47);

    const float wC = EwUniforms.Harmonic * EwUniforms.OmegaOrbRadS * Thermal.HeatCapIn[i];
    BlockLevel.DiagOut[i] = float4(diag, -wC, wC, diag);
    BlockLevel.Off00_03Out[i] = hOff03;
    BlockLevel.Off00_47Out[i] = hOff47;

    const bool firstHarmonic = (EwUniforms.Harmonic < 1.5f);
    BlockBicg.OuterBOut[i] = firstHarmonic ? Thermal.F1In[i] : Thermal.F2In[i];
    const float2 warmT = firstHarmonic ? Thermal.T1In[i] : Thermal.T2In[i];
    BlockBicg.OuterXRW[i] = float4(warmT.x, 0.0f, warmT.y, 0.0f);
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

    const float4 v = BlockBicg.OuterXIn[i];
    Thermal.T1Out[i] = float2(v.x + v.y, v.z + v.w);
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

    const float4 v = BlockBicg.OuterXIn[i];
    Thermal.T2Out[i] = float2(v.x + v.y, v.z + v.w);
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
    const float t0 = Thermal.T0In[i];
    const float2 t1 = Thermal.T1In[i];
    const float2 t2 = Thermal.T2In[i];
    const float elevPos = max(EnergyWinds.CellBasisNorth[i].w, 0.0f);
    const float lapseDrop = EwUniforms.LapseRateKPerKm * elevPos;

    Thermal.TempMeanCOut[i] = t0 - lapseDrop;
    Thermal.TempAmpCOut[i] = 2.0f * sqrt(t1.x * t1.x + t1.y * t1.y);

    [unroll]
    for (uint m = 0u; m < k_EwMonths; ++m)
    {
        const float phase = (k_EwTwoPi * float(m)) / 12.0f;
        const float tSl = t0 + (t1.x * cos(phase) - t1.y * sin(phase))
            + (t2.x * cos(2.0f * phase) - t2.y * sin(2.0f * phase));
        const uint idx = m * n + i;
        Thermal.TempSlMonthlyOut[idx] = tSl;
        Thermal.MonthlyTempCOut[idx] = tSl - lapseDrop;
    }
}

internal static groupshared float s_EwMaxShared[256];

internal float EwWorkgroupMaxFloat(float value, uint gtid)
{
    s_EwMaxShared[gtid] = value;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint stride = 128u; stride > 0u; stride >>= 1u)
    {
        if (gtid < stride)
        {
            s_EwMaxShared[gtid] = max(s_EwMaxShared[gtid], s_EwMaxShared[gtid + stride]);
        }

        GroupMemoryBarrierWithGroupSync();
    }

    return s_EwMaxShared[0];
}

[shader("compute")]
[numthreads(256, 1, 1)]
void AlbedoUpdatePartialCS(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    const uint i = tid.x;
    float iceMonths = 0.0f;
    float deltaT0 = 0.0f;

    if (i < EwUniforms.CellCount)
    {
        const uint n = EwUniforms.CellCount;
        const bool isOcean = EwIsConnectedOcean(EnergyWinds.CellMaskFlags[i]);
        const bool lockedToStar = (EwUniforms.Flags & k_EwFlagTidalLock) != 0u;
        const float freezeC = isOcean ? EwUniforms.SeaIceFreezeC : k_EwLandFreezeC;
        const float relax = EwUniforms.AlbedoRelax;

        // 4-edge FV horizontal wind convergence (-div u_anom) in s^-1.
        // Subtract analytically divergence-free ring-mean zonal wind to eliminate polar-cap seam error.
        const float2 w0Raw = Winds.AnnualWindIn[i];
        const float2 w0 = float2(w0Raw.x - Winds.AnnualZonalWindIn[EnergyWinds.CellRingIdx[i]].x, w0Raw.y);
        const float3 w3_0 = w0.x * EnergyWinds.CellBasisEast[i].xyz + w0.y * EnergyWinds.CellBasisNorth[i].xyz;
        const uint4 nbrs = EnergyWinds.EdgeNbr[i];
        const float4 lens = EnergyWinds.EdgeLenM[i];
        const float4 nx4 = EnergyWinds.EdgeNormX[i];
        const float4 ny4 = EnergyWinds.EdgeNormY[i];
        const float4 nz4 = EnergyWinds.EdgeNormZ[i];
        float divSum = 0.0f;

        [unroll]
        for (uint e = 0u; e < 4u; ++e)
        {
            const uint nb = nbrs[e];
            const float2 w1Raw = Winds.AnnualWindIn[nb];
            const float2 w1 = float2(w1Raw.x - Winds.AnnualZonalWindIn[EnergyWinds.CellRingIdx[nb]].x, w1Raw.y);
            const float3 w3_1 = w1.x * EnergyWinds.CellBasisEast[nb].xyz + w1.y * EnergyWinds.CellBasisNorth[nb].xyz;
            const float3 edgeNorm = float3(nx4[e], ny4[e], nz4[e]);
            divSum += dot(0.5f * (w3_0 + w3_1), edgeNorm) * lens[e];
        }

        const float windConv = -(divSum * EwUniforms.RadInvAreaM2);
        const float convNorm = clamp(windConv * 1.5e5f, -1.0f, 1.0f);
        const float oceanBias = isOcean ? 0.10f : 0.0f;

        float muPow = 0.0f;
        float tidalOceanAlb = EwUniforms.ClearSkyOceanAlbedo;

        if (lockedToStar)
        {
            const float mu = clamp(Thermal.TidalQ[i] * EwUniforms.RadInvMaxTidalQ, 0.0f, 1.0f);
            muPow = (mu > 1.0e-6f) ? pow(mu, 0.65f) : 0.0f;
            tidalOceanAlb = RadEvalZenithOceanAlbedo(EwUniforms.ClearSkyOceanAlbedo, mu);
        }

        const float sinLat = EnergyWinds.CellDirSinLat[i].w;
        const float cosLat = EnergyWinds.CellBasisEast[i].w;
        const float sinObliq = sin(EwUniforms.ObliquityDeg * k_EwDegToRad);
        const float lockedSubCoeff = 0.12f + 0.72f * EwUniforms.RadSlowDeck;
        const float lockedCldAlb = k_RadCloudAlbedoLockedFast
            + k_RadCloudAlbedoLockedSlowDelta * EwUniforms.RadSlowDeck;
        float cloudSum = 0.0f;

        const float2 surfProps = EnergyWinds.SurfaceProps[i];
        const float cellLandAlb = clamp(surfProps.x, 0.05f, 0.85f);
        const float cellCanopyMask = clamp(surfProps.y, 0.0f, 1.0f);

        [unroll]
        for (uint m = 0u; m < k_EwMonths; ++m)
        {
            const uint idx = m * n + i;
            const float tC = Thermal.MonthlyTempCIn[idx];
            const bool frozen = tC < freezeC;

            float oceanAlbM = tidalOceanAlb;

            if (!lockedToStar)
            {
                const float lambdaS = (k_EwTwoPi * float(m) / 12.0f) - k_EwHalfPi;
                const float sinDecl = sinObliq * sin(lambdaS);
                const float cosDecl = sqrt(max(1.0f - sinDecl * sinDecl, 0.0f));
                const float muDay = RadDaytimeMeanCosZenith(sinLat, cosLat, sinDecl, cosDecl);
                oceanAlbM = RadEvalZenithOceanAlbedo(EwUniforms.ClearSkyOceanAlbedo, muDay);
            }

            const float clearAlb = RadEvalClearSkySurfaceAlbedo(isOcean,
                                                                tC,
                                                                freezeC,
                                                                oceanAlbM,
                                                                cellLandAlb,
                                                                cellCanopyMask,
                                                                EwUniforms.ClearSkyBlueIceAlbedo,
                                                                EwUniforms.ClearSkySnowAlbedo);

            const float tK = tC + k_EwKelvinOffset;
            const float warmth = RadSmoothStep(245.0f, 295.0f, tK) * EwUniforms.RelHumidity;
            float cloudFrac;
            float cloudAlb;

            if (lockedToStar)
            {
                const float bgCloud = 0.12f + 0.18f * warmth;
                const float subCloud = lockedSubCoeff * muPow * warmth;
                cloudFrac = clamp(bgCloud + subCloud, 0.05f, 0.92f);
                cloudAlb = lockedCldAlb;
            }
            else
            {
                cloudFrac = clamp(0.32f + 0.24f * warmth + 0.16f * convNorm + oceanBias, 0.10f, 0.88f);
                cloudAlb = k_RadCloudAlbedoRotating;
            }

            if (isOcean && !frozen)
            {
                cloudAlb = clamp(cloudAlb + EwUniforms.RadMarineSulfateDelta, 0.05f, 0.92f);
            }

            const float toaRaw = clearAlb + cloudFrac * (cloudAlb - clearAlb);
            const float target = clamp(1.0f - (1.0f - toaRaw) * EwUniforms.RadAerosolSwTrans, 0.05f, 0.95f);
            const float cur = Thermal.AlbedoMonthlyRW[idx];
            Thermal.AlbedoMonthlyRW[idx] = cur + relax * (target - cur);
            const float iceConc = 1.0f - RadSmoothStep(freezeC - 0.25f, freezeC + 0.25f, tC);
            Thermal.MonthlySeaIceOut[idx] = isOcean ? iceConc : 0.0f;
            iceMonths += iceConc;
            cloudSum += cloudFrac;
        }

        Thermal.SeaIceFracOut[i] = isOcean ? (iceMonths / 12.0f) : 0.0f;
        Thermal.CloudFracMeanRW[i] = cloudSum / 12.0f;
        deltaT0 = abs(Thermal.T0In[i] - Thermal.PrevT0In[i]);
    }

    const float totalIce = SolverWorkgroupSumFloat(iceMonths, gtid.x);
    GroupMemoryBarrierWithGroupSync();
    const float maxDt = EwWorkgroupMaxFloat(deltaT0, gtid.x);

    if (gtid.x == 0u)
    {
        EnergyWinds.PartialF4Out[gid.x] = float4(totalIce, maxDt, 0.0f, 0.0f);
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void AlbedoUpdateFinishCS(uint3 gtid : SV_GroupThreadID)
{
    float acc = 0.0f;
    float maxDt = 0.0f;

    for (uint idx = gtid.x; idx < EwUniforms.PartialCount; idx += 256u)
    {
        const float4 p = EnergyWinds.PartialF4In[idx];
        acc += p.x;
        maxDt = max(maxDt, p.y);
    }

    const float total = SolverWorkgroupSumFloat(acc, gtid.x);
    GroupMemoryBarrierWithGroupSync();
    const float globalMaxDt = EwWorkgroupMaxFloat(maxDt, gtid.x);

    if (gtid.x == 0u)
    {
        const float denom = max(12.0f * float(EwUniforms.CellCount), 1.0f);
        Winds.ScalarsRW[0].z = total / denom;
        Winds.ScalarsRW[0].w = globalMaxDt;
    }
}
