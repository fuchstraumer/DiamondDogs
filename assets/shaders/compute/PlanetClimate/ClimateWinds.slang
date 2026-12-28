implementing ClimateSphere;

// =============================================================================
// GPU Atmosphere Winds (Phase 1: Supercritical Hadley + Conservative Momentum)
// =============================================================================
// Fragment included by ClimateSphere.slang after ClimateOceanEbm.slang.
// Zero shaderFloat64, zero float atomics (100% WebGPU-safe).

internal static const uint k_ItczThreads = 64u;
internal static const uint k_MaxZonalRings = 1024u;

groupshared float gs_ItczMax[k_ItczThreads];
groupshared float gs_ItczNum[k_ItczThreads];
groupshared float gs_ItczDen[k_ItczThreads];
groupshared float gs_WindMaxWave[64];

internal float EwWorkgroupMaxFloat(float value, uint gtid)
{
    const float waveMax = WaveActiveMax(value);
    const uint waveLane = WaveGetLaneIndex();
    const uint waveSize = WaveGetLaneCount();
    const uint waveIdx = gtid / waveSize;
    const uint waveCount = (256u + waveSize - 1u) / waveSize;

    if (waveLane == 0u)
    {
        gs_WindMaxWave[waveIdx] = waveMax;
    }

    GroupMemoryBarrierWithGroupSync();

    if (gtid == 0u)
    {
        float best = -1.0e30f;

        for (uint w = 0u; w < waveCount; ++w)
        {
            best = max(best, gs_WindMaxWave[w]);
        }

        return best;
    }

    return -1.0e30f;
}

// 4 ring scratch arrays (16 KB total, WebGPU-safe up to o8 = 1023 rings).
groupshared float gs_RingTheta[k_MaxZonalRings];
groupshared float gs_RingTempK[k_MaxZonalRings];
groupshared float gs_RingWorkA[k_MaxZonalRings + 1u];
groupshared float gs_RingWorkB[k_MaxZonalRings + 1u];

internal float EwSmoothStep(float edge0, float edge1, float x)
{
    const float denom = edge1 - edge0;

    if (abs(denom) <= 1.0e-12f)
    {
        return (x >= edge1) ? 1.0f : 0.0f;
    }

    const float t = clamp((x - edge0) / denom, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

internal float EwSolveHeldHouEq17SinLat(float rt)
{
    if (rt <= 1.0e-9f)
    {
        return 0.0f;
    }

    float lo = 1.0e-5f;
    float hi = 0.99999f;

    for (int iter = 0; iter < 28; ++iter)
    {
        const float mid = 0.5f * (lo + hi);
        const float m2 = mid * mid;
        const float m3 = m2 * mid;
        const float m5 = m3 * m2;
        const float val = ((4.0f * rt - 1.0f) * m3) / 3.0f
            - m5 / (1.0f - m2)
            - mid
            + 0.5f * log((1.0f + mid) / (1.0f - mid));

        if (val > 0.0f)
        {
            lo = mid;
        }
        else
        {
            hi = mid;
        }
    }

    return 0.5f * (lo + hi);
}

internal float EwComputeCarnotWindBoundMS(float max_temp_c)
{
    const float tEq = max(EwUniforms.ReferenceTempK, 120.0f);
    const float tDayside = max(max_temp_c + k_EwKelvinOffset, tEq + 1.0f);
    const float tEq2 = tEq * tEq;
    const float tEq4 = tEq2 * tEq2;
    const float emFactor = 1.0f - exp(-k_EwNominalTauLw);
    const float num = (tDayside - tEq) * emFactor * (2.0f * EwUniforms.GasConstantRd * k_EwStefanBoltzmann * tEq4);
    const float den = max(k_EwDragCoeff * EwUniforms.SurfacePressurePa, 1.0e-6f);
    const float val = pow(max(num / den, 0.0f), 1.0f / 3.0f);
    return clamp(val, 2.0f, k_EwMaxWindSpeedMS);
}

internal float2 EwInvertStressToWind(float2 tau, float rho_cd)
{
    const float tauMag = sqrt(tau.x * tau.x + tau.y * tau.y);

    if (tauMag <= 1.0e-12f || rho_cd <= 1.0e-12f)
    {
        return float2(0.0f, 0.0f);
    }

    const float invScale = 1.0f / sqrt(rho_cd * tauMag);
    return tau * invScale;
}

internal float EwMatsunoGillAlpha(uint flags)
{
    return EwIsConnectedOcean(flags) ? EwUniforms.MgAlphaOcean : EwUniforms.MgAlphaLand;
}

internal float EwMatsunoGillKIso(uint cell)
{
    const float alpha = EwMatsunoGillAlpha(EnergyWinds.CellMaskFlags[cell]);
    const float f = 2.0f * EwUniforms.RotationRateRadS * EnergyWinds.CellDirSinLat[cell].w;
    return EwUniforms.MgC2TauRad * (alpha / (alpha * alpha + f * f));
}

internal float EwMatsunoGillDRot(uint cell)
{
    const float alpha = EwMatsunoGillAlpha(EnergyWinds.CellMaskFlags[cell]);
    const float f = 2.0f * EwUniforms.RotationRateRadS * EnergyWinds.CellDirSinLat[cell].w;
    return f / (alpha * alpha + f * f);
}

internal float2 EwMatsunoGillBetaDisp(uint cell)
{
    const float d0 = EwMatsunoGillDRot(cell);
    const uint4 nbrs = EnergyWinds.EdgeNbr[cell];
    float a00 = 0.0f;
    float a01 = 0.0f;
    float a11 = 0.0f;
    float b0 = 0.0f;
    float b1 = 0.0f;

    [unroll]
    for (uint e = 0u; e < 4u; ++e)
    {
        const uint nb = nbrs[e];
        const float3 chord = EnergyWinds.CellDirSinLat[nb].xyz - EnergyWinds.CellDirSinLat[cell].xyz;
        const float dx = dot(chord, EnergyWinds.CellBasisEast[cell].xyz) * EwUniforms.RadiusM;
        const float dy = dot(chord, EnergyWinds.CellBasisNorth[cell].xyz) * EwUniforms.RadiusM;
        const float dd = EwMatsunoGillDRot(nb) - d0;
        const float w = 1.0f / max(dx * dx + dy * dy, 1.0f);
        a00 += w * dx * dx;
        a01 += w * dx * dy;
        a11 += w * dy * dy;
        b0 += w * dx * dd;
        b1 += w * dy * dd;
    }

    const float det = a00 * a11 - a01 * a01;

    if (det <= 1.0e-18f)
    {
        return float2(0.0f, 0.0f);
    }

    const float gradEast = (a11 * b0 - a01 * b1) / det;
    const float gradNorth = (-a01 * b0 + a00 * b1) / det;
    return float2(EwUniforms.MgC2TauRad * gradNorth, -EwUniforms.MgC2TauRad * gradEast);
}

internal float2 EwRecoverMatsunoGillAnomWind(uint i, float max_speed)
{
    const float2 p0D = ScalarBicg.OuterXIn[i];
    const float phi0 = p0D.x + p0D.y;
    const uint4 nbrs = EnergyWinds.EdgeNbr[i];
    float a00 = 0.0f;
    float a01 = 0.0f;
    float a11 = 0.0f;
    float b0 = 0.0f;
    float b1 = 0.0f;

    [unroll]
    for (uint e = 0u; e < 4u; ++e)
    {
        const uint nb = nbrs[e];
        const float3 chord = EnergyWinds.CellDirSinLat[nb].xyz - EnergyWinds.CellDirSinLat[i].xyz;
        const float dx = dot(chord, EnergyWinds.CellBasisEast[i].xyz) * EwUniforms.RadiusM;
        const float dy = dot(chord, EnergyWinds.CellBasisNorth[i].xyz) * EwUniforms.RadiusM;
        const float2 pNbD = ScalarBicg.OuterXIn[nb];
        const float dPhi = (pNbD.x + pNbD.y) - phi0;
        const float w = 1.0f / max(dx * dx + dy * dy, 1.0f);
        a00 += w * dx * dx;
        a01 += w * dx * dy;
        a11 += w * dy * dy;
        b0 += w * dx * dPhi;
        b1 += w * dy * dPhi;
    }

    const float det = a00 * a11 - a01 * a01;
    float gx = 0.0f;
    float gy = 0.0f;

    if (det > 1.0e-18f)
    {
        gx = (a11 * b0 - a01 * b1) / det;
        gy = (-a01 * b0 + a00 * b1) / det;
    }

    const float coriolis = 2.0f * EwUniforms.RotationRateRadS * EnergyWinds.CellDirSinLat[i].w;
    const float alpha = EwMatsunoGillAlpha(EnergyWinds.CellMaskFlags[i]);
    const float denom = alpha * alpha + coriolis * coriolis;
    float ue = (alpha * gx + coriolis * gy) / denom;
    float un = (-coriolis * gx + alpha * gy) / denom;
    const float speed = sqrt(ue * ue + un * un);

    if (speed > max_speed && speed > 1.0e-12f)
    {
        const float scale = max_speed / speed;
        ue *= scale;
        un *= scale;
    }

    return float2(ue, un);
}

// =============================================================================
// 1. Analytic obliquity-dependent initial ring temperature for A2 pass
// =============================================================================
[shader("compute")]
[numthreads(64, 1, 1)]
void WindsInitRingTempCS(uint3 tid : SV_DispatchThreadID)
{
    const uint r = tid.x;

    if (r >= EwUniforms.RingCount)
    {
        return;
    }

    const float cosEps = cos(EwUniforms.ObliquityDeg * k_EwDegToRad);
    const float p2Obliq = 0.5f * (3.0f * cosEps * cosEps - 1.0f);
    const float deltaT = 0.14f * EwUniforms.ReferenceTempK * p2Obliq;
    const float sinLat = Winds.RingSinLat[r];
    const float p2Lat = 0.5f * (3.0f * sinLat * sinLat - 1.0f);

    Winds.RingMeanTOut[r] = (EwUniforms.ReferenceTempK - k_EwKelvinOffset) - deltaT * p2Lat;
}

// =============================================================================
// 2. Supercritical Hadley + conservative finite-volume zonal momentum (R <= 1023)
// =============================================================================
[shader("compute")]
[numthreads(1, 1, 1)]
void WindsZonalMomentumCS(uint3 tid : SV_DispatchThreadID)
{
    const uint ringCount = EwUniforms.RingCount;

    if (ringCount < 3u || ringCount > k_MaxZonalRings)
    {
        return;
    }

    if ((EwUniforms.Flags & k_EwFlagTidalLock) != 0u)
    {
        for (uint r = 0u; r < ringCount; ++r)
        {
            Winds.RingZonalTauVOut[r] = float2(0.0f, 0.0f);
        }

        Winds.ScalarsRW[0].x = EwUniforms.HadleyWidthDeg;
        Winds.ScalarsRW[1] = float4(0.12f, 0.0f, 0.0f, 0.0f);
        return;
    }

    float weightedTempSum = 0.0f;
    float minTempK = 1.0e30f;
    float maxTempK = -1.0e30f;
    float maxMse = -1.0e30f;

    for (uint r = 0u; r < ringCount; ++r)
    {
        const float sLat = clamp(Winds.RingSinLat[r], -1.0f, 1.0f);
        const float thetaR = asin(sLat);
        const float tC = Winds.RingMeanTIn[r];
        const float tK = max(tC + k_EwKelvinOffset, 100.0f);
        const float countF = float(Winds.RingStart[r + 1u] - Winds.RingStart[r]);

        gs_RingTheta[r] = thetaR;
        gs_RingTempK[r] = tK;
        weightedTempSum += countF * tK;
        minTempK = min(minTempK, tK);
        maxTempK = max(maxTempK, tK);

        const float qSat = EwSaturationSpecificHumidity(tC, EwUniforms.SurfacePressurePa, EwUniforms.WaterAirMolarRatio);
        const float mseR = EwUniforms.SpecificHeatCp * tK + k_EwLv * EwUniforms.RelHumidity * qSat;
        gs_RingWorkB[r] = mseR;
        maxMse = max(maxMse, mseR);
    }

    const float totalCells = max(float(EwUniforms.CellCount), 1.0f);
    const float tMeanK = max(weightedTempSum / totalCells, 120.0f);
    const float deltaH = clamp((maxTempK - minTempK) / tMeanK, 0.02f, 0.60f);
    const float dryLapseKPerM = EwUniforms.DryLapseRateKPerKm * 1.0e-3f;
    const float moistLapseKPerM = EwUniforms.LapseRateKPerKm * 1.0e-3f;
    const float deltaV = clamp(((dryLapseKPerM - moistLapseKPerM) * EwUniforms.ScaleHeightM) / tMeanK, 0.04f, 0.35f);

    float mseLatNum = 0.0f;
    float mseLatDen = 0.0f;

    for (uint r = 0u; r < ringCount; ++r)
    {
        const float delta = (gs_RingWorkB[r] - maxMse) / k_EwMseSoftScale;

        if (delta < -30.0f)
        {
            continue;
        }

        const float countF = float(Winds.RingStart[r + 1u] - Winds.RingStart[r]);
        const float w = countF * exp(delta);
        mseLatNum += w * gs_RingTheta[r];
        mseLatDen += w;
    }

    const float phiMse = (mseLatDen > 0.0f) ? (mseLatNum / mseLatDen) : 0.0f;

    // dT/dtheta -> gs_RingWorkA, gPhi -> gs_RingWorkB.
    for (uint r = 0u; r < ringCount; ++r)
    {
        float dTdT = 0.0f;

        if (r == 0u)
        {
            dTdT = (gs_RingTempK[0] - gs_RingTempK[1]) / max(gs_RingTheta[0] - gs_RingTheta[1], 1.0e-6f);
        }
        else if (r + 1u == ringCount)
        {
            dTdT = (gs_RingTempK[r - 1u] - gs_RingTempK[r]) / max(gs_RingTheta[r - 1u] - gs_RingTheta[r], 1.0e-6f);
        }
        else
        {
            dTdT = (gs_RingTempK[r - 1u] - gs_RingTempK[r + 1u])
                / max(gs_RingTheta[r - 1u] - gs_RingTheta[r + 1u], 1.0e-6f);
        }

        gs_RingWorkA[r] = dTdT;
        const float sLat = clamp(Winds.RingSinLat[r], -1.0f, 1.0f);
        const float cLat = sqrt(max(1.0f - sLat * sLat, 0.0f));
        const float c3 = cLat * cLat * cLat;
        const float safeSin = (sLat >= 0.0f) ? max(sLat, 0.08f) : min(sLat, -0.08f);
        gs_RingWorkB[r] = (c3 / safeSin) * dTdT;
    }

    const float omega = max(abs(EwUniforms.RotationRateRadS), 1.0e-12f);
    const float omegaA = omega * max(EwUniforms.RadiusM, 1.0e3f);
    const float hTrop = k_EwTropopauseScaleFactor * EwUniforms.ScaleHeightM;
    const float gH = EwUniforms.GravityMS2 * hTrop;
    const float rt = (gH * deltaH) / (omegaA * omegaA);
    const float yH = EwSolveHeldHouEq17SinLat(rt);
    const float thetaH = asin(clamp(yH, 0.0f, 1.0f));
    const float thetaBc = pow((gH * deltaV) / (omegaA * omegaA), 0.25f);
    const float phiSym = min(min(thetaH, thetaBc), k_EwHalfPi);

    const float cScale = 0.25f * omegaA * omegaA + 1.0f;
    float superWidthRad = 0.0f;

    for (uint r = 1u; r + 1u < ringCount; ++r)
    {
        const float sLat = clamp(Winds.RingSinLat[r], -1.0f, 1.0f);

        if (abs(sLat) <= 0.08f)
        {
            continue;
        }

        const float cLat = sqrt(max(1.0f - sLat * sLat, 0.0f));
        const float c3 = cLat * cLat * cLat;
        const float northEdge = 0.5f * (gs_RingTheta[r - 1u] + gs_RingTheta[r]);
        const float southEdge = 0.5f * (gs_RingTheta[r] + gs_RingTheta[r + 1u]);
        const float dthetaR = max(northEdge - southEdge, 1.0e-6f);
        const float dgDtheta = (gs_RingWorkB[r - 1u] - gs_RingWorkB[r + 1u])
            / max(gs_RingTheta[r - 1u] - gs_RingTheta[r + 1u], 1.0e-6f);
        const float cPh92 = 4.0f * omegaA * omegaA * c3 * sLat + (gH / tMeanK) * dgDtheta;
        superWidthRad += 0.5f * EwSmoothStep(0.0f, 1.0f, -cPh92 / cScale) * dthetaR;
    }

    const float phiCap = max(min(phiSym, 1.01f), min(phiSym * 0.85f, 1.45f));
    const float ascentRatio = phiMse / max(phiCap, 0.05f);
    const float r2 = ascentRatio * ascentRatio;
    const float phiA = phiMse / pow(1.0f + r2 * r2, 0.25f);
    const float phiSuper = min(superWidthRad, k_EwHalfPi);
    const float phiBase = max(phiSym, 0.5f * (phiSym + min(phiSuper, phiSym * 1.35f)));
    const float phiH = min(phiBase + 0.35f * abs(phiA), k_EwHalfPi);

    Winds.ScalarsRW[0].x = phiH * k_EwRadToDeg;

    const float cDeform = sqrt(max(gH * deltaV, 1.0f));
    const float lDeformMid = cDeform / (k_EwSqrt2 * omega);
    const float aOverLd = EwUniforms.RadiusM / max(lDeformMid, 1.0e3f);
    const float nJets = clamp(1.0f + 0.30f * max(aOverLd - 7.0f, 0.0f), 1.0f, 5.0f);
    const float jetBlend = EwSmoothStep(1.05f, 1.60f, nJets);
    const float thetaE = clamp(1.8f * lDeformMid / max(EwUniforms.RadiusM, 1.0e3f), 0.14f, 0.65f);

    // Replace gs_RingWorkA with stir[r] and compute Hadley T_ascent / T_edge.
    const float eddyMixLenM = min(thetaE, 0.30f) * EwUniforms.RadiusM;
    const float uEddyCap = min(18.0f, 0.06f * omegaA);
    float tAscentSum = 0.0f;
    float tAscentW = 0.0f;
    float tEdgeSum = 0.0f;
    float tEdgeW = 0.0f;

    for (uint r = 0u; r < ringCount; ++r)
    {
        const float dTdT = gs_RingWorkA[r];
        const float sLat = clamp(Winds.RingSinLat[r], -1.0f, 1.0f);
        const float cLat = sqrt(max(1.0f - sLat * sLat, 0.0f));
        const float thetaR = gs_RingTheta[r];
        const float sigmaEady = (EwUniforms.EadyThermalWindCoeff / max(EwUniforms.RadiusM, 1.0e3f)) * abs(dTdT);
        const float uEddy = min(sigmaEady * eddyMixLenM, uEddyCap);
        const float distFromAscent = abs(thetaR - phiA);
        const float bcOnset = EwSmoothStep(0.35f * phiH, 0.95f * phiH, distFromAscent);
        const float coriolisFactor = EwSmoothStep(0.0f, 0.35f, abs(sLat));
        const float jetSpan = max(k_EwHalfPi - 0.5f * phiH, 0.2f);
        const float jetPhase = k_EwPi * nJets * max(abs(thetaR) - 0.5f * phiH, 0.0f) / jetSpan;
        const float cosJet = cos(jetPhase);
        const float jetMod = (1.0f - jetBlend) + jetBlend * (0.35f + 0.65f * cosJet * cosJet);
        const float tauEddyScale = EwUniforms.RhoAirKgM3 * k_EwDragCoeff * uEddy * uEddy;

        gs_RingWorkA[r] = tauEddyScale * bcOnset * coriolisFactor * jetMod * cLat;

        const float wA = exp(-0.5f * (distFromAscent / 0.18f) * (distFromAscent / 0.18f));
        const float dEdge = (distFromAscent - phiH) / 0.22f;
        const float wE = exp(-0.5f * dEdge * dEdge);
        tAscentSum += wA * gs_RingTempK[r];
        tAscentW += wA;
        tEdgeSum += wE * gs_RingTempK[r];
        tEdgeW += wE;
    }

    // Forward pass eNorth -> gs_RingWorkB[0..ringCount], backward pass eSouth -> gs_RingTempK[0..ringCount-1].
    gs_RingWorkB[0] = 0.0f;

    for (uint r = 0u; r < ringCount; ++r)
    {
        const float northEdge = (r == 0u) ? k_EwHalfPi : 0.5f * (gs_RingTheta[r - 1u] + gs_RingTheta[r]);
        const float southEdge = (r + 1u == ringCount) ? -k_EwHalfPi : 0.5f * (gs_RingTheta[r] + gs_RingTheta[r + 1u]);
        const float dthetaR = max(northEdge - southEdge, 1.0e-6f);
        const float decay = exp(-dthetaR / thetaE);
        gs_RingWorkB[r + 1u] = gs_RingWorkB[r] * decay + gs_RingWorkA[r] * (1.0f - decay);
    }

    float eSouthNext = 0.0f;

    for (int rI = int(ringCount) - 1; rI >= 0; --rI)
    {
        const uint r = uint(rI);
        const float northEdge = (r == 0u) ? k_EwHalfPi : 0.5f * (gs_RingTheta[r - 1u] + gs_RingTheta[r]);
        const float southEdge = (r + 1u == ringCount) ? -k_EwHalfPi : 0.5f * (gs_RingTheta[r] + gs_RingTheta[r + 1u]);
        const float dthetaR = max(northEdge - southEdge, 1.0e-6f);
        const float decay = exp(-dthetaR / thetaE);
        const float eSouthCur = eSouthNext * decay + gs_RingWorkA[r] * (1.0f - decay);
        gs_RingTempK[r] = eSouthCur;
        eSouthNext = eSouthCur;
    }

    const float tAscent = (tAscentW > 0.0f) ? (tAscentSum / tAscentW) : tMeanK;
    const float tEdge = (tEdgeW > 0.0f) ? (tEdgeSum / tEdgeW) : tMeanK;
    const float directFactor = 0.20f + 0.80f * EwSmoothStep(-5.0f, 15.0f, tAscent - tEdge);
    const float windScale = clamp(EwUniforms.HadleyWindScale, 0.1f, 3.0f);
    const float uMmcCap = min(7.5f, 0.03f * omegaA);
    const float uMmc = min((0.18f * rt * omegaA) / max(sin(phiH), 0.25f), uMmcCap) * directFactor * windScale;
    const float mmcAmp = EwUniforms.RhoAirKgM3 * k_EwDragCoeff * uMmc * uMmc * min(max(phiH, 0.15f), 0.70f);

    // M_tot[f] -> gs_RingWorkA[0..ringCount], with exact M_tot[0] = M_tot[ringCount] = 0.
    gs_RingWorkA[0] = 0.0f;
    gs_RingWorkA[ringCount] = 0.0f;

    for (uint f = 1u; f < ringCount; ++f)
    {
        const float thetaF = 0.5f * (gs_RingTheta[f - 1u] + gs_RingTheta[f]);
        const float cosF = cos(thetaF);
        const float cos2 = cosF * cosF;
        const float mEddyPhys = 0.38f * cos2 * (gs_RingWorkB[f] - gs_RingTempK[f]);
        const float s = (thetaF - phiA) / max(phiH, 0.12f);
        const float oneMinusS2 = (abs(s) < 1.0f) ? (1.0f - s * s) : 0.0f;
        const float hBump = (abs(s) < 1.0f) ? (s * oneMinusS2 * oneMinusS2) : 0.0f;
        const float mMmcPhys = (cos2 * cosF) * mmcAmp * hBump;
        gs_RingWorkA[f] = 0.5f * totalCells * (mEddyPhys + mMmcPhys);
    }

    const float vAmp = 0.80f * max(uMmc, 1.0f * windScale);
    const float safePhiH = max(phiH, 0.12f);
    Winds.ScalarsRW[1] = float4(safePhiH, phiA, vAmp, 0.0f);

    for (uint r = 0u; r < ringCount; ++r)
    {
        const float sLat = clamp(Winds.RingSinLat[r], -1.0f, 1.0f);
        const float cLat = sqrt(max(1.0f - sLat * sLat, 0.0f));
        const float countF = float(Winds.RingStart[r + 1u] - Winds.RingStart[r]);
        const float denom = max(countF * cLat, 1.0e-6f);
        const float tauZonal = (gs_RingWorkA[r + 1u] - gs_RingWorkA[r]) / denom;

        const float rel = gs_RingTheta[r] - phiA;
        const float absRel = abs(rel);
        float vVal = 0.0f;

        if (absRel < safePhiH)
        {
            vVal = -vAmp * sin((k_EwPi * rel) / safePhiH) * cLat;
        }
        else if (absRel < 2.0f * safePhiH)
        {
            const float signRel = (rel >= 0.0f) ? 1.0f : -1.0f;
            vVal = 0.35f * vAmp * sin((k_EwPi * (absRel - safePhiH)) / safePhiH) * signRel * cLat;
        }

        Winds.RingZonalTauVOut[r] = float2(tauZonal, vVal);
    }
}

// =============================================================================
// 3. Initial A2 wind & surface stress application + ring-mean for EwHeatWind
// =============================================================================
[shader("compute")]
[numthreads(256, 1, 1)]
void WindsInitApplyCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= EwUniforms.CellCount)
    {
        return;
    }

    if ((EwUniforms.Flags & k_EwFlagTidalLock) != 0u)
    {
        Winds.AnnualWindRW[i] = float2(0.0f, 0.0f);
        Winds.AnnualSurfaceTauRW[i] = float2(0.0f, 0.0f);
        return;
    }

    const uint r = EnergyWinds.CellRingIdx[i];
    const float2 tauV = Winds.RingZonalTauVIn[r];
    const float tauX = tauV.x;
    const float vZon = tauV.y;
    const bool isOcean = EwIsConnectedOcean(EnergyWinds.CellMaskFlags[i]);
    const float cd = isOcean ? k_EwDragCoeff : k_EwDragLand;
    const float rhoCd = EwUniforms.RhoAirKgM3 * cd;
    const float uGuess = ((tauX >= 0.0f) ? 1.0f : -1.0f) * sqrt(abs(tauX) / max(rhoCd, 1.0e-12f));
    const float vScaled = vZon * sqrt(k_EwDragCoeff / cd);
    const float tauY = rhoCd * sqrt(uGuess * uGuess + vScaled * vScaled) * vScaled;

    Winds.AnnualWindRW[i] = EwInvertStressToWind(float2(tauX, tauY), rhoCd);
    Winds.AnnualSurfaceTauRW[i] = float2(tauX, tauY);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void WindsAnnualRingMeanCS(uint3 tid : SV_DispatchThreadID)
{
    const uint r = tid.x;

    if (r >= EwUniforms.RingCount)
    {
        return;
    }

    const uint begin = Winds.RingStart[r];
    const uint end = Winds.RingStart[r + 1u];
    const float landDragRatioSqrt = sqrt(k_EwDragLand / k_EwDragCoeff);
    float2 sumMean = float2(0.0f, 0.0f);
    float2 sumOceanEq = float2(0.0f, 0.0f);

    for (uint e = begin; e < end; ++e)
    {
        const uint cell = Winds.RingCells[e];
        const float2 w = Winds.AnnualWindIn[cell];
        const float dragW = EwIsConnectedOcean(EnergyWinds.CellMaskFlags[cell]) ? 1.0f : landDragRatioSqrt;
        sumMean += w;
        sumOceanEq += w * dragW;
    }

    const float invCnt = 1.0f / max(float(end - begin), 1.0f);
    Winds.AnnualZonalWindOut[r] = float4(sumMean * invCnt, sumOceanEq * invCnt);
}

internal float EwSampleWindTempSl(uint cell, uint m_base)
{
    return ((EwUniforms.Flags & k_EwFlagBroadcastAnnual) != 0u)
        ? Thermal.T0In[cell]
        : Thermal.TempSlMonthlyIn[m_base + cell];
}

// =============================================================================
// 4. Monthly global mean/max T, ring mean T, ITCZ, thermal pressure, and winds
// =============================================================================
[shader("compute")]
[numthreads(256, 1, 1)]
void WindsGlobalPartialCS(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    const uint i = tid.x;
    const uint n = EwUniforms.CellCount;
    const uint mBase = EwUniforms.MonthIndex * n;
    float tVal = 0.0f;
    float tMax = -1.0e30f;

    if (i < n)
    {
        tVal = EwSampleWindTempSl(i, mBase);
        tMax = tVal;
    }

    const float sum = SolverWorkgroupSumFloat(tVal, gtid.x);
    GroupMemoryBarrierWithGroupSync();
    const float maxV = EwWorkgroupMaxFloat(tMax, gtid.x);

    if (gtid.x == 0u)
    {
        EnergyWinds.PartialF4Out[gid.x] = float4(sum, maxV, 0.0f, 0.0f);
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void WindsGlobalFinishCS(uint3 gtid : SV_GroupThreadID)
{
    float accSum = 0.0f;
    float accMax = -1.0e30f;

    for (uint idx = gtid.x; idx < EwUniforms.PartialCount; idx += 256u)
    {
        const float2 p = EnergyWinds.PartialF4In[idx].xy;
        accSum += p.x;
        accMax = max(accMax, p.y);
    }

    const float sum = SolverWorkgroupSumFloat(accSum, gtid.x);
    GroupMemoryBarrierWithGroupSync();
    const float maxV = EwWorkgroupMaxFloat(accMax, gtid.x);

    if (gtid.x == 0u)
    {
        const float meanT = (EwUniforms.CellCount > 0u) ? (sum / float(EwUniforms.CellCount)) : 0.0f;
        Winds.ScalarsRW[0].y = meanT;
        Winds.ScalarsRW[0].w = maxV;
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

    const uint begin = Winds.RingStart[r];
    const uint end = Winds.RingStart[r + 1u];
    const uint mBase = EwUniforms.MonthIndex * EwUniforms.CellCount;
    float sum = 0.0f;

    for (uint e = begin; e < end; ++e)
    {
        sum += EwSampleWindTempSl(Winds.RingCells[e], mBase);
    }

    Winds.RingMeanTOut[r] = sum / max(float(end - begin), 1.0f);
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
    const uint begin = Winds.LonBinStart[b];
    const uint end = Winds.LonBinStart[b + 1u];
    const uint mBase = EwUniforms.MonthIndex * EwUniforms.CellCount;
    float localMax = -1.0e30f;

    for (uint e = begin + lane; e < end; e += k_ItczThreads)
    {
        const uint cell = Winds.LonBinCells[e];
        const float tSl = EwSampleWindTempSl(cell, mBase);
        const float qSat = EwSaturationSpecificHumidity(tSl, EwUniforms.SurfacePressurePa, EwUniforms.WaterAirMolarRatio);
        const float mse = EwUniforms.SpecificHeatCp * (tSl + k_EwKelvinOffset) + k_EwLv * EwUniforms.RelHumidity * qSat;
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
        const uint cell = Winds.LonBinCells[e];
        const float tSl = EwSampleWindTempSl(cell, mBase);
        const float qSat = EwSaturationSpecificHumidity(tSl, EwUniforms.SurfacePressurePa, EwUniforms.WaterAirMolarRatio);
        const float mse = EwUniforms.SpecificHeatCp * (tSl + k_EwKelvinOffset) + k_EwLv * EwUniforms.RelHumidity * qSat;
        const float delta = (mse - maxMse) / k_EwMseSoftScale;

        if (delta < -30.0f)
        {
            continue;
        }

        const float w = exp(delta);
        localNum += w * Winds.CellLonFracLat[cell].y;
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
        Winds.RawItczOut[b] = (gs_ItczDen[0] > 0.0f) ? (gs_ItczNum[0] / gs_ItczDen[0]) : 0.0f;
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
        vSum += w * Winds.RawItczIn[idx];
    }

    const float smoothRaw = vSum / max(wSum, 1e-12f);
    const float limitDeg = max(EwUniforms.HadleyWidthDeg, 1.0f);
    const float ratio = smoothRaw / limitDeg;
    const float r2 = ratio * ratio;
    Winds.SmoothItczOut[b] = smoothRaw / pow(1.0f + r2 * r2, 0.25f);
}

// =============================================================================
// 5. Collapsed 1-scalar Matsuno-Gill operator assembly (ONCE per planet)
// =============================================================================
[shader("compute")]
[numthreads(256, 1, 1)]
void MatsunoGillAssembleScalarCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= EwUniforms.CellCount)
    {
        return;
    }

    const float kI = EwMatsunoGillKIso(i);
    const uint4 nbr03 = EnergyWinds.LapNbr03[i];
    const uint4 nbr47 = EnergyWinds.LapNbr47[i];
    const float4 g03 = EnergyWinds.LapGeom03[i];
    const float4 g47 = EnergyWinds.LapGeom47[i];
    float4 off03 = float4(0.0f, 0.0f, 0.0f, 0.0f);
    float4 off47 = float4(0.0f, 0.0f, 0.0f, 0.0f);
    float diffSum = 0.0f;

    [unroll]
    for (uint s = 0u; s < 4u; ++s)
    {
        const float kNb = EwMatsunoGillKIso(nbr03[s]);
        const float kEdge = (kI + kNb > 0.0f) ? ((2.0f * kI * kNb) / (kI + kNb)) : 0.0f;
        const float w = kEdge * g03[s];
        off03[s] = -w;
        diffSum += w;
    }

    [unroll]
    for (uint s = 0u; s < 4u; ++s)
    {
        const float kNb = EwMatsunoGillKIso(nbr47[s]);
        const float kEdge = (kI + kNb > 0.0f) ? ((2.0f * kI * kNb) / (kI + kNb)) : 0.0f;
        const float w = kEdge * g47[s];
        off47[s] = -w;
        diffSum += w;
    }

    const float2 betaI = EwMatsunoGillBetaDisp(i);
    const float invArea = 1.0f / EwUniforms.CellAreaM2;
    const uint4 edgeNbr = EnergyWinds.EdgeNbr[i];
    const float4 edgeLen = EnergyWinds.EdgeLenM[i];
    float inflowSum = 0.0f;

    [unroll]
    for (uint e = 0u; e < 4u; ++e)
    {
        const uint nb = edgeNbr[e];
        const float2 betaNb = EwMatsunoGillBetaDisp(nb);
        const float2 vMid = 0.5f * (betaI + betaNb);
        const float3 unit = EwComputeEdgeOutwardUnit(i, nb);
        const float flux = (vMid.x * unit.x + vMid.y * unit.y) * (edgeLen[e] * invArea);

        if (flux >= 0.0f)
        {
            continue;
        }

        bool matched = false;

        [unroll]
        for (uint s = 0u; s < 4u; ++s)
        {
            if (!matched && nbr03[s] == nb)
            {
                off03[s] += flux;
                inflowSum += flux;
                matched = true;
            }
        }

        [unroll]
        for (uint s = 0u; s < 4u; ++s)
        {
            if (!matched && nbr47[s] == nb)
            {
                off47[s] += flux;
                inflowSum += flux;
                matched = true;
            }
        }
    }

    float4 hOff03;
    float4 hOff47;
    ReorderOffToHealpix(i, HealpixOrderFromCellCount(EwUniforms.CellCount), nbr03, nbr47, off03, off47, hOff03, hOff47);

    ScalarLevel.DiagOut[i] = 1.0f + diffSum - inflowSum;
    ScalarLevel.Off03Out[i] = hOff03;
    ScalarLevel.Off47Out[i] = hOff47;
    ScalarLevel.ActiveMaskOut[i] = 1u;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void MatsunoGillRhsCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= EwUniforms.CellCount)
    {
        return;
    }

    const uint n = EwUniforms.CellCount;
    const uint mBase = EwUniforms.MonthIndex * n;
    const float itczDeg = EwInterpolateItczDeg(Winds.CellLonFracLat[i].x);
    const float tVal = EwSampleWindTempSl(i, mBase);
    const bool lockedToStar = (EwUniforms.Flags & k_EwFlagTidalLock) != 0u;
    const float tAnom = lockedToStar
        ? clamp(tVal - Winds.ScalarsIn[0].y, -45.0f, 45.0f)
        : clamp(tVal - Winds.RingMeanTIn[EnergyWinds.CellRingIdx[i]], -30.0f, 30.0f);

    if ((EwUniforms.Flags & k_EwFlagBroadcastAnnual) != 0u)
    {
        [unroll]
        for (uint m = 0u; m < k_EwMonths; ++m)
        {
            Winds.ItczMonthlyOut[m * n + i] = itczDeg;
        }
    }
    else
    {
        Winds.ItczMonthlyOut[mBase + i] = itczDeg;
    }

    ScalarBicg.OuterBOut[i] = (0.35f * EwUniforms.GasConstantRd) * tAnom;

    if (EwUniforms.MonthIndex == 0u)
    {
        ScalarBicg.OuterXRW[i] = float2(0.0f, 0.0f);
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void MatsunoGillRecoverWindCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= EwUniforms.CellCount)
    {
        return;
    }

    const bool lockedToStar = (EwUniforms.Flags & k_EwFlagTidalLock) != 0u;
    const float maxAnomSpeed = lockedToStar
        ? EwComputeCarnotWindBoundMS(Winds.ScalarsIn[0].w)
        : k_EwMaxAnomSpeedMS;
    const float2 anom = EwRecoverMatsunoGillAnomWind(i, maxAnomSpeed);
    const bool isOcean = EwIsConnectedOcean(EnergyWinds.CellMaskFlags[i]);
    const float cd = isOcean ? k_EwDragCoeff : k_EwDragLand;
    const float rhoCd = EwUniforms.RhoAirKgM3 * cd;
    float2 rawWind = anom;

    if (!lockedToStar)
    {
        const float2 tauV = Winds.RingZonalTauVIn[EnergyWinds.CellRingIdx[i]];
        const float tauZ = tauV.x;
        const float uZon = ((tauZ >= 0.0f) ? 1.0f : -1.0f) * sqrt(abs(tauZ) / max(rhoCd, 1.0e-12f));

        // Local smoothed ITCZ blended with zonal-mean ascent keeps open-ocean convergence near the SST ridge
        // and softens the ITCZ core derivative while preserving peak mid-tropical trade wind speed.
        const float4 hadleyParams = Winds.ScalarsIn[1];
        const float safePhiH = max(hadleyParams.x, 0.12f);
        const float phiA = hadleyParams.y;
        const float vAmp = hadleyParams.z;
        const float2 lonFracLat = Winds.CellLonFracLat[i];
        const float phiLocal = EwInterpolateItczDeg(lonFracLat.x) * k_EwDegToRad;
        const float phiCenter = 0.70f * phiLocal + 0.30f * phiA;
        const float theta = lonFracLat.y * k_EwDegToRad;
        const float cLat = EnergyWinds.CellBasisEast[i].w;
        // Slightly wider meridional span decouples v=0 from the fixed zonal tau=0 ring so both do not vanish together.
        const float vSpan = 1.15f * safePhiH;
        const float rel = theta - phiCenter;
        const float absRel = abs(rel);
        float vLocal = 0.0f;

        if (absRel < vSpan)
        {
            const float s = sin((k_EwPi * rel) / vSpan);
            vLocal = -vAmp * s * (0.45f + 0.55f * abs(s)) * cLat;
        }
        else if (absRel < 2.0f * vSpan)
        {
            const float signRel = (rel >= 0.0f) ? 1.0f : -1.0f;
            vLocal = 0.35f * vAmp * sin((k_EwPi * (absRel - vSpan)) / vSpan) * signRel * cLat;
        }

        const float vZon = vLocal * sqrt(k_EwDragCoeff / cd);
        rawWind += float2(uZon, vZon);
    }

    const float rawSpeed = sqrt(rawWind.x * rawWind.x + rawWind.y * rawWind.y);
    Winds.RawStressOut[i] = (rhoCd * rawSpeed) * rawWind;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void WindsRingRawTauMeanCS(uint3 tid : SV_DispatchThreadID)
{
    const uint r = tid.x;

    if (r >= EwUniforms.RingCount)
    {
        return;
    }

    const uint begin = Winds.RingStart[r];
    const uint end = Winds.RingStart[r + 1u];
    float sum = 0.0f;

    for (uint e = begin; e < end; ++e)
    {
        sum += Winds.RawStressIn[Winds.RingCells[e]].x;
    }

    Winds.RingRawTauMeanOut[r] = sum / max(float(end - begin), 1.0f);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void WindsGlobalTorquePartialCS(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    const uint i = tid.x;
    float2 local = float2(0.0f, 0.0f);

    if (i < EwUniforms.CellCount)
    {
        const float cLat = EnergyWinds.CellBasisEast[i].w;
        local = float2(Winds.RawStressIn[i].x * cLat, cLat * cLat);
    }

    const float2 sum = EwWorkgroupSumFloat2(local, gtid.x);

    if (gtid.x == 0u)
    {
        EnergyWinds.PartialF4Out[gid.x] = float4(sum.x, sum.y, 0.0f, 0.0f);
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void WindsGlobalTorqueFinishCS(uint3 gtid : SV_GroupThreadID)
{
    float2 acc = float2(0.0f, 0.0f);

    for (uint idx = gtid.x; idx < EwUniforms.PartialCount; idx += 256u)
    {
        acc += EnergyWinds.PartialF4In[idx].xy;
    }

    const float2 sum = EwWorkgroupSumFloat2(acc, gtid.x);

    if (gtid.x == 0u)
    {
        Winds.ScalarsRW[0].w = (sum.y > 1.0e-12f) ? (sum.x / sum.y) : 0.0f;
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void WindsFinalizeMonthCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;

    if (i >= EwUniforms.CellCount)
    {
        return;
    }

    const bool lockedToStar = (EwUniforms.Flags & k_EwFlagTidalLock) != 0u;
    const bool isOcean = EwIsConnectedOcean(EnergyWinds.CellMaskFlags[i]);
    const float cd = isOcean ? k_EwDragCoeff : k_EwDragLand;
    const float rhoCd = EwUniforms.RhoAirKgM3 * cd;
    float2 tau = Winds.RawStressIn[i];

    if (!lockedToStar)
    {
        const uint r = EnergyWinds.CellRingIdx[i];
        tau.x += (Winds.RingZonalTauVIn[r].x - Winds.RingRawTauMeanIn[r]);
    }
    else
    {
        tau.x -= Winds.ScalarsIn[0].w * EnergyWinds.CellBasisEast[i].w;
    }

    const float2 wind = EwInvertStressToWind(tau, rhoCd);
    const uint n = EwUniforms.CellCount;

    if ((EwUniforms.Flags & k_EwFlagBroadcastAnnual) != 0u)
    {
        [unroll]
        for (uint m = 0u; m < k_EwMonths; ++m)
        {
            const uint mIdx = m * n + i;
            Winds.MonthlyWindEastOut[mIdx] = wind.x;
            Winds.MonthlyWindNorthOut[mIdx] = wind.y;
        }

        Winds.AnnualWindRW[i] = wind;
        Winds.AnnualSurfaceTauRW[i] = tau;
        return;
    }

    const uint mIdx = EwUniforms.MonthIndex * n + i;
    Winds.MonthlyWindEastOut[mIdx] = wind.x;
    Winds.MonthlyWindNorthOut[mIdx] = wind.y;

    const float2 windContrib = wind * (1.0f / 12.0f);
    const float2 tauContrib = tau * (1.0f / 12.0f);

    if (EwUniforms.MonthIndex == 0u)
    {
        Winds.AnnualWindRW[i] = windContrib;
        Winds.AnnualSurfaceTauRW[i] = tauContrib;
    }
    else
    {
        Winds.AnnualWindRW[i] += windContrib;
        Winds.AnnualSurfaceTauRW[i] += tauContrib;
    }
}
