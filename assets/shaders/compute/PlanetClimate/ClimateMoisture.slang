implementing ClimateSphere;
import LodestoneAttributes;

// GPU LFPM moisture transport assembly, storm-track baroclinic index, and post-processing.
// __include'd by ClimateSphere.slang. Zero shaderFloat64, WebGPU-safe Slang.

// Exact std140 layout: all float4-aligned fields before uint/float scalars.
struct LfpmUniforms
{
    // (CondensationLengthM, FalloutLengthM, Beta0, InvArea)
    float4 LengthParams;
    // (EvapPrefactor, DiffVapour, DiffCloud, StormTrackScale)
    float4 PhysicsParams;
    // (SurfacePressurePa, RelHumidity, LandRecyclingMax, RecycleScaleHeightKm)
    float4 SurfaceParams;
    // (RotationRateRadS, RadiusM, ObliquityRad, TwoOmegaInvF0)
    float4 PlanetParams;
    // (YearSeconds, LapseRateKPerKm, EadyThermalWindCoeff, WaterAirMolarRatio)
    float4 DerivedParams;
    // (InvRhoWaterLv, SeaIceFreezeC, InvCellCount, AtmSwAbsFrac)
    float4 EnergyParams;
    // (TropopauseTempK, InvJrTempRefSpan, JrCoolingCoeff, InvMonthCount)
    float4 JrParams;

    uint CellCount;
    uint MonthIndex;
    uint PartialCount;
    uint Flags; // bit 0: TidalLock
};

internal static const uint k_LfpmFlagTidalLock = 1u;
internal static const uint k_LfpmFlagBroadcastAnnual = 2u;
internal static const uint k_LfpmMonthCount = 12u;
internal static const uint k_LfpmReduceThreads = 256u;

internal static const float k_LfpmPi = 3.14159265358979323846f;
internal static const float k_LfpmMinWindReactionMS = 1.0f;
internal static const float k_LfpmMinWindEvapMS = 2.0f;
internal static const float k_LfpmMinEvapScaleDenom = 1e-18f;
internal static const float k_LfpmFreezeWarmC = 2.0f;
internal static const float k_LfpmFreezeColdC = -5.0f;
internal static const float k_LfpmFreezeMinScale = 0.1f;
internal static const float k_LfpmMinPetMYr = 0.05f;
internal static const float k_LfpmMinPrecipDenomMYr = 1e-6f;
internal static const float k_LfpmEadyRefGrowthRateS = 0.7e-5f;
internal static const float k_LfpmBaroDiffVapourM2S = 3.2e6f;
internal static const float k_LfpmBaroWindSpeedMS = 6.0f;
internal static const float k_LfpmBaroFrontCondCoeff = 2.0f;
internal static const float k_LfpmOroCondCoeff = 2.5f;
internal static const float k_LfpmRefOroVerticalMS = 0.04f;
internal static const float k_LfpmArrheniusRefK = 288.0f;
internal static const float k_LfpmArrheniusSlopeK = 5419.0f;
internal static const float k_LfpmBetaMin = 0.5f;
internal static const float k_LfpmBetaMax = 80.0f;
internal static const float k_LfpmKelvinOffset = 273.15f;

// Uniform buffer (never named Params).
ConstantBuffer<LfpmUniforms> LfpmParams;

// Read-only static mesh geometry packed for moisture assembly.
// (DirX, DirY, DirZ, SinLat)
StructuredBuffer<float4> LfpmDirSinLatIn;
// (EastX, EastY, EastZ, ElevKm)
StructuredBuffer<float4> LfpmEastElevIn;
// (NorthX, NorthY, NorthZ, Flags: bit 0 = ConnectedOcean, bit 1 = FloodedLake)
StructuredBuffer<float4> LfpmNorthMaskIn;
// 4 cardinal edge neighbors, lengths (m), and center distances (m).
StructuredBuffer<uint4> LfpmEdgeNbrIn;
StructuredBuffer<float4> LfpmEdgeLenMIn;
StructuredBuffer<float4> LfpmEdgeDistMIn;
// Exact cotangent Laplace-Beltrami stencil weights (8 neighbors).
StructuredBuffer<uint4> LfpmLapNbr03In;
StructuredBuffer<uint4> LfpmLapNbr47In;
StructuredBuffer<float4> LfpmLapGeom03In;
StructuredBuffer<float4> LfpmLapGeom47In;

// Shared Thermal/Winds -> Moisture monthly buffers (month-major m * N + i).
// MonthlyTempCIn is declared in ClimateOceanEbm.
StructuredBuffer<float> MonthlyWindEastIn;
StructuredBuffer<float> MonthlyWindNorthIn;

// Precomputed storm geometry: (RotFactor, ElevGradMag).
[ls_resource_tags("SameAs:LfpmStormGeom")]
StructuredBuffer<float2> LfpmStormGeomIn;
[ls_resource_tags("Access:WriteOnly SameAs:LfpmStormGeom")]
RWStructuredBuffer<float2> LfpmStormGeomOut;

// Monthly baroclinic state: (StormBaro, DiffV, TSeaLevel, Pad).
[ls_resource_tags("SameAs:LfpmBaroState")]
StructuredBuffer<float4> LfpmBaroStateIn;
[ls_resource_tags("Access:WriteOnly SameAs:LfpmBaroState")]
RWStructuredBuffer<float4> LfpmBaroStateOut;

// Per-cell monthly assembly state saved for PrecipPost: (kF, eps, uMag, evap).
[ls_resource_tags("SameAs:LfpmCellState")]
StructuredBuffer<float4> LfpmCellStateIn;
[ls_resource_tags("Access:WriteOnly SameAs:LfpmCellState")]
RWStructuredBuffer<float4> LfpmCellStateOut;

// Monthly outputs (month-major m * N + i).
[ls_resource_tags("SameAs:MonthlyPrecipMS")]
StructuredBuffer<float> MonthlyPrecipMSIn;
[ls_resource_tags("Access:WriteOnly SameAs:MonthlyPrecipMS")]
RWStructuredBuffer<float> MonthlyPrecipMSOut;
[ls_resource_tags("Access:WriteOnly SameAs:MonthlyPrecipMYr")]
RWStructuredBuffer<float> MonthlyPrecipMYrOut;
[ls_resource_tags("SameAs:MonthlyEvapMS")]
StructuredBuffer<float> MonthlyEvapMSIn;
[ls_resource_tags("Access:WriteOnly SameAs:MonthlyEvapMS")]
RWStructuredBuffer<float> MonthlyEvapMSOut;
[ls_resource_tags("Access:WriteOnly SameAs:MonthlyVapourFlux")]
RWStructuredBuffer<float> MonthlyVapourFluxOut;
[ls_resource_tags("Access:WriteOnly SameAs:MonthlyCloudFlux")]
RWStructuredBuffer<float> MonthlyCloudFluxOut;

// Annual derived outputs (N floats each).
[ls_resource_tags("Access:WriteOnly SameAs:PrecipAnnualMYr")]
RWStructuredBuffer<float> PrecipAnnualMYrOut;
[ls_resource_tags("Access:WriteOnly SameAs:EvapAnnualMYr")]
RWStructuredBuffer<float> EvapAnnualMYrOut;
[ls_resource_tags("Access:WriteOnly SameAs:PetAnnualMYr")]
RWStructuredBuffer<float> PetAnnualMYrOut;
[ls_resource_tags("Access:WriteOnly SameAs:FloodRainShare")]
RWStructuredBuffer<float> FloodRainShareOut;
[ls_resource_tags("Access:WriteOnly SameAs:SeasonalityIndex")]
RWStructuredBuffer<float> SeasonalityIndexOut;
[ls_resource_tags("Access:WriteOnly SameAs:AridityIndex")]
RWStructuredBuffer<float> AridityIndexOut;

// Water-balance partials per month: (evapSum, netPrecipSum) per workgroup.
[ls_resource_tags("SameAs:LfpmWbPartial")]
StructuredBuffer<float2> LfpmWbPartialIn;
[ls_resource_tags("Access:WriteOnly SameAs:LfpmWbPartial")]
RWStructuredBuffer<float2> LfpmWbPartialOut;

// Annual global summary partials: two float4 per workgroup.
// slot 0: (sumPrecipAll, sumPrecipLand, sumWetShareLand, landCount)
// slot 1: (sumEvapOcean, oceanCount, 0, 0)
[ls_resource_tags("SameAs:LfpmAnnualPartial")]
StructuredBuffer<float4> LfpmAnnualPartialIn;
[ls_resource_tags("Access:WriteOnly SameAs:LfpmAnnualPartial")]
RWStructuredBuffer<float4> LfpmAnnualPartialOut;

// Final 16-float global stats buffer.
// [0]=P_mean, [1]=P_land, [2]=E_ocean, [3]=wet_share_land, [4]=evap_sum_total, [5]=net_precip_sum_total
[ls_resource_tags("Access:WriteOnly SameAs:LfpmGlobalStats")]
RWStructuredBuffer<float> LfpmGlobalStatsOut;

// Monthly mean ring insolation (ringCount * 12 floats) uploaded once per planet.
StructuredBuffer<float> LfpmRingQMonthlyIn;

// Per-workgroup energy budget partials: (evap0Sum, capSum, budgetRawSum, 0).
[ls_resource_tags("SameAs:LfpmBudgetPartial")]
StructuredBuffer<float4> LfpmBudgetPartialIn;
[ls_resource_tags("Access:WriteOnly SameAs:LfpmBudgetPartial")]
RWStructuredBuffer<float4> LfpmBudgetPartialOut;

// Reduced monthly energy budget scalars: [0]=evapScale, [1]=P_budget_m (m/s), [2]=P_cap_m (m/s), [3]=rawEvapMean.
[ls_resource_tags("SameAs:LfpmBudgetScalar")]
StructuredBuffer<float> LfpmBudgetScalarIn;
[ls_resource_tags("Access:WriteOnly SameAs:LfpmBudgetScalar")]
RWStructuredBuffer<float> LfpmBudgetScalarOut;

internal float LfpmSatVaporPressurePa(float temp_c)
{
    return 611.2f * exp((17.67f * temp_c) / (temp_c + 243.5f));
}

internal float LfpmSatSpecificHumidity(float temp_c, float pressure_pa, float molar_ratio)
{
    const float tClamped = clamp(temp_c, -80.0f, 60.0f);
    return molar_ratio * LfpmSatVaporPressurePa(tClamped) / max(pressure_pa, 100.0f);
}

internal float LfpmComputeBeta(float t_surf_c, float beta0)
{
    const float tK = t_surf_c + k_LfpmKelvinOffset;
    const float exponent = k_LfpmArrheniusSlopeK * (tK - k_LfpmArrheniusRefK)
        / (k_LfpmArrheniusRefK * k_LfpmArrheniusRefK);
    return clamp(beta0 * exp(exponent), k_LfpmBetaMin, k_LfpmBetaMax);
}

internal float LfpmComputeLandRecycling(float elev_km,
                                        float t_surf_c,
                                        float eps_max,
                                        float scale_height_km)
{
    const float tSpan = k_LfpmFreezeWarmC - k_LfpmFreezeColdC;
    const float tNorm = clamp((t_surf_c - k_LfpmFreezeColdC) / tSpan, 0.0f, 1.0f);
    const float smooth = tNorm * tNorm * (3.0f - 2.0f * tNorm);
    const float freezeScale = k_LfpmFreezeMinScale + (1.0f - k_LfpmFreezeMinScale) * smooth;
    const float elevPosKm = max(0.0f, elev_km);
    const float safeScaleKm = max(scale_height_km, 0.1f);
    return clamp(eps_max * exp(-elevPosKm / safeScaleKm) * freezeScale, 0.0f, 0.95f);
}

internal float LfpmComputeDaylightFactor(float sin_lat, float obliq_rad, uint month_index)
{
    const float lambdaS = (2.0f * k_LfpmPi * float(month_index) / 12.0f) - (0.5f * k_LfpmPi);
    const float sinDecl = sin(obliq_rad) * sin(lambdaS);
    const float decl = asin(clamp(sinDecl, -1.0f, 1.0f));
    const float cosLat = sqrt(max(1.0f - sin_lat * sin_lat, 1e-8f));
    const float cosH0 = clamp(-(sin_lat / cosLat) * tan(decl), -1.0f, 1.0f);
    return acos(cosH0) / (0.5f * k_LfpmPi);
}

internal float3 LfpmTangentToCart(float east, float north, float3 east_axis, float3 north_axis)
{
    return east * east_axis + north * north_axis;
}

internal uint GetLfpmMaskBits(float encoded)
{
    return uint(encoded + 0.5f);
}

internal float LfpmSampleTempC(uint cell, uint base, uint cell_count, bool broadcast_annual)
{
    if (!broadcast_annual)
    {
        return MonthlyTempCIn[base + cell];
    }

    float sum = 0.0f;

    [unroll]
    for (uint m = 0u; m < k_LfpmMonthCount; ++m)
    {
        sum += MonthlyTempCIn[m * cell_count + cell];
    }

    return sum * LfpmParams.JrParams.w;
}

internal float2 LfpmSampleWind(uint cell, uint base, uint cell_count, bool broadcast_annual)
{
    if (!broadcast_annual)
    {
        return float2(MonthlyWindEastIn[base + cell], MonthlyWindNorthIn[base + cell]);
    }

    float2 sum = float2(0.0f, 0.0f);

    [unroll]
    for (uint m = 0u; m < k_LfpmMonthCount; ++m)
    {
        const uint idx = m * cell_count + cell;
        sum += float2(MonthlyWindEastIn[idx], MonthlyWindNorthIn[idx]);
    }

    return sum * LfpmParams.JrParams.w;
}

internal float LfpmSampleAlbedo(uint cell, uint base, uint cell_count, bool broadcast_annual)
{
    if (!broadcast_annual)
    {
        return clamp(EwAlbedoMonthlyIn[base + cell], 0.0f, 1.0f);
    }

    float sum = 0.0f;

    [unroll]
    for (uint m = 0u; m < k_LfpmMonthCount; ++m)
    {
        sum += EwAlbedoMonthlyIn[m * cell_count + cell];
    }

    return clamp(sum * LfpmParams.JrParams.w, 0.0f, 1.0f);
}

internal float LfpmSampleRingQ(uint ring_idx, uint month_idx, bool broadcast_annual)
{
    const uint rowBase = ring_idx * k_LfpmMonthCount;

    if (!broadcast_annual)
    {
        return LfpmRingQMonthlyIn[rowBase + month_idx];
    }

    float sum = 0.0f;

    [unroll]
    for (uint m = 0u; m < k_LfpmMonthCount; ++m)
    {
        sum += LfpmRingQMonthlyIn[rowBase + m];
    }

    return sum * LfpmParams.JrParams.w;
}

internal float LfpmComputeRawEvap(bool is_water,
                                  float t_surf_c,
                                  float u_mag,
                                  float u_storm,
                                  float sea_ice_freeze_c,
                                  float pressure_pa,
                                  float rel_humidity,
                                  float evap_prefactor,
                                  float molar_ratio)
{
    if (!is_water || t_surf_c < sea_ice_freeze_c)
    {
        return 0.0f;
    }

    const float qSat = LfpmSatSpecificHumidity(t_surf_c, pressure_pa, molar_ratio);
    const float uEvap = max(sqrt(fma(u_mag, u_mag, 0.25f * u_storm * u_storm)), k_LfpmMinWindEvapMS);
    return evap_prefactor * uEvap * max(0.0f, (1.0f - rel_humidity) * qSat);
}

groupshared float4 s_BudgetSums[k_LfpmReduceThreads];

[shader("compute")]
[numthreads(256, 1, 1)]
void LfpmEnergyBudgetPartialCS(uint3 tid : SV_DispatchThreadID,
                               uint3 gid : SV_GroupID,
                               uint gtid : SV_GroupIndex)
{
    const uint i = tid.x;
    const uint n = LfpmParams.CellCount;
    float4 local = float4(0.0f);

    if (i < n)
    {
        const uint m = LfpmParams.MonthIndex;
        const uint base = m * n;
        const float evapPrefactor = LfpmParams.PhysicsParams.x;
        const float stormTrackScale = LfpmParams.PhysicsParams.w;
        const float pressurePa = LfpmParams.SurfaceParams.x;
        const float relHumidity = LfpmParams.SurfaceParams.y;
        const float molarRatio = LfpmParams.DerivedParams.w;
        const float invRhoWaterLv = LfpmParams.EnergyParams.x;
        const float seaIceFreezeC = LfpmParams.EnergyParams.y;
        const float atmSwAbsFrac = LfpmParams.EnergyParams.w;
        const float tropopauseK = LfpmParams.JrParams.x;
        const float invJrSpanK = LfpmParams.JrParams.y;
        const float jrCoeff = LfpmParams.JrParams.z;
        const bool tidalLock = (LfpmParams.Flags & k_LfpmFlagTidalLock) != 0u;
        const bool broadcastAnnual = (LfpmParams.Flags & k_LfpmFlagBroadcastAnnual) != 0u;
        const bool stormActive = stormTrackScale > 0.0f;

        const uint maskBits = GetLfpmMaskBits(LfpmNorthMaskIn[i].w);
        const bool isWater = (maskBits & 3u) != 0u;
        const float tSurfC = LfpmSampleTempC(i, base, n, broadcastAnnual);
        const float tK = clamp(tSurfC + k_LfpmKelvinOffset, 100.0f, 450.0f);
        const float2 wind = LfpmSampleWind(i, base, n, broadcastAnnual);
        const float uMag = sqrt(fma(wind.x, wind.x, wind.y * wind.y));
        const float sBaro = LfpmBaroStateIn[i].x;
        const float uStorm = stormActive ? (stormTrackScale * k_LfpmBaroWindSpeedMS * sBaro) : 0.0f;

        const float rawEvap = LfpmComputeRawEvap(isWater,
                                                 tSurfC,
                                                 uMag,
                                                 uStorm,
                                                 seaIceFreezeC,
                                                 pressurePa,
                                                 relHumidity,
                                                 evapPrefactor,
                                                 molarRatio);

        float qMonthly = 0.0f;

        if (tidalLock)
        {
            qMonthly = EwTidalQIn[i];
        }
        else
        {
            const uint ringIdx = EwCellRingIdxIn[i];
            qMonthly = LfpmSampleRingQ(ringIdx, m, broadcastAnnual);
        }

        const float albedo = LfpmSampleAlbedo(i, base, n, broadcastAnnual);
        const float netSw = max(0.0f, qMonthly * (1.0f - albedo));
        const float sfcAbsSw = (1.0f - atmSwAbsFrac) * netSw;
        const float capMS = sfcAbsSw * invRhoWaterLv;

        const float olrWM2 = max(0.0f, EwOlrMeanIn[i]);
        const float depthK = max(tK - tropopauseK, 0.0f);
        const float normDepth = depthK * invJrSpanK;
        const float jrFactor = normDepth * normDepth * normDepth;
        const float budgetRawMS = (jrCoeff * olrWM2 * jrFactor) * invRhoWaterLv;

        local = float4(rawEvap, capMS, budgetRawMS, 0.0f);
    }

    const uint laneCount = WaveGetLaneCount();
    const uint waveIdx = gtid / laneCount;
    const uint waveCount = (k_LfpmReduceThreads + laneCount - 1u) / laneCount;
    const float4 waveSum = WaveActiveSum(local);

    if (WaveIsFirstLane())
    {
        s_BudgetSums[waveIdx] = waveSum;
    }

    GroupMemoryBarrierWithGroupSync();

    if (gtid < laneCount)
    {
        const float4 partialVal = (gtid < waveCount) ? s_BudgetSums[gtid] : float4(0.0f);
        const float4 total = WaveActiveSum(partialVal);

        if (gtid == 0u)
        {
            LfpmBudgetPartialOut[gid.x] = total;
        }
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void LfpmEnergyBudgetReduceCS(uint3 tid : SV_DispatchThreadID, uint gtid : SV_GroupIndex)
{
    const uint partialCount = LfpmParams.PartialCount;
    float4 acc = float4(0.0f);

    for (uint p = gtid; p < partialCount; p += k_LfpmReduceThreads)
    {
        acc += LfpmBudgetPartialIn[p];
    }

    const uint laneCount = WaveGetLaneCount();
    const uint waveIdx = gtid / laneCount;
    const uint waveCount = (k_LfpmReduceThreads + laneCount - 1u) / laneCount;
    const float4 waveSum = WaveActiveSum(acc);

    if (WaveIsFirstLane())
    {
        s_BudgetSums[waveIdx] = waveSum;
    }

    GroupMemoryBarrierWithGroupSync();

    if (gtid < laneCount)
    {
        const float4 partialVal = (gtid < waveCount) ? s_BudgetSums[gtid] : float4(0.0f);
        const float4 total = WaveActiveSum(partialVal);

        if (gtid == 0u)
        {
            const float invN = LfpmParams.EnergyParams.z;
            const float rawEvapMean = total.x * invN;
            const float capMeanMS = total.y * invN;
            const float budgetRawMeanMS = total.z * invN;
            const float budgetMS = clamp(budgetRawMeanMS, 0.0f, capMeanMS);
            const float evapScale = (rawEvapMean > k_LfpmMinEvapScaleDenom && budgetMS > 0.0f)
                ? (budgetMS / rawEvapMean)
                : 0.0f;

            LfpmBudgetScalarOut[0] = evapScale;
            LfpmBudgetScalarOut[1] = budgetMS;
            LfpmBudgetScalarOut[2] = capMeanMS;
            LfpmBudgetScalarOut[3] = rawEvapMean;
        }
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void LfpmStormGeomCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= LfpmParams.CellCount)
    {
        return;
    }

    const float stormTrackScale = LfpmParams.PhysicsParams.w;

    if (stormTrackScale <= 0.0f)
    {
        LfpmStormGeomOut[i] = float2(0.0f, 0.0f);
        return;
    }

    const float sinLat = LfpmDirSinLatIn[i].w;
    const float fRatio = abs(sinLat) * LfpmParams.PlanetParams.w;
    const float fSq = fRatio * fRatio;
    const float rotFactor = fSq / (1.0f + fSq);

    const float zSelfM = max(0.0f, LfpmEastElevIn[i].w) * 1000.0f;
    const uint4 edgeNbr = LfpmEdgeNbrIn[i];
    const float4 edgeDist = max(LfpmEdgeDistMIn[i], float4(1.0f));
    float gradSqSum = 0.0f;

    [unroll]
    for (uint e = 0u; e < 4u; ++e)
    {
        const uint nb = edgeNbr[e];
        const float zNbM = max(0.0f, LfpmEastElevIn[nb].w) * 1000.0f;
        const float slope = (zNbM - zSelfM) / edgeDist[e];
        gradSqSum = fma(slope, slope, gradSqSum);
    }

    LfpmStormGeomOut[i] = float2(rotFactor, sqrt(0.5f * gradSqSum));
}

[shader("compute")]
[numthreads(256, 1, 1)]
void LfpmBaroclinicIndexCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= LfpmParams.CellCount)
    {
        return;
    }

    const float baseDiff = LfpmParams.PhysicsParams.y;
    const float stormTrackScale = LfpmParams.PhysicsParams.w;
    const float lapseRate = LfpmParams.DerivedParams.y;
    const float eadyThermalWindCoeff = LfpmParams.DerivedParams.z;
    const uint n = LfpmParams.CellCount;
    const uint base = LfpmParams.MonthIndex * n;
    const bool broadcastAnnual = (LfpmParams.Flags & k_LfpmFlagBroadcastAnnual) != 0u;
    const float tSelf = LfpmSampleTempC(i, base, n, broadcastAnnual);
    const float elevPosKm = max(0.0f, LfpmEastElevIn[i].w);
    const float tSlSelf = fma(elevPosKm, lapseRate, tSelf);

    if (stormTrackScale <= 0.0f)
    {
        LfpmBaroStateOut[i] = float4(0.0f, baseDiff, tSlSelf, 0.0f);
        return;
    }

    const uint4 edgeNbr = LfpmEdgeNbrIn[i];
    const float4 edgeDist = max(LfpmEdgeDistMIn[i], float4(1.0f));
    float gradSqSum = 0.0f;

    [unroll]
    for (uint e = 0u; e < 4u; ++e)
    {
        const uint nb = edgeNbr[e];
        const float tNb = LfpmSampleTempC(nb, base, n, broadcastAnnual);
        const float elevNbPosKm = max(0.0f, LfpmEastElevIn[nb].w);
        const float tSlNb = fma(elevNbPosKm, lapseRate, tNb);
        const float dtDr = (tSlNb - tSlSelf) / edgeDist[e];
        gradSqSum = fma(dtDr, dtDr, gradSqSum);
    }

    const float gradTMag = sqrt(0.5f * gradSqSum);
    const float rotFactor = LfpmStormGeomIn[i].x;
    const float eadyScale = eadyThermalWindCoeff / k_LfpmEadyRefGrowthRateS;
    const float sRaw = rotFactor * eadyScale * gradTMag;
    const float sBaro = sRaw / fma(sRaw, 0.25f, 1.0f);
    const float diffV = fma(stormTrackScale * k_LfpmBaroDiffVapourM2S, sBaro, baseDiff);

    LfpmBaroStateOut[i] = float4(sBaro, diffV, tSlSelf, 0.0f);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void LfpmAssembleCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;
    const uint n = LfpmParams.CellCount;

    if (i >= n)
    {
        return;
    }

    const uint base = LfpmParams.MonthIndex * n;
    const float lC = LfpmParams.LengthParams.x;
    const float lF = LfpmParams.LengthParams.y;
    const float beta0 = LfpmParams.LengthParams.z;
    const float invArea = LfpmParams.LengthParams.w;
    const float evapPrefactor = LfpmParams.PhysicsParams.x;
    const float baseDiff = LfpmParams.PhysicsParams.y;
    const float stormTrackScale = LfpmParams.PhysicsParams.w;
    const float pressurePa = LfpmParams.SurfaceParams.x;
    const float relHumidity = LfpmParams.SurfaceParams.y;
    const float epsMax = LfpmParams.SurfaceParams.z;
    const float recycleScaleKm = LfpmParams.SurfaceParams.w;
    const bool stormActive = stormTrackScale > 0.0f;
    const bool broadcastAnnual = (LfpmParams.Flags & k_LfpmFlagBroadcastAnnual) != 0u;

    const float4 dirSin = LfpmDirSinLatIn[i];
    const float4 eastElev = LfpmEastElevIn[i];
    const float4 northMask = LfpmNorthMaskIn[i];
    const float elevKm = eastElev.w;
    const float elevPosM = max(0.0f, elevKm) * 1000.0f;
    const uint maskBits = GetLfpmMaskBits(northMask.w);
    const bool isWater = (maskBits & 3u) != 0u;

    const float tSurfC = LfpmSampleTempC(i, base, n, broadcastAnnual);
    const float2 windI = LfpmSampleWind(i, base, n, broadcastAnnual);
    const float uMag = sqrt(fma(windI.x, windI.x, windI.y * windI.y));
    const float3 velI = LfpmTangentToCart(windI.x, windI.y, eastElev.xyz, northMask.xyz);

    const float2 stormGeom = LfpmStormGeomIn[i];
    const float4 baroState = LfpmBaroStateIn[i];
    const float sBaro = baroState.x;
    const float diffSelfV = baroState.y;

    const float uStorm = stormActive ? (stormTrackScale * k_LfpmBaroWindSpeedMS * sBaro) : 0.0f;
    const float uEff = max(sqrt(fma(uMag, uMag, uStorm * uStorm)), k_LfpmMinWindReactionMS);
    const float kCBase = uEff / lC;
    const float kF = uEff / lF;
    const float beta = LfpmComputeBeta(tSurfC, beta0);
    const float eps = isWater ? 0.0f : LfpmComputeLandRecycling(elevKm, tSurfC, epsMax, recycleScaleKm);

    const uint4 nbr03 = LfpmLapNbr03In[i];
    const uint4 nbr47 = LfpmLapNbr47In[i];
    const float4 lap03 = LfpmLapGeom03In[i];
    const float4 lap47 = LfpmLapGeom47In[i];

    float4 off00_03 = float4(0.0f);
    float4 off00_47 = float4(0.0f);
    float4 off11_03 = float4(0.0f);
    float4 off11_47 = float4(0.0f);
    float diffDiagV = 0.0f;
    float diffDiagC = 0.0f;

    [unroll]
    for (uint s = 0u; s < 4u; ++s)
    {
        float edgeDiffV = baseDiff;

        if (stormActive)
        {
            const float diffNb = LfpmBaroStateIn[nbr03[s]].y;
            const float diffSum = diffSelfV + diffNb;
            edgeDiffV = (diffSum > 0.0f) ? ((2.0f * diffSelfV * diffNb) / diffSum) : 0.0f;
        }

        const float wV = edgeDiffV * lap03[s];
        const float wC = 0.25f * wV;
        off00_03[s] = -wV;
        off11_03[s] = -wC;
        diffDiagV += wV;
        diffDiagC += wC;
    }

    [unroll]
    for (uint s = 0u; s < 4u; ++s)
    {
        float edgeDiffV = baseDiff;

        if (stormActive)
        {
            const float diffNb = LfpmBaroStateIn[nbr47[s]].y;
            const float diffSum = diffSelfV + diffNb;
            edgeDiffV = (diffSum > 0.0f) ? ((2.0f * diffSelfV * diffNb) / diffSum) : 0.0f;
        }

        const float wV = edgeDiffV * lap47[s];
        const float wC = 0.25f * wV;
        off00_47[s] = -wV;
        off11_47[s] = -wC;
        diffDiagV += wV;
        diffDiagC += wC;
    }

    const uint4 edgeNbr = LfpmEdgeNbrIn[i];
    const float4 edgeLen = LfpmEdgeLenMIn[i];
    const float4 edgeDist = max(LfpmEdgeDistMIn[i], float4(1.0f));
    float outFlux = 0.0f;
    float oroUpdraftMS = 0.0f;

    [unroll]
    for (uint e = 0u; e < 4u; ++e)
    {
        const uint nb = edgeNbr[e];
        const float4 nbDir = LfpmDirSinLatIn[nb];
        const float3 chord = nbDir.xyz - dirSin.xyz;
        const float dLen = length(chord);
        float uFace = 0.0f;
        float edgeCoeff = 0.0f;

        if (dLen > 1e-12f)
        {
            const float4 nbEastElev = LfpmEastElevIn[nb];
            const float4 nbNorthMask = LfpmNorthMaskIn[nb];
            const float2 windNb = LfpmSampleWind(nb, base, n, broadcastAnnual);
            const float3 velNb = LfpmTangentToCart(windNb.x,
                                                   windNb.y,
                                                   nbEastElev.xyz,
                                                   nbNorthMask.xyz);
            const float3 velAvg = 0.5f * (velI + velNb);
            uFace = dot(velAvg, chord) / dLen;
            edgeCoeff = uFace * edgeLen[e] * invArea;
        }

        if (edgeCoeff > 0.0f)
        {
            outFlux += edgeCoeff;
        }
        else if (edgeCoeff < 0.0f)
        {
            if (stormActive && !isWater)
            {
                const float zNbM = max(0.0f, LfpmEastElevIn[nb].w) * 1000.0f;

                if (elevPosM > zNbM)
                {
                    oroUpdraftMS += 0.5f * (-uFace) * ((elevPosM - zNbM) / edgeDist[e]);
                }
            }

            bool matched = false;

            [unroll]
            for (uint s = 0u; s < 4u; ++s)
            {
                if (!matched && nbr03[s] == nb)
                {
                    off00_03[s] += edgeCoeff;
                    off11_03[s] += edgeCoeff;
                    matched = true;
                }
            }

            [unroll]
            for (uint s = 0u; s < 4u; ++s)
            {
                if (!matched && nbr47[s] == nb)
                {
                    off00_47[s] += edgeCoeff;
                    off11_47[s] += edgeCoeff;
                    matched = true;
                }
            }
        }
    }

    float kC = kCBase;
    const float kReevap = kCBase * beta;

    if (stormActive && !isWater)
    {
        oroUpdraftMS += 0.5f * uStorm * stormGeom.y;
        const float rawOro = oroUpdraftMS / k_LfpmRefOroVerticalMS;
        const float oroIndex = rawOro / fma(rawOro, 0.25f, 1.0f);
        const float frontLift = k_LfpmBaroFrontCondCoeff * sBaro;
        const float oroLift = k_LfpmOroCondCoeff * oroIndex;
        kC = kCBase * fma(stormTrackScale, frontLift + oroLift, 1.0f);
    }

    const uint hpOrder = HealpixOrderFromCellCount(n);
    float4 hOff00_03;
    float4 hOff00_47;
    float4 hOff11_03;
    float4 hOff11_47;
    ReorderOffToHealpix(i, hpOrder, nbr03, nbr47, off00_03, off00_47, hOff00_03, hOff00_47);
    ReorderOffToHealpix(i, hpOrder, nbr03, nbr47, off11_03, off11_47, hOff11_03, hOff11_47);

    BlockDiagOut[i] = float4(outFlux + diffDiagV + kC,
                             -(kReevap + eps * kF),
                             -kC,
                             outFlux + diffDiagC + kReevap + kF);
    BlockOff00_03Out[i] = hOff00_03;
    BlockOff00_47Out[i] = hOff00_47;
    BlockOff11_03Out[i] = hOff11_03;
    BlockOff11_47Out[i] = hOff11_47;

    const float rawEvap = LfpmComputeRawEvap(isWater,
                                             tSurfC,
                                             uMag,
                                             uStorm,
                                             LfpmParams.EnergyParams.y,
                                             pressurePa,
                                             relHumidity,
                                             evapPrefactor,
                                             LfpmParams.DerivedParams.w);
    const float evap = rawEvap * LfpmBudgetScalarIn[0];

    BlockOuterBOut[i] = float2(evap, 0.0f);
    BlockOuterXRW[i] = float4(0.0f);

    if (broadcastAnnual)
    {
        [unroll]
        for (uint m = 0u; m < k_LfpmMonthCount; ++m)
        {
            MonthlyEvapMSOut[m * n + i] = evap;
        }
    }
    else
    {
        MonthlyEvapMSOut[base + i] = evap;
    }

    LfpmCellStateOut[i] = float4(kF, eps, uMag, evap);
}

groupshared float2 s_WbSums[k_LfpmReduceThreads];

[shader("compute")]
[numthreads(256, 1, 1)]
void LfpmPrecipPostCS(uint3 tid : SV_DispatchThreadID,
                      uint3 gid : SV_GroupID,
                      uint gtid : SV_GroupIndex)
{
    const uint i = tid.x;
    const uint n = LfpmParams.CellCount;
    float evapVal = 0.0f;
    float netPrecipVal = 0.0f;

    if (i < n)
    {
        const uint base = LfpmParams.MonthIndex * n;
        const bool broadcastAnnual = (LfpmParams.Flags & k_LfpmFlagBroadcastAnnual) != 0u;
        const float4 xDf = BlockOuterXIn[i];
        const float wv = max(0.0f, xDf.x + xDf.y);
        const float wc = max(0.0f, xDf.z + xDf.w);
        const float4 cell = LfpmCellStateIn[i];
        const float kF = cell.x;
        const float eps = cell.y;
        const float uMag = cell.z;
        const float precip = kF * wc;
        const float precipMYr = precip * LfpmParams.DerivedParams.x;
        const float vFlux = uMag * wv;
        const float cFlux = uMag * wc;

        if (broadcastAnnual)
        {
            [unroll]
            for (uint m = 0u; m < k_LfpmMonthCount; ++m)
            {
                const uint idx = m * n + i;
                MonthlyPrecipMSOut[idx] = precip;
                MonthlyPrecipMYrOut[idx] = precipMYr;
                MonthlyVapourFluxOut[idx] = vFlux;
                MonthlyCloudFluxOut[idx] = cFlux;
            }
        }
        else
        {
            MonthlyPrecipMSOut[base + i] = precip;
            MonthlyPrecipMYrOut[base + i] = precipMYr;
            MonthlyVapourFluxOut[base + i] = vFlux;
            MonthlyCloudFluxOut[base + i] = cFlux;
        }

        evapVal = cell.w;
        netPrecipVal = (1.0f - eps) * precip;
    }

    s_WbSums[gtid] = float2(evapVal, netPrecipVal);
    GroupMemoryBarrierWithGroupSync();

    for (uint stride = k_LfpmReduceThreads >> 1u; stride > 0u; stride >>= 1u)
    {
        if (gtid < stride)
        {
            s_WbSums[gtid] += s_WbSums[gtid + stride];
        }

        GroupMemoryBarrierWithGroupSync();
    }

    if (gtid == 0u)
    {
        if ((LfpmParams.Flags & k_LfpmFlagBroadcastAnnual) != 0u)
        {
            [unroll]
            for (uint m = 0u; m < k_LfpmMonthCount; ++m)
            {
                LfpmWbPartialOut[m * LfpmParams.PartialCount + gid.x] = s_WbSums[0];
            }
        }
        else
        {
            LfpmWbPartialOut[LfpmParams.MonthIndex * LfpmParams.PartialCount + gid.x] = s_WbSums[0];
        }
    }
}

groupshared float4 s_AnnSum0[k_LfpmReduceThreads];
groupshared float2 s_AnnSum1[k_LfpmReduceThreads];

[shader("compute")]
[numthreads(256, 1, 1)]
void LfpmAnnualReduceCS(uint3 tid : SV_DispatchThreadID,
                        uint3 gid : SV_GroupID,
                        uint gtid : SV_GroupIndex)
{
    const uint i = tid.x;
    const uint n = LfpmParams.CellCount;
    float4 local0 = float4(0.0f);
    float2 local1 = float2(0.0f);

    if (i < n)
    {
        const bool tidalLock = (LfpmParams.Flags & k_LfpmFlagTidalLock) != 0u;
        const float obliqRad = LfpmParams.PlanetParams.z;
        const float sinLat = LfpmDirSinLatIn[i].w;
        const uint maskBits = GetLfpmMaskBits(LfpmNorthMaskIn[i].w);
        const bool isOcean = (maskBits & 1u) != 0u;

        float pMonth[12];
        float tMonth[12];
        float pAnnual = 0.0f;
        float eAnnual = 0.0f;
        float heatIndexI = 0.0f;

        const float secondsPerMonth = LfpmParams.DerivedParams.x * LfpmParams.JrParams.w;

        [unroll]
        for (uint m = 0u; m < k_LfpmMonthCount; ++m)
        {
            const uint idx = m * n + i;
            const float pM = MonthlyPrecipMSIn[idx] * secondsPerMonth;
            pMonth[m] = pM;
            pAnnual += pM;
            eAnnual += MonthlyEvapMSIn[idx] * secondsPerMonth;

            const float tC = MonthlyTempCIn[idx];
            tMonth[m] = tC;

            if (tC > 0.0f)
            {
                heatIndexI += pow(tC * 0.2f, 1.514f);
            }
        }

        float wetShare = 0.25f;
        float siVal = 0.0f;

        if (pAnnual > k_LfpmMinPrecipDenomMYr)
        {
            float max3Sum = 0.0f;

            [unroll]
            for (uint m = 0u; m < k_LfpmMonthCount; ++m)
            {
                const float s3 = pMonth[m]
                    + pMonth[(m + 1u) % k_LfpmMonthCount]
                    + pMonth[(m + 2u) % k_LfpmMonthCount];
                max3Sum = max(max3Sum, s3);
            }

            wetShare = clamp(max3Sum / pAnnual, 0.25f, 1.0f);

            const float pBarMonth = pAnnual * LfpmParams.JrParams.w;
            float absDevSum = 0.0f;

            [unroll]
            for (uint m = 0u; m < k_LfpmMonthCount; ++m)
            {
                absDevSum += abs(pMonth[m] - pBarMonth);
            }

            siVal = clamp(absDevSum / pAnnual, 0.0f, 11.0f / 6.0f);
        }

        float petAnnual = 0.0f;

        if (heatIndexI > 0.0f)
        {
            const float aExp = 6.75e-7f * heatIndexI * heatIndexI * heatIndexI
                - 7.71e-5f * heatIndexI * heatIndexI
                + 1.792e-2f * heatIndexI
                + 0.49239f;

            [unroll]
            for (uint m = 0u; m < k_LfpmMonthCount; ++m)
            {
                const float tC = tMonth[m];

                if (tC <= 0.0f)
                {
                    continue;
                }

                const float dayFac = tidalLock ? 1.0f : LfpmComputeDaylightFactor(sinLat, obliqRad, m);
                petAnnual += 0.016f * dayFac * pow((10.0f * tC) / heatIndexI, aExp);
            }
        }

        PrecipAnnualMYrOut[i] = pAnnual;
        EvapAnnualMYrOut[i] = eAnnual;
        PetAnnualMYrOut[i] = petAnnual;
        FloodRainShareOut[i] = wetShare;
        SeasonalityIndexOut[i] = siVal;
        AridityIndexOut[i] = pAnnual / max(petAnnual, k_LfpmMinPetMYr);

        local0.x = pAnnual;

        if (isOcean)
        {
            local1.x = eAnnual;
            local1.y = 1.0f;
        }
        else
        {
            local0.y = pAnnual;
            local0.z = wetShare;
            local0.w = 1.0f;
        }
    }

    s_AnnSum0[gtid] = local0;
    s_AnnSum1[gtid] = local1;
    GroupMemoryBarrierWithGroupSync();

    for (uint stride = k_LfpmReduceThreads >> 1u; stride > 0u; stride >>= 1u)
    {
        if (gtid < stride)
        {
            s_AnnSum0[gtid] += s_AnnSum0[gtid + stride];
            s_AnnSum1[gtid] += s_AnnSum1[gtid + stride];
        }

        GroupMemoryBarrierWithGroupSync();
    }

    if (gtid == 0u)
    {
        LfpmAnnualPartialOut[gid.x * 2u] = s_AnnSum0[0];
        LfpmAnnualPartialOut[gid.x * 2u + 1u] = float4(s_AnnSum1[0], 0.0f, 0.0f);
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void LfpmStatsReduceCS(uint3 tid : SV_DispatchThreadID, uint gtid : SV_GroupIndex)
{
    const uint partialCount = LfpmParams.PartialCount;
    float4 ann0 = float4(0.0f);
    float2 ann1 = float2(0.0f);
    float2 wb = float2(0.0f);

    for (uint p = gtid; p < partialCount; p += k_LfpmReduceThreads)
    {
        ann0 += LfpmAnnualPartialIn[p * 2u];
        ann1 += LfpmAnnualPartialIn[p * 2u + 1u].xy;
    }

    const uint totalWb = partialCount * k_LfpmMonthCount;

    for (uint p = gtid; p < totalWb; p += k_LfpmReduceThreads)
    {
        wb += LfpmWbPartialIn[p];
    }

    s_AnnSum0[gtid] = ann0;
    s_AnnSum1[gtid] = ann1;
    s_WbSums[gtid] = wb;
    GroupMemoryBarrierWithGroupSync();

    for (uint stride = k_LfpmReduceThreads >> 1u; stride > 0u; stride >>= 1u)
    {
        if (gtid < stride)
        {
            s_AnnSum0[gtid] += s_AnnSum0[gtid + stride];
            s_AnnSum1[gtid] += s_AnnSum1[gtid + stride];
            s_WbSums[gtid] += s_WbSums[gtid + stride];
        }

        GroupMemoryBarrierWithGroupSync();
    }

    if (gtid == 0u)
    {
        const float4 t0 = s_AnnSum0[0];
        const float2 t1 = s_AnnSum1[0];
        const float2 twb = s_WbSums[0];
        const float invN = LfpmParams.EnergyParams.z;

        LfpmGlobalStatsOut[0] = t0.x * invN;
        LfpmGlobalStatsOut[1] = (t0.w > 0.0f) ? (t0.y / t0.w) : 0.0f;
        LfpmGlobalStatsOut[2] = (t1.y > 0.0f) ? (t1.x / t1.y) : 0.0f;
        LfpmGlobalStatsOut[3] = (t0.w > 0.0f) ? (t0.z / t0.w) : 0.25f;
        LfpmGlobalStatsOut[4] = twb.x;
        LfpmGlobalStatsOut[5] = twb.y;
    }
}
