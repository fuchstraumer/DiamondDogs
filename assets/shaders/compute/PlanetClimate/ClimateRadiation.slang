implementing ClimateSphere;

// =============================================================================
// Analytic Clear-Sky Spectral OLR (Koll, Jeevanjee & Lutsko 2023),
// Star-Color Surface Albedo (Shields 2013 + Bhatnagar 2026 Eq. 3),
// and Dynamical Clouds (Yang, Cowan & Abbot 2013 / Komacek & Abbot 2019).
// Pure ALU helpers — zero textures, zero shaderFloat64, zero extra entrypoints.
// =============================================================================

internal static const uint k_RadBandCount = 24u;
internal static const float k_RadKelvinOffset = 273.15f;
internal static const float k_RadKjlT0 = 300.0f;
internal static const float k_RadKjlInvT0 = 1.0f / 300.0f;
internal static const float k_RadKjlGammaWv = 18.0f;
internal static const float k_RadKjlTstrat = 200.0f;
internal static const float k_RadKjlCSurf = 0.8f;
internal static const float k_RadKjlCntPower = 29.0f;
internal static const float k_RadKjlInvCntPower = 1.0f / 29.0f;
internal static const float k_RadFloorColdLowK = 210.0f;
internal static const float k_RadFloorColdHighK = 250.0f;
internal static const float k_RadFloorGammaHigh = 0.05f;
internal static const float k_RadFiniteDiffDtK = 0.5f;
internal static const float k_RadMinBeffWM2K = 0.25f;
internal static const float k_RadIceMetersPerDeg = 0.08f;
internal static const float k_RadNegInvIceH = -1.0f / 0.30f;
internal static const float k_RadNegInvBareSnowT = -1.0f / 5.0f;
internal static const float k_RadNegInvCanopySnowT = -1.0f / 10.0f;
internal static const float k_RadLandGlacierLoC = 12.0f;
internal static const float k_RadLandGlacierHiC = 30.0f;
internal static const float k_RadCloudAlbedoRotating = 0.37f;
internal static const float k_RadCloudAlbedoLockedFast = 0.34f;
internal static const float k_RadCloudAlbedoLockedSlowDelta = 0.26f;
internal static const float k_RadInvShieldsGStarOceanAlb = 1.0f / 0.14155f;
internal static const float k_RadBrieglebRayleighRef = 0.07180f;

// 24 spectral bands spanning 0..2500 cm^-1 (finer spacing across the 15-um CO2 band 540..795 cm^-1).
internal static const float k_RadC1Nu3Dnu[24] = {
    4.6772148e-01f, 1.8391573e+01f, 9.8568626e+01f, 2.2195816e+02f, 4.4021576e+02f,
    1.9189786e+02f, 1.8485287e+02f, 2.0969594e+02f, 2.3665865e+02f, 5.0080740e+02f,
    3.2422882e+02f, 3.6009567e+02f, 3.9848294e+02f, 5.3270294e+02f, 1.8693956e+03f,
    2.6653013e+03f, 3.5210249e+03f, 4.8282915e+03f, 6.1818452e+03f, 1.3055320e+04f,
    2.2279229e+04f, 3.5484215e+04f, 7.0972531e+04f, 1.9830042e+05f
};

internal static const float k_RadC2Nu[24] = {
    7.1938843e+01f, 2.3020430e+02f, 4.0285751e+02f, 5.6112299e+02f, 7.0500067e+02f,
    7.9852118e+02f, 8.3808752e+02f, 8.7405695e+02f, 9.1002637e+02f, 9.6038354e+02f,
    1.0107408e+03f, 1.0467102e+03f, 1.0826796e+03f, 1.1222460e+03f, 1.2049756e+03f,
    1.3308687e+03f, 1.4603585e+03f, 1.5934454e+03f, 1.7301292e+03f, 1.9063794e+03f,
    2.1437776e+03f, 2.4171453e+03f, 2.7552578e+03f, 3.2732173e+03f
};

// ln(500 * exp(-|nu - 667.5| / 10.2))
internal static const float k_RadLnKappaCo2[24] = {
    -5.4324505e+01f, -4.3540192e+01f, -3.1775486e+01f, -2.0991173e+01f, -1.1187252e+01f,
    -4.8147025e+00f, -2.1186240e+00f,  3.3235645e-01f,  2.7833369e+00f,  6.2146082e+00f,
     2.7833369e+00f,  3.3235645e-01f, -2.1186240e+00f, -4.8147025e+00f, -1.0451957e+01f,
    -1.9030388e+01f, -2.7853918e+01f, -3.6922546e+01f, -4.6236275e+01f, -5.8246078e+01f,
    -7.4422546e+01f, -9.3050003e+01f, -1.1608922e+02f, -1.5138333e+02f
};

// ln(165 * exp(-|nu - 150| / 55) + 15 * exp(-|nu - 1500| / 38))
internal static const float k_RadLnKappaH2o[24] = {
     3.2877138e+00f,  4.9240775e+00f,  2.7422595e+00f,  7.4225950e-01f, -1.0759224e+00f,
    -2.2577405e+00f, -2.7577405e+00f, -3.2122860e+00f, -3.6668315e+00f, -4.3031950e+00f,
    -4.9395585e+00f, -5.3941040e+00f, -5.8486495e+00f, -6.3486490e+00f, -7.3940797e+00f,
    -8.9834900e+00f, -1.0038343e+01f, -7.6197734e+00f, -5.1200891e+00f, -1.8975674e+00f,
     2.4448905e+00f, -2.0288332e+00f, -8.2130442e+00f, -1.7686728e+01f
};

internal float RadSmoothStep(float edge0, float edge1, float x)
{
    const float t = clamp((x - edge0) / max(edge1 - edge0, 1.0e-12f), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

internal float RadAcosApprox(float x)
{
    const float xc = clamp(x, -1.0f, 1.0f);
    const float a = abs(xc);
    float poly = -0.0187293f;
    poly = poly * a + 0.0742610f;
    poly = poly * a - 0.2121144f;
    poly = poly * a + 1.5707288f;
    const float p = sqrt(max(1.0f - a, 0.0f)) * poly;
    return (xc < 0.0f) ? (3.14159265358979323846f - p) : p;
}

internal float RadDaytimeMeanCosZenith(float sin_lat, float cos_lat, float sin_decl, float cos_decl)
{
    const float a = sin_lat * sin_decl;
    const float b = cos_lat * cos_decl;
    const float cosH0 = clamp(-a / max(b, 1.0e-6f), -1.0f, 1.0f);
    const float h0 = RadAcosApprox(cosH0);
    const float sinH0 = sqrt(max(1.0f - cosH0 * cosH0, 0.0f));
    const float den = a * h0 + b * sinH0;

    if (den <= 1.0e-5f)
    {
        return 0.08f;
    }

    const float b2 = b * b;
    const float num = (a * a + 0.5f * b2) * h0 + (2.0f * a * b + 0.5f * b2 * cosH0) * sinH0;
    return clamp(num / den, 0.08f, 1.0f);
}

internal float RadEvalZenithOceanAlbedo(float shields_ocean_60, float cos_zenith_mu)
{
    const float muF = clamp(cos_zenith_mu, 0.08f, 1.0f);
    const float muR = clamp(cos_zenith_mu, 0.15f, 1.0f);
    const float fresnel = 0.026f / (pow(muF, 1.7f) + 0.065f);
    const float rayleigh = k_RadBrieglebRayleighRef * sqrt(0.5f / muR);
    const float scale = shields_ocean_60 * k_RadInvShieldsGStarOceanAlb;
    return clamp(scale * (fresnel + rayleigh), 0.04f, 0.60f);
}

internal float RadEvalClearSkyOlr(float temp_k,
                                  float bulk_gamma_lr,
                                  float ln_tau_co2_base,
                                  float ln_tau_h2o_rh,
                                  float inv_cnt_denom,
                                  float grey_eps_sigma)
{
    const float gamma = bulk_gamma_lr;
    const float t2 = temp_k * temp_k;
    const float olrGrey = grey_eps_sigma * t2 * t2;
    const float wT = RadSmoothStep(k_RadFloorColdLowK, k_RadFloorColdHighK, temp_k);
    const float wGamma = RadSmoothStep(0.0f, k_RadFloorGammaHigh, gamma);
    const float w = wT * wGamma;

    if (w <= 0.0f)
    {
        return olrGrey;
    }

    const float safeGamma = max(gamma, 1.0e-4f);
    const float denomH2o = 1.0f + k_RadKjlGammaWv * safeGamma;
    const float h2oExp = safeGamma / denomH2o;
    const float lnH2oBase = log(denomH2o) - ln_tau_h2o_rh;
    const float tsRatio = temp_k * k_RadKjlInvT0;
    const float tsH2oFactor = k_RadKjlT0 * pow(tsRatio, 1.0f / denomH2o);
    const float tauH2oTsBase = (exp(ln_tau_h2o_rh) / denomH2o) * pow(tsRatio, k_RadKjlGammaWv);
    const float cntArg = safeGamma * (k_RadKjlCntPower * inv_cnt_denom);
    const float tCnt = k_RadKjlT0 * pow(cntArg, k_RadKjlInvCntPower);
    const float tauCntSfc = (1.0f / max(cntArg, 1.0e-12f)) * pow(tsRatio, k_RadKjlCntPower);
    const float tCap = min(temp_k, tCnt);
    const float negHalfGamma = -0.5f * safeGamma;

    float olrKjl = 0.0f;

    [unroll]
    for (uint k = 0u; k < k_RadBandCount; ++k)
    {
        const float lnTauCo2Raw = ln_tau_co2_base + k_RadLnKappaCo2[k];
        const float lnTauCo2 = max(lnTauCo2Raw, 0.0f);
        const float tCo2 = temp_k * exp(negHalfGamma * lnTauCo2);
        const float lnRatioH2o = lnH2oBase - k_RadLnKappaH2o[k];
        const float tH2o = tsH2oFactor * exp(h2oExp * lnRatioH2o);
        const float tAtm = max(k_RadKjlTstrat, min(tCap, min(tCo2, tH2o)));

        const float tauCo2Band = exp(min(lnTauCo2Raw, 20.0f));
        const float tauH2oBand = tauH2oTsBase * exp(min(k_RadLnKappaH2o[k], 20.0f));
        const float tauTot = min(tauCo2Band + tauH2oBand + tauCntSfc, 20.0f);
        const float transGas = exp(-tauTot);
        const float tTrop = max(k_RadKjlTstrat, 0.85f * temp_k);

        const float xSfc = min(k_RadC2Nu[k] / temp_k, 60.0f);
        const float xTrop = min(k_RadC2Nu[k] / tTrop, 60.0f);
        const float xAtm = min(k_RadC2Nu[k] / tAtm, 60.0f);
        const float fSfc = k_RadC1Nu3Dnu[k] / max(exp(xSfc) - 1.0f, 1.0e-12f);
        const float fTrop = k_RadC1Nu3Dnu[k] / max(exp(xTrop) - 1.0f, 1.0e-12f);
        const float fAtm = k_RadC1Nu3Dnu[k] / max(exp(xAtm) - 1.0f, 1.0e-12f);
        const float fWindow = k_RadKjlCSurf * fSfc + (1.0f - k_RadKjlCSurf) * fTrop;
        olrKjl += transGas * fWindow + (1.0f - transGas) * fAtm;
    }

    return olrGrey + w * (olrKjl - olrGrey);
}

internal float RadEvalCloudLwTrapping(float cloud_frac, float temp_k, float cloud_lw_max)
{
    return cloud_frac * cloud_lw_max * RadSmoothStep(220.0f, 275.0f, temp_k);
}

internal float2 RadEvalNetOlrAndBeff(float temp_c,
                                     float cloud_frac,
                                     float bulk_gamma_lr,
                                     float ln_tau_co2_base,
                                     float ln_tau_h2o_rh,
                                     float inv_cnt_denom,
                                     float grey_eps_sigma,
                                     float cloud_lw_max,
                                     float extra_lw_w_m2)
{
    const float tK = clamp(temp_c + k_RadKelvinOffset, 80.0f, 420.0f);
    const float olrClr = RadEvalClearSkyOlr(tK,
                                            bulk_gamma_lr,
                                            ln_tau_co2_base,
                                            ln_tau_h2o_rh,
                                            inv_cnt_denom,
                                            grey_eps_sigma);
    const float olrLo = RadEvalClearSkyOlr(tK - k_RadFiniteDiffDtK,
                                           bulk_gamma_lr,
                                           ln_tau_co2_base,
                                           ln_tau_h2o_rh,
                                           inv_cnt_denom,
                                           grey_eps_sigma);
    const float olrHi = RadEvalClearSkyOlr(tK + k_RadFiniteDiffDtK,
                                           bulk_gamma_lr,
                                           ln_tau_co2_base,
                                           ln_tau_h2o_rh,
                                           inv_cnt_denom,
                                           grey_eps_sigma);
    const float beff = max((olrHi - olrLo) * (0.5f / k_RadFiniteDiffDtK), k_RadMinBeffWM2K);
    const float cloudLw = RadEvalCloudLwTrapping(cloud_frac, tK, cloud_lw_max);
    const float olrNet = max(olrClr - cloudLw - extra_lw_w_m2, 5.0f);
    return float2(olrNet, beff);
}

internal float RadEvalClearSkySurfaceAlbedo(bool is_ocean,
                                            float temp_c,
                                            float freeze_c,
                                            float ocean_alb,
                                            float land_alb,
                                            float canopy_snow_mask,
                                            float blue_ice_alb,
                                            float snow_alb)
{
    const float iceFree = is_ocean ? ocean_alb : land_alb;

    if (temp_c >= freeze_c)
    {
        return iceFree;
    }

    const float coldDeg = max(freeze_c - temp_c, 0.0f);

    if (is_ocean)
    {
        const float hIce = k_RadIceMetersPerDeg * coldDeg;
        const float snowFrac = RadSmoothStep(0.15f, 0.90f, hIce);
        const float aMax = blue_ice_alb + snowFrac * (snow_alb - blue_ice_alb);
        const float blend = 1.0f - exp(hIce * k_RadNegInvIceH);
        return iceFree + (aMax - iceFree) * blend;
    }

    const float mask = clamp(canopy_snow_mask, 0.0f, 1.0f);
    const float bareBlend = 1.0f - exp(coldDeg * k_RadNegInvBareSnowT);
    const float bareAlb = iceFree + (snow_alb - iceFree) * bareBlend;

    const float aSeasonal = 0.5f * (blue_ice_alb + snow_alb);
    const float glacierFrac = RadSmoothStep(k_RadLandGlacierLoC, k_RadLandGlacierHiC, coldDeg);
    const float aTarget = aSeasonal + glacierFrac * (snow_alb - aSeasonal);
    const float canopyBlend = 1.0f - exp(coldDeg * k_RadNegInvCanopySnowT);
    const float canopyAlb = iceFree + (aTarget - iceFree) * canopyBlend;

    return bareAlb + mask * (canopyAlb - bareAlb);
}
