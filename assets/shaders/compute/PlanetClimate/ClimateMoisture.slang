implementing ClimateSphere;
import LodestoneAttributes;
import LodestoneBuffers;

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
internal static const float k_LfpmGustWindReactionMS = 2.5f;
internal static const float k_LfpmGustWindEvapMS = 3.8f;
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
internal static const float k_LfpmRefOroVerticalMS = 0.06f;
internal static const float k_LfpmOroSatCoeff = 0.80f;
internal static const float k_LfpmArrheniusRefK = 288.0f;
internal static const float k_LfpmArrheniusSlopeK = 5419.0f;
internal static const float k_LfpmBetaMin = 0.5f;
internal static const float k_LfpmBetaMax = 80.0f;
internal static const float k_LfpmKelvinOffset = 273.15f;

// Uniform buffer (never named Params).
ConstantBuffer<LfpmUniforms> LfpmParams;

struct MoistureBuffers
{
    ReadBuffer<float4> DirSinLat;
    ReadBuffer<float4> EastElev;
    ReadBuffer<float4> NorthMask;
    ReadBuffer<uint4> EdgeNbr;
    ReadBuffer<float4> EdgeLenM;
    ReadBuffer<float4> EdgeDistM;
    ReadBuffer<uint4> LapNbr03;
    ReadBuffer<uint4> LapNbr47;
    ReadBuffer<float4> LapGeom03;
    ReadBuffer<float4> LapGeom47;
    ReadBuffer<float> RingQMonthly;

    [ls_resource_tags("SameAs:Moisture.StormGeom")]
    ReadBuffer<float2> StormGeomIn;
    [ls_resource_tags("Access:WriteOnly SameAs:Moisture.StormGeom")]
    ReadWriteBuffer<float2> StormGeomOut;

    [ls_resource_tags("SameAs:Moisture.BaroState")]
    ReadBuffer<float4> BaroStateIn;
    [ls_resource_tags("Access:WriteOnly SameAs:Moisture.BaroState")]
    ReadWriteBuffer<float4> BaroStateOut;

    [ls_resource_tags("SameAs:Moisture.BaroTmp")]
    ReadBuffer<float4> BaroTmpIn;
    [ls_resource_tags("Access:WriteOnly SameAs:Moisture.BaroTmp")]
    ReadWriteBuffer<float4> BaroTmpOut;

    [ls_resource_tags("SameAs:Moisture.CellState")]
    ReadBuffer<float4> CellStateIn;
    [ls_resource_tags("Access:WriteOnly SameAs:Moisture.CellState")]
    ReadWriteBuffer<float4> CellStateOut;

    [ls_resource_tags("SameAs:Moisture.MonthlyPrecipMS")]
    ReadBuffer<float> MonthlyPrecipMSIn;
    [ls_resource_tags("Access:WriteOnly SameAs:Moisture.MonthlyPrecipMS")]
    ReadWriteBuffer<float> MonthlyPrecipMSOut;
    [ls_resource_tags("Access:WriteOnly SameAs:Moisture.MonthlyPrecipMYr")]
    ReadWriteBuffer<float> MonthlyPrecipMYrOut;
    [ls_resource_tags("SameAs:Moisture.MonthlyEvapMS")]
    ReadBuffer<float> MonthlyEvapMSIn;
    [ls_resource_tags("Access:WriteOnly SameAs:Moisture.MonthlyEvapMS")]
    ReadWriteBuffer<float> MonthlyEvapMSOut;
    [ls_resource_tags("Access:WriteOnly SameAs:Moisture.MonthlyVapourFlux")]
    ReadWriteBuffer<float> MonthlyVapourFluxOut;
    [ls_resource_tags("Access:WriteOnly SameAs:Moisture.MonthlyCloudFlux")]
    ReadWriteBuffer<float> MonthlyCloudFluxOut;
    [ls_resource_tags("Access:WriteOnly SameAs:Moisture.MonthlyStormTrack")]
    ReadWriteBuffer<float> MonthlyStormTrackOut;
    [ls_resource_tags("Access:WriteOnly SameAs:Moisture.MonthlyConvective")]
    ReadWriteBuffer<float> MonthlyConvectiveOut;
    [ls_resource_tags("Access:WriteOnly SameAs:Moisture.MonthlyCloudLow")]
    ReadWriteBuffer<float> MonthlyCloudLowOut;
    [ls_resource_tags("Access:WriteOnly SameAs:Moisture.MonthlyCloudMid")]
    ReadWriteBuffer<float> MonthlyCloudMidOut;
    [ls_resource_tags("Access:WriteOnly SameAs:Moisture.MonthlyCloudHigh")]
    ReadWriteBuffer<float> MonthlyCloudHighOut;

    [ls_resource_tags("Access:WriteOnly SameAs:Moisture.PrecipAnnualMYr")]
    ReadWriteBuffer<float> PrecipAnnualMYrOut;
    [ls_resource_tags("Access:WriteOnly SameAs:Moisture.EvapAnnualMYr")]
    ReadWriteBuffer<float> EvapAnnualMYrOut;
    [ls_resource_tags("Access:WriteOnly SameAs:Moisture.PetAnnualMYr")]
    ReadWriteBuffer<float> PetAnnualMYrOut;
    [ls_resource_tags("Access:WriteOnly SameAs:Moisture.FloodRainShare")]
    ReadWriteBuffer<float> FloodRainShareOut;
    [ls_resource_tags("Access:WriteOnly SameAs:Moisture.SeasonalityIndex")]
    ReadWriteBuffer<float> SeasonalityIndexOut;
    [ls_resource_tags("Access:WriteOnly SameAs:Moisture.AridityIndex")]
    ReadWriteBuffer<float> AridityIndexOut;

    [ls_resource_tags("SameAs:Moisture.WbPartial")]
    ReadBuffer<float2> WbPartialIn;
    [ls_resource_tags("Access:WriteOnly SameAs:Moisture.WbPartial")]
    ReadWriteBuffer<float2> WbPartialOut;

    [ls_resource_tags("SameAs:Moisture.AnnualPartial")]
    ReadBuffer<float4> AnnualPartialIn;
    [ls_resource_tags("Access:WriteOnly SameAs:Moisture.AnnualPartial")]
    ReadWriteBuffer<float4> AnnualPartialOut;

    [ls_resource_tags("Access:WriteOnly SameAs:Moisture.GlobalStats")]
    ReadWriteBuffer<float> GlobalStatsOut;

    [ls_resource_tags("SameAs:Moisture.BudgetPartial")]
    ReadBuffer<float4> BudgetPartialIn;
    [ls_resource_tags("Access:WriteOnly SameAs:Moisture.BudgetPartial")]
    ReadWriteBuffer<float4> BudgetPartialOut;

    [ls_resource_tags("SameAs:Moisture.BudgetScalar")]
    ReadBuffer<float> BudgetScalarIn;
    [ls_resource_tags("Access:WriteOnly SameAs:Moisture.BudgetScalar")]
    ReadWriteBuffer<float> BudgetScalarOut;
};

[ls_resource_tags("moisture")]
BindingGroup<MoistureBuffers> Moisture;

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
        return Thermal.MonthlyTempCIn[base + cell];
    }

    float sum = 0.0f;

    [unroll]
    for (uint m = 0u; m < k_LfpmMonthCount; ++m)
    {
        sum += Thermal.MonthlyTempCIn[m * cell_count + cell];
    }

    return sum * LfpmParams.JrParams.w;
}

internal float2 LfpmSampleWind(uint cell, uint base, uint cell_count, bool broadcast_annual)
{
    if (!broadcast_annual)
    {
        return float2(Winds.MonthlyWindEastIn[base + cell], Winds.MonthlyWindNorthIn[base + cell]);
    }

    float2 sum = float2(0.0f, 0.0f);

    [unroll]
    for (uint m = 0u; m < k_LfpmMonthCount; ++m)
    {
        const uint idx = m * cell_count + cell;
        sum += float2(Winds.MonthlyWindEastIn[idx], Winds.MonthlyWindNorthIn[idx]);
    }

    return sum * LfpmParams.JrParams.w;
}

internal float LfpmSampleAlbedo(uint cell, uint base, uint cell_count, bool broadcast_annual)
{
    if (!broadcast_annual)
    {
        return clamp(Thermal.AlbedoMonthlyIn[base + cell], 0.0f, 1.0f);
    }

    float sum = 0.0f;

    [unroll]
    for (uint m = 0u; m < k_LfpmMonthCount; ++m)
    {
        sum += Thermal.AlbedoMonthlyIn[m * cell_count + cell];
    }

    return clamp(sum * LfpmParams.JrParams.w, 0.0f, 1.0f);
}

internal float LfpmSampleRingQ(uint ring_idx, uint month_idx, bool broadcast_annual)
{
    const uint rowBase = ring_idx * k_LfpmMonthCount;

    if (!broadcast_annual)
    {
        return Moisture.RingQMonthly[rowBase + month_idx];
    }

    float sum = 0.0f;

    [unroll]
    for (uint m = 0u; m < k_LfpmMonthCount; ++m)
    {
        sum += Moisture.RingQMonthly[rowBase + m];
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
    // Quadrature subgrid gustiness prevents a sharp calm-belt cusp where monthly-mean vector wind crosses zero.
    const float uEvapSq = fma(u_mag, u_mag, fma(0.25f * u_storm, u_storm, k_LfpmGustWindEvapMS * k_LfpmGustWindEvapMS));
    const float uEvap = sqrt(uEvapSq);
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

        const uint maskBits = GetLfpmMaskBits(Moisture.NorthMask[i].w);
        const bool isWater = (maskBits & 3u) != 0u;
        const float tSurfC = LfpmSampleTempC(i, base, n, broadcastAnnual);
        const float tK = clamp(tSurfC + k_LfpmKelvinOffset, 100.0f, 450.0f);
        const float2 wind = LfpmSampleWind(i, base, n, broadcastAnnual);
        const float uMag = sqrt(fma(wind.x, wind.x, wind.y * wind.y));
        const float sBaro = Moisture.BaroStateIn[i].x;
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
            qMonthly = Thermal.TidalQ[i];
        }
        else
        {
            const uint ringIdx = EnergyWinds.CellRingIdx[i];
            qMonthly = LfpmSampleRingQ(ringIdx, m, broadcastAnnual);
        }

        const float albedo = LfpmSampleAlbedo(i, base, n, broadcastAnnual);
        const float netSw = max(0.0f, qMonthly * (1.0f - albedo));
        const float sfcAbsSw = (1.0f - atmSwAbsFrac) * netSw;
        const float capMS = sfcAbsSw * invRhoWaterLv;

        const float olrWM2 = max(0.0f, Thermal.OlrMeanIn[i]);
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
            Moisture.BudgetPartialOut[gid.x] = total;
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
        acc += Moisture.BudgetPartialIn[p];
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

            Moisture.BudgetScalarOut[0] = evapScale;
            Moisture.BudgetScalarOut[1] = budgetMS;
            Moisture.BudgetScalarOut[2] = capMeanMS;
            Moisture.BudgetScalarOut[3] = rawEvapMean;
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
        Moisture.StormGeomOut[i] = float2(0.0f, 0.0f);
        return;
    }

    const float sinLat = Moisture.DirSinLat[i].w;
    const float fRatio = abs(sinLat) * LfpmParams.PlanetParams.w;
    const float fSq = fRatio * fRatio;
    const float rotFactor = fSq / (1.0f + fSq);

    const float zSelfM = max(0.0f, Moisture.EastElev[i].w) * 1000.0f;
    const uint4 edgeNbr = Moisture.EdgeNbr[i];
    const float4 edgeDist = max(Moisture.EdgeDistM[i], float4(1.0f));
    float gradSqSum = 0.0f;

    [unroll]
    for (uint e = 0u; e < 4u; ++e)
    {
        const uint nb = edgeNbr[e];
        const float zNbM = max(0.0f, Moisture.EastElev[nb].w) * 1000.0f;
        const float slope = (zNbM - zSelfM) / edgeDist[e];
        gradSqSum = fma(slope, slope, gradSqSum);
    }

    Moisture.StormGeomOut[i] = float2(rotFactor, sqrt(0.5f * gradSqSum));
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
    const float elevPosKm = max(0.0f, Moisture.EastElev[i].w);
    const float tSlSelf = fma(elevPosKm, lapseRate, tSelf);

    if (stormTrackScale <= 0.0f)
    {
        Moisture.BaroStateOut[i] = float4(0.0f, baseDiff, tSlSelf, 0.0f);
        return;
    }

    const uint4 edgeNbr = Moisture.EdgeNbr[i];
    const float4 edgeDist = max(Moisture.EdgeDistM[i], float4(1.0f));
    float gradSqSum = 0.0f;

    [unroll]
    for (uint e = 0u; e < 4u; ++e)
    {
        const uint nb = edgeNbr[e];
        const float tNb = LfpmSampleTempC(nb, base, n, broadcastAnnual);
        const float elevNbPosKm = max(0.0f, Moisture.EastElev[nb].w);
        const float tSlNb = fma(elevNbPosKm, lapseRate, tNb);
        const float dtDr = (tSlNb - tSlSelf) / edgeDist[e];
        gradSqSum = fma(dtDr, dtDr, gradSqSum);
    }

    const float gradTMag = sqrt(0.5f * gradSqSum);
    const float rotFactor = Moisture.StormGeomIn[i].x;
    const float eadyScale = eadyThermalWindCoeff / k_LfpmEadyRefGrowthRateS;
    // Taper moisture storm index in freezing polar air so sea-ice/polar cliff edges do not inject phantom storms.
    const float tWarm = clamp((tSlSelf + 15.0f) * (1.0f / 15.0f), 0.0f, 1.0f);
    const float warmFactor = 0.15f + 0.85f * (tWarm * tWarm * (3.0f - 2.0f * tWarm));
    const float sRaw = rotFactor * warmFactor * eadyScale * gradTMag;
    const float sBaro = sRaw / fma(sRaw, 0.25f, 1.0f);
    const float diffV = fma(stormTrackScale * k_LfpmBaroDiffVapourM2S, sBaro, baseDiff);

    Moisture.BaroStateOut[i] = float4(sBaro, diffV, tSlSelf, 0.0f);
}

internal float4 LfpmSmoothBaroCell(uint i, ReadBuffer<float4> src)
{
    const float4 selfState = src[i];
    const float stormTrackScale = LfpmParams.PhysicsParams.w;

    if (stormTrackScale <= 0.0f)
    {
        return selfState;
    }

    const uint hpOrder = HealpixOrderFromCellCount(LfpmParams.CellCount);
    uint4 n03;
    uint4 n47;
    HealpixNeighbors8(i, hpOrder, n03, n47);

    float sSum = 2.0f * selfState.x;
    sSum += src[n03.x].x + src[n03.y].x + src[n03.z].x + src[n03.w].x;
    sSum += src[n47.x].x + src[n47.y].x + src[n47.z].x + src[n47.w].x;

    const float sSmooth = sSum * 0.1f;
    const float baseDiff = LfpmParams.PhysicsParams.y;
    const float diffV = fma(stormTrackScale * k_LfpmBaroDiffVapourM2S, sSmooth, baseDiff);
    return float4(sSmooth, diffV, selfState.z, 0.0f);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void LfpmBaroSmoothToTmpCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= LfpmParams.CellCount)
    {
        return;
    }

    Moisture.BaroTmpOut[i] = LfpmSmoothBaroCell(i, Moisture.BaroStateIn);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void LfpmBaroSmoothFromTmpCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= LfpmParams.CellCount)
    {
        return;
    }

    Moisture.BaroStateOut[i] = LfpmSmoothBaroCell(i, Moisture.BaroTmpIn);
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

    const float4 dirSin = Moisture.DirSinLat[i];
    const float4 eastElev = Moisture.EastElev[i];
    const float4 northMask = Moisture.NorthMask[i];
    const float elevKm = eastElev.w;
    const float elevPosM = max(0.0f, elevKm) * 1000.0f;
    const uint maskBits = GetLfpmMaskBits(northMask.w);
    const bool isWater = (maskBits & 3u) != 0u;

    const float tSurfC = LfpmSampleTempC(i, base, n, broadcastAnnual);
    const float2 windI = LfpmSampleWind(i, base, n, broadcastAnnual);
    const float uMag = sqrt(fma(windI.x, windI.x, windI.y * windI.y));
    const float3 velI = LfpmTangentToCart(windI.x, windI.y, eastElev.xyz, northMask.xyz);

    const float2 stormGeom = Moisture.StormGeomIn[i];
    const float4 baroState = Moisture.BaroStateIn[i];
    const float sBaro = baroState.x;
    const float diffSelfV = baroState.y;

    const float uStorm = stormActive ? (stormTrackScale * k_LfpmBaroWindSpeedMS * sBaro) : 0.0f;
    const float uEff = sqrt(fma(uMag, uMag, fma(uStorm, uStorm, k_LfpmGustWindReactionMS * k_LfpmGustWindReactionMS)));
    const float kCBase = uEff / lC;
    const float kF = uEff / lF;
    const float beta = LfpmComputeBeta(tSurfC, beta0);
    const float eps = isWater ? 0.0f : LfpmComputeLandRecycling(elevKm, tSurfC, epsMax, recycleScaleKm);

    const uint4 nbr03 = Moisture.LapNbr03[i];
    const uint4 nbr47 = Moisture.LapNbr47[i];
    const float4 lap03 = Moisture.LapGeom03[i];
    const float4 lap47 = Moisture.LapGeom47[i];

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
            const float diffNb = Moisture.BaroStateIn[nbr03[s]].y;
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
            const float diffNb = Moisture.BaroStateIn[nbr47[s]].y;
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

    const uint4 edgeNbr = Moisture.EdgeNbr[i];
    const float4 edgeLen = Moisture.EdgeLenM[i];
    const float4 edgeDist = max(Moisture.EdgeDistM[i], float4(1.0f));
    float outFlux = 0.0f;
    float oroUpdraftMS = 0.0f;

    [unroll]
    for (uint e = 0u; e < 4u; ++e)
    {
        const uint nb = edgeNbr[e];
        const float4 nbDir = Moisture.DirSinLat[nb];
        const float3 chord = nbDir.xyz - dirSin.xyz;
        const float dLen = length(chord);
        float uFace = 0.0f;
        float edgeCoeff = 0.0f;

        if (dLen > 1e-12f)
        {
            const float4 nbEastElev = Moisture.EastElev[nb];
            const float4 nbNorthMask = Moisture.NorthMask[nb];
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
                const float zNbM = max(0.0f, Moisture.EastElev[nb].w) * 1000.0f;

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

    if (stormActive)
    {
        const float frontLift = k_LfpmBaroFrontCondCoeff * sBaro;
        float oroLift = 0.0f;

        if (!isWater)
        {
            oroUpdraftMS += 0.5f * uStorm * stormGeom.y;
            const float rawOro = oroUpdraftMS / k_LfpmRefOroVerticalMS;
            const float oroIndex = rawOro / fma(rawOro, k_LfpmOroSatCoeff, 1.0f);
            oroLift = k_LfpmOroCondCoeff * oroIndex;
        }

        kC = kCBase * fma(stormTrackScale, frontLift + oroLift, 1.0f);
    }

    const uint hpOrder = HealpixOrderFromCellCount(n);
    float4 hOff00_03;
    float4 hOff00_47;
    float4 hOff11_03;
    float4 hOff11_47;
    ReorderOffToHealpix(i, hpOrder, nbr03, nbr47, off00_03, off00_47, hOff00_03, hOff00_47);
    ReorderOffToHealpix(i, hpOrder, nbr03, nbr47, off11_03, off11_47, hOff11_03, hOff11_47);

    BlockLevel.DiagOut[i] = float4(outFlux + diffDiagV + kC,
                             -(kReevap + eps * kF),
                             -kC,
                             outFlux + diffDiagC + kReevap + kF);
    BlockLevel.Off00_03Out[i] = hOff00_03;
    BlockLevel.Off00_47Out[i] = hOff00_47;
    BlockLevel.Off11_03Out[i] = hOff11_03;
    BlockLevel.Off11_47Out[i] = hOff11_47;

    const float rawEvap = LfpmComputeRawEvap(isWater,
                                             tSurfC,
                                             uMag,
                                             uStorm,
                                             LfpmParams.EnergyParams.y,
                                             pressurePa,
                                             relHumidity,
                                             evapPrefactor,
                                             LfpmParams.DerivedParams.w);
    const float evap = rawEvap * Moisture.BudgetScalarIn[0];

    BlockBicg.OuterBOut[i] = float2(evap, 0.0f);
    BlockBicg.OuterXRW[i] = float4(0.0f);

    if (broadcastAnnual)
    {
        [unroll]
        for (uint m = 0u; m < k_LfpmMonthCount; ++m)
        {
            Moisture.MonthlyEvapMSOut[m * n + i] = evap;
        }
    }
    else
    {
        Moisture.MonthlyEvapMSOut[base + i] = evap;
    }

    Moisture.CellStateOut[i] = float4(kF, eps, uMag, evap);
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
        const float4 xDf = BlockBicg.OuterXIn[i];
        const float wv = max(0.0f, xDf.x + xDf.y);
        const float wc = max(0.0f, xDf.z + xDf.w);
        const float4 cell = Moisture.CellStateIn[i];
        const float kF = cell.x;
        const float eps = cell.y;
        const float uMag = cell.z;
        const float precip = kF * wc;
        const float precipMYr = precip * LfpmParams.DerivedParams.x;
        const float vFlux = uMag * wv;
        const float cFlux = uMag * wc;

        // Weather Director diagnostics: monthly storm track, deep-convection proxy, and 3-band cloud layers.
        const float sBaro = Moisture.BaroStateIn[i].x;
        const float tSurfC = LfpmSampleTempC(i, base, n, broadcastAnnual);
        const uint maskBits = GetLfpmMaskBits(Moisture.NorthMask[i].w);
        const bool isWater = (maskBits & 3u) != 0u;
        const float pWet = precipMYr / (precipMYr + 0.8f);
        const float wcFrac = wc / (wc + 0.015f);

        const float tWarmNorm = clamp((tSurfC - 10.0f) * (1.0f / 18.0f), 0.0f, 1.0f);
        const float tWarm = tWarmNorm * tWarmNorm * (3.0f - 2.0f * tWarmNorm);
        const float shearBoost = 0.60f + 0.40f * clamp(0.50f * sBaro + (isWater ? 0.0f : 0.45f), 0.0f, 1.0f);
        const float convIdx = clamp(tWarm * pWet * shearBoost, 0.0f, 1.0f);

        const float tCoolNorm = clamp((24.0f - tSurfC) * (1.0f / 18.0f), 0.0f, 1.0f);
        const float tCool = tCoolNorm * tCoolNorm * (3.0f - 2.0f * tCoolNorm);
        const float seaIceFreezeC = LfpmParams.EnergyParams.y;
        const float iceFree = (isWater && tSurfC < seaIceFreezeC) ? 0.15f : 1.0f;
        const float marineLow = isWater ? (0.45f * tCool * iceFree) : (0.35f * tCool * pWet);
        const float cloudLow = clamp(marineLow + 0.65f * wcFrac * (0.40f + 0.60f * tCool), 0.0f, 1.0f);

        const float baroFrac = sBaro / (sBaro + 0.70f);
        const float cloudMid = clamp(baroFrac * (0.35f + 0.65f * max(pWet, wcFrac)) + 0.25f * wcFrac, 0.0f, 1.0f);
        const float cloudHigh = clamp(convIdx + 0.45f * (sBaro / (sBaro + 1.0f)) * pWet, 0.0f, 1.0f);

        if (broadcastAnnual)
        {
            [unroll]
            for (uint m = 0u; m < k_LfpmMonthCount; ++m)
            {
                const uint idx = m * n + i;
                Moisture.MonthlyPrecipMSOut[idx] = precip;
                Moisture.MonthlyPrecipMYrOut[idx] = precipMYr;
                Moisture.MonthlyVapourFluxOut[idx] = vFlux;
                Moisture.MonthlyCloudFluxOut[idx] = cFlux;
                Moisture.MonthlyStormTrackOut[idx] = sBaro;
                Moisture.MonthlyConvectiveOut[idx] = convIdx;
                Moisture.MonthlyCloudLowOut[idx] = cloudLow;
                Moisture.MonthlyCloudMidOut[idx] = cloudMid;
                Moisture.MonthlyCloudHighOut[idx] = cloudHigh;
            }
        }
        else
        {
            Moisture.MonthlyPrecipMSOut[base + i] = precip;
            Moisture.MonthlyPrecipMYrOut[base + i] = precipMYr;
            Moisture.MonthlyVapourFluxOut[base + i] = vFlux;
            Moisture.MonthlyCloudFluxOut[base + i] = cFlux;
            Moisture.MonthlyStormTrackOut[base + i] = sBaro;
            Moisture.MonthlyConvectiveOut[base + i] = convIdx;
            Moisture.MonthlyCloudLowOut[base + i] = cloudLow;
            Moisture.MonthlyCloudMidOut[base + i] = cloudMid;
            Moisture.MonthlyCloudHighOut[base + i] = cloudHigh;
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
                Moisture.WbPartialOut[m * LfpmParams.PartialCount + gid.x] = s_WbSums[0];
            }
        }
        else
        {
            Moisture.WbPartialOut[LfpmParams.MonthIndex * LfpmParams.PartialCount + gid.x] = s_WbSums[0];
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
        const float sinLat = Moisture.DirSinLat[i].w;
        const uint maskBits = GetLfpmMaskBits(Moisture.NorthMask[i].w);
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
            const float pM = Moisture.MonthlyPrecipMSIn[idx] * secondsPerMonth;
            pMonth[m] = pM;
            pAnnual += pM;
            eAnnual += Moisture.MonthlyEvapMSIn[idx] * secondsPerMonth;

            const float tC = Thermal.MonthlyTempCIn[idx];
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

        Moisture.PrecipAnnualMYrOut[i] = pAnnual;
        Moisture.EvapAnnualMYrOut[i] = eAnnual;
        Moisture.PetAnnualMYrOut[i] = petAnnual;
        Moisture.FloodRainShareOut[i] = wetShare;
        Moisture.SeasonalityIndexOut[i] = siVal;
        Moisture.AridityIndexOut[i] = pAnnual / max(petAnnual, k_LfpmMinPetMYr);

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
        Moisture.AnnualPartialOut[gid.x * 2u] = s_AnnSum0[0];
        Moisture.AnnualPartialOut[gid.x * 2u + 1u] = float4(s_AnnSum1[0], 0.0f, 0.0f);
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
        ann0 += Moisture.AnnualPartialIn[p * 2u];
        ann1 += Moisture.AnnualPartialIn[p * 2u + 1u].xy;
    }

    const uint totalWb = partialCount * k_LfpmMonthCount;

    for (uint p = gtid; p < totalWb; p += k_LfpmReduceThreads)
    {
        wb += Moisture.WbPartialIn[p];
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

        Moisture.GlobalStatsOut[0] = t0.x * invN;
        Moisture.GlobalStatsOut[1] = (t0.w > 0.0f) ? (t0.y / t0.w) : 0.0f;
        Moisture.GlobalStatsOut[2] = (t1.y > 0.0f) ? (t1.x / t1.y) : 0.0f;
        Moisture.GlobalStatsOut[3] = (t0.w > 0.0f) ? (t0.z / t0.w) : 0.25f;
        Moisture.GlobalStatsOut[4] = twb.x;
        Moisture.GlobalStatsOut[5] = twb.y;
    }
}
