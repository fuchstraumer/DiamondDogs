implementing ClimateSphere;

// Credits: Held and Hou (1980) and Held (2000), Hadley width scaling; Lindzen and Nigam (1987), friction
//   balance winds; Rhines (1975), zonal bands.
// References: applications/PlanetGen/climate/REFERENCES.md

// =============================================================================
// GPU Atmosphere Winds (high-obliquity polar taper + T_eq - T_pole blend)
// =============================================================================
// Fragment included by ClimateSphere.slang after ClimateOceanEbm.slang.
// Zero shaderFloat64, zero float atomics (100% WebGPU-safe).

internal static const uint k_ItczThreads = 64u;
groupshared float gs_ItczMax[k_ItczThreads];
groupshared float gs_ItczNum[k_ItczThreads];
groupshared float gs_ItczDen[k_ItczThreads];

internal float2 EwComputeGeostrophicWind(uint i)
{
    const float p0 = EwPressureIn[i];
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
        const float3 chord = EwCellDirSinLatIn[nb].xyz - EwCellDirSinLatIn[i].xyz;
        const float dx = dot(chord, EwCellBasisEastIn[i].xyz) * EwUniforms.RadiusM;
        const float dy = dot(chord, EwCellBasisNorthIn[i].xyz) * EwUniforms.RadiusM;
        const float dp = EwPressureIn[nb] - p0;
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
        gx = -((a11 * b0 - a01 * b1) / det) / k_EwRhoAirWind;
        gy = -((-a01 * b0 + a00 * b1) / det) / k_EwRhoAirWind;
    }

    const float coriolis = 2.0f * EwUniforms.RotationRateRadS * EwCellDirSinLatIn[i].w;
    const float friction = EwIsConnectedOcean(EwCellMaskFlagsIn[i]) ? k_EwEpsOcean : k_EwEpsLand;
    const float denom = friction * friction + coriolis * coriolis;
    float ue = (friction * gx + coriolis * gy) / denom;
    float un = (friction * gy - coriolis * gx) / denom;
    const float speed = sqrt(ue * ue + un * un);

    if (speed > k_EwMaxWindSpeedMS)
    {
        const float scale = k_EwMaxWindSpeedMS / speed;
        ue *= scale;
        un *= scale;
    }

    return float2(ue, un);
}

// Initial A2 geostrophic winds from zonal pressure written by EwInitStateCS.
[shader("compute")]
[numthreads(256, 1, 1)]
void WindsInitialGeostrophicCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= EwUniforms.CellCount)
    {
        return;
    }

    EwAnnualWindRW[i] = EwComputeGeostrophicWind(i);
}

// Computes annual equator-minus-pole temperature contrast for high-obliquity regime blend.
[shader("compute")]
[numthreads(256, 1, 1)]
void WindsZonalWeightPartialCS(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    const uint i = tid.x;
    const uint n = EwUniforms.CellCount;
    float4 local = float4(0.0f, 0.0f, 0.0f, 0.0f);

    if (i < n)
    {
        const float absSin = abs(EwCellDirSinLatIn[i].w);

        if (absSin < 0.25f)
        {
            float sum = 0.0f;

            [unroll]
            for (uint m = 0u; m < k_EwMonths; ++m)
            {
                sum += EwTempSlMonthlyIn[m * n + i];
            }

            local = float4(sum, 12.0f, 0.0f, 0.0f);
        }
        else if (absSin > 0.85f)
        {
            float sum = 0.0f;

            [unroll]
            for (uint m = 0u; m < k_EwMonths; ++m)
            {
                sum += EwTempSlMonthlyIn[m * n + i];
            }

            local = float4(0.0f, 0.0f, sum, 12.0f);
        }
    }

    const float4 sum = EwWorkgroupSumFloat4(local, gtid.x);

    if (gtid.x == 0u)
    {
        EwPartialF4Out[gid.x] = sum;
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void WindsZonalWeightFinishCS(uint3 gtid : SV_GroupThreadID)
{
    float4 acc = float4(0.0f, 0.0f, 0.0f, 0.0f);

    for (uint idx = gtid.x; idx < EwUniforms.PartialCount; idx += 256u)
    {
        acc += EwPartialF4In[idx];
    }

    const float4 sum = EwWorkgroupSumFloat4(acc, gtid.x);

    if (gtid.x == 0u)
    {
        float zonalWeight = 1.0f;

        if (sum.y > 0.0f && sum.w > 0.0f)
        {
            const float eqMinusPole = (sum.x / sum.y) - (sum.z / sum.w);
            const float t = clamp((eqMinusPole + 12.0f) / 16.0f, 0.0f, 1.0f);
            const float smooth = t * t * (3.0f - 2.0f * t);
            zonalWeight = 0.15f + 0.85f * smooth;
        }

        EwWindScalarsRW[0].x = zonalWeight;
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void WindsGlobalPartialCS(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    const uint i = tid.x;
    const uint n = EwUniforms.CellCount;
    const uint mBase = EwUniforms.MonthIndex * n;
    float tVal = 0.0f;

    if (i < n)
    {
        tVal = EwTempSlMonthlyIn[mBase + i];
    }

    const float sum = SolverWorkgroupSumFloat(tVal, gtid.x);

    if (gtid.x == 0u)
    {
        EwPartialF4Out[gid.x] = float4(sum, 0.0f, 0.0f, 0.0f);
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void WindsGlobalFinishCS(uint3 gtid : SV_GroupThreadID)
{
    float acc = 0.0f;

    for (uint idx = gtid.x; idx < EwUniforms.PartialCount; idx += 256u)
    {
        acc += EwPartialF4In[idx].x;
    }

    const float sum = SolverWorkgroupSumFloat(acc, gtid.x);

    if (gtid.x == 0u)
    {
        const float meanT = (EwUniforms.CellCount > 0u) ? (sum / float(EwUniforms.CellCount)) : 0.0f;
        EwWindScalarsRW[0].y = meanT;
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void WindsRingMeanCS(uint3 tid : SV_DispatchThreadID)
{
    const uint r = tid.x;

    if (r >= EwUniforms.RingCount)
    {
        return;
    }

    const uint begin = EwRingStartIn[r];
    const uint end = EwRingStartIn[r + 1u];
    const uint mBase = EwUniforms.MonthIndex * EwUniforms.CellCount;
    float sum = 0.0f;

    for (uint e = begin; e < end; ++e)
    {
        sum += EwTempSlMonthlyIn[mBase + EwRingCellsIn[e]];
    }

    EwRingMeanTOut[r] = sum / max(float(end - begin), 1.0f);
}

// 1 workgroup of 64 threads per longitude bin (72 workgroups): zero atomics, exact softmax MSE latitude.
[shader("compute")]
[numthreads(64, 1, 1)]
void WindsRawItczCS(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    const uint b = gid.x;

    if (b >= k_EwLonBins)
    {
        return;
    }

    const uint lane = gtid.x;
    const uint begin = EwLonBinStartIn[b];
    const uint end = EwLonBinStartIn[b + 1u];
    const uint mBase = EwUniforms.MonthIndex * EwUniforms.CellCount;
    float localMax = -1.0e30f;

    for (uint e = begin + lane; e < end; e += k_ItczThreads)
    {
        const uint cell = EwLonBinCellsIn[e];
        const float tSl = EwTempSlMonthlyIn[mBase + cell];
        const float qSat = EwSaturationSpecificHumidity(tSl, k_EwEarthPressurePa);
        const float mse = k_EwCpAir * (tSl + k_EwKelvinOffset) + k_EwLv * EwUniforms.RelHumidity * qSat;
        localMax = max(localMax, mse);
    }

    gs_ItczMax[lane] = localMax;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint stride = k_ItczThreads >> 1u; stride > 0u; stride >>= 1u)
    {
        if (lane < stride)
        {
            gs_ItczMax[lane] = max(gs_ItczMax[lane], gs_ItczMax[lane + stride]);
        }

        GroupMemoryBarrierWithGroupSync();
    }

    const float maxMse = gs_ItczMax[0];
    float localNum = 0.0f;
    float localDen = 0.0f;

    for (uint e = begin + lane; e < end; e += k_ItczThreads)
    {
        const uint cell = EwLonBinCellsIn[e];
        const float tSl = EwTempSlMonthlyIn[mBase + cell];
        const float qSat = EwSaturationSpecificHumidity(tSl, k_EwEarthPressurePa);
        const float mse = k_EwCpAir * (tSl + k_EwKelvinOffset) + k_EwLv * EwUniforms.RelHumidity * qSat;
        const float delta = (mse - maxMse) / k_EwMseSoftScale;

        if (delta < -30.0f)
        {
            continue;
        }

        const float w = exp(delta);
        localNum += w * EwCellLonFracLatIn[cell].y;
        localDen += w;
    }

    gs_ItczNum[lane] = localNum;
    gs_ItczDen[lane] = localDen;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint stride = k_ItczThreads >> 1u; stride > 0u; stride >>= 1u)
    {
        if (lane < stride)
        {
            gs_ItczNum[lane] += gs_ItczNum[lane + stride];
            gs_ItczDen[lane] += gs_ItczDen[lane + stride];
        }

        GroupMemoryBarrierWithGroupSync();
    }

    if (lane == 0u)
    {
        EwRawItczOut[b] = (gs_ItczDen[0] > 0.0f) ? (gs_ItczNum[0] / gs_ItczDen[0]) : 0.0f;
    }
}

[shader("compute")]
[numthreads(72, 1, 1)]
void WindsSmoothItczCS(uint3 tid : SV_DispatchThreadID)
{
    const uint b = tid.x;

    if (b >= k_EwLonBins)
    {
        return;
    }

    const float sigma = max(EwUniforms.ItczSigmaBins, 1.0f);
    const int radius = EwUniforms.ItczRadius;
    float wSum = 0.0f;
    float vSum = 0.0f;

    for (int d = -radius; d <= radius; ++d)
    {
        const float off = float(d) / sigma;
        const float w = exp(-0.5f * off * off);
        const uint idx = uint((int(b) + d + int(k_EwLonBins)) % int(k_EwLonBins));
        wSum += w;
        vSum += w * EwRawItczIn[idx];
    }

    const float smoothRaw = vSum / max(wSum, 1e-12f);
    const float limitDeg = max(EwUniforms.HadleyWidthDeg, 1.0f);
    const float ratio = smoothRaw / limitDeg;
    const float r2 = ratio * ratio;
    EwSmoothItczOut[b] = smoothRaw / pow(1.0f + r2 * r2, 0.25f);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void WindsPressureCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= EwUniforms.CellCount)
    {
        return;
    }

    const uint mBase = EwUniforms.MonthIndex * EwUniforms.CellCount;
    const float2 lonLat = EwCellLonFracLatIn[i];
    const float itczDeg = EwInterpolateItczDeg(lonLat.x);
    const float absSin = abs(EwCellDirSinLatIn[i].w);
    const float pT = clamp((absSin - 0.80f) / 0.18f, 0.0f, 1.0f);
    const float polarTaper = 1.0f - (pT * pT * (3.0f - 2.0f * pT));
    const float itczEff = itczDeg * polarTaper;

    const float zonalWeight = EwWindScalarsIn[0].x;
    const float globalMeanT = EwWindScalarsIn[0].y;
    const float globalBlend = (1.0f - zonalWeight) * k_EwHighObliqGlobalThermalWeight;
    const float ringMean = EwRingMeanTIn[EwCellRingIdxIn[i]];
    const float tVal = EwTempSlMonthlyIn[mBase + i];
    const float tAnomRing = clamp(tVal - ringMean, -25.0f, 25.0f);
    const float tAnomGlobal = clamp(tVal - globalMeanT, -35.0f, 35.0f);
    const float tAnom = (1.0f - globalBlend) * tAnomRing + globalBlend * tAnomGlobal;
    const float pThermal = -k_EwThermalLowPaPerK * tAnom;

    float pZonal = 0.0f;

    if ((EwUniforms.Flags & k_EwFlagTidalLock) == 0u)
    {
        pZonal = zonalWeight * EwZonalPressureTemplate(lonLat.y - itczEff, EwUniforms.HadleyWidthDeg, EwUniforms.BandCount);
    }

    EwItczMonthlyOut[mBase + i] = itczDeg;
    EwPressureOut[i] = pZonal + pThermal;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void WindsGeostrophicCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= EwUniforms.CellCount)
    {
        return;
    }

    const float2 wind = EwComputeGeostrophicWind(i);
    const uint mIdx = EwUniforms.MonthIndex * EwUniforms.CellCount + i;
    MonthlyWindEastOut[mIdx] = wind.x;
    MonthlyWindNorthOut[mIdx] = wind.y;

    const float2 contrib = wind * (1.0f / 12.0f);

    if (EwUniforms.MonthIndex == 0u)
    {
        EwAnnualWindRW[i] = contrib;
    }
    else
    {
        EwAnnualWindRW[i] += contrib;
    }
}
