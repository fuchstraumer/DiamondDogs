implementing ClimateSphere;

// =============================================================================
// GPU Atmosphere Winds (high-obliquity polar taper + T_eq - T_pole blend)
// =============================================================================
// Fragment included by ClimateSphere.slang after ClimateOceanEbm.slang.
// Zero shaderFloat64, zero float atomics (100% WebGPU-safe).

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
        EwPartialF2Out[gid.x] = float2(sum, 0.0f);
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void WindsGlobalFinishCS(uint3 gtid : SV_GroupThreadID)
{
    const float2 sum = SolverFinishSumDf(EwPartialF2In, EwUniforms.PartialCount, gtid.x);

    if (gtid.x == 0u)
    {
        const float meanT = (EwUniforms.CellCount > 0u) ? (sum.x / float(EwUniforms.CellCount)) : 0.0f;
        const float4 cur = EwWindScalarsIn[0];
        EwWindScalarsOut[0] = float4(cur.x, meanT, cur.z, 0.0f);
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

// 1 workgroup per longitude bin (72 workgroups): zero atomics, exact softmax MSE latitude.
[shader("compute")]
[numthreads(1, 1, 1)]
void WindsRawItczCS(uint3 gid : SV_GroupID)
{
    const uint b = gid.x;

    if (b >= k_EwLonBins)
    {
        return;
    }

    const uint begin = EwLonBinStartIn[b];
    const uint end = EwLonBinStartIn[b + 1u];
    const uint mBase = EwUniforms.MonthIndex * EwUniforms.CellCount;
    float maxMse = -1.0e30f;

    for (uint e = begin; e < end; ++e)
    {
        const uint cell = EwLonBinCellsIn[e];
        const float tSl = EwTempSlMonthlyIn[mBase + cell];
        const float qSat = EwSaturationSpecificHumidity(tSl, k_EwEarthPressurePa);
        const float mse = k_EwCpAir * (tSl + k_EwKelvinOffset) + k_EwLv * EwUniforms.RelHumidity * qSat;
        maxMse = max(maxMse, mse);
    }

    float latNum = 0.0f;
    float latDen = 0.0f;

    for (uint e = begin; e < end; ++e)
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
        latNum += w * EwCellLonFracLatIn[cell].y;
        latDen += w;
    }

    EwRawItczOut[b] = (latDen > 0.0f) ? (latNum / latDen) : 0.0f;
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

    const uint mIdx = EwUniforms.MonthIndex * EwUniforms.CellCount + i;
    MonthlyWindEastOut[mIdx] = ue;
    MonthlyWindNorthOut[mIdx] = un;
    EwAnnualWindRW[i] += float2(ue / 12.0f, un / 12.0f);
}
