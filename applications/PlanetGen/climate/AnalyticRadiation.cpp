#include "AnalyticRadiation.hpp"
#include "ClimateMath.hpp"
#include "math/MathWide.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>

namespace planet::climate
{
namespace
{
    constexpr double k_KelvinOffset = 273.15;
    constexpr double k_StefanBoltzmann = 5.670374419e-8;
    constexpr double k_Co2MolarMassGPerMol = 44.01;
    constexpr double k_PascalPerBar = 100000.0;

    // Koll, Jeevanjee & Lutsko (2023) Table 1 constants.
    constexpr double k_KjlT0 = 300.0;
    constexpr double k_KjlGammaWv = 18.0;
    constexpr double k_KjlCosTheta = 0.6;
    constexpr double k_KjlRefPressurePa = 100000.0;
    constexpr double k_KjlE0StarPa = 3534.8;
    constexpr double k_KjlKappaCo2 = 500.0;
    constexpr double k_KjlNuCo2 = 667.5;
    constexpr double k_KjlLnuCo2 = 10.2;
    constexpr double k_KjlKappaRot = 165.0;
    constexpr double k_KjlNuRot = 150.0;
    constexpr double k_KjlLnuRot = 55.0;
    constexpr double k_KjlKappaVr = 15.0;
    constexpr double k_KjlNuVr = 1500.0;
    constexpr double k_KjlLnuVr = 38.0;
    constexpr double k_KjlKappaCnt = 3.0e-3;
    constexpr double k_KjlContinuumA = 7.0;
    constexpr double k_KjlTstrat = 200.0;
    constexpr double k_KjlCSurf = 0.8;
    constexpr double k_PlanckC1 = 3.741771852e-8;
    constexpr double k_PlanckC2 = 1.438776877;

    constexpr double k_FloorColdLowK = 210.0;
    constexpr double k_FloorColdHighK = 250.0;
    constexpr double k_FloorGammaHigh = 0.05;
    constexpr double k_FiniteDiffDtK = 0.5;
    constexpr double k_MinBeffWM2K = 0.25;

    // Shields (2013) §4.3 high-CO2 near-IR snow albedo masking scale (bar).
    constexpr double k_Co2SnowMaskScaleBar = 1.5;
    constexpr double k_HighCo2RefSnow = 0.72;
    constexpr double k_HighCo2RefSnowIce50 = 0.49;
    constexpr double k_HighCo2RefBlueIce = 0.26;
    constexpr double k_HighCo2RefOcean = 0.13;

    // Bhatnagar (2026) Eq. 3 sea-ice bare albedo thickness transition & bare-rock vs canopy-masked land snowpack.
    constexpr double k_IceThicknessScaleM = 0.30;
    constexpr double k_IceMetersPerDegCold = 0.08;
    constexpr double k_ShieldsGStarLandAlbedo = 0.38829;
    constexpr double k_DefaultCrustLandAlbedo = 0.24;
    constexpr double k_BareLandSnowTempScaleC = 5.0;
    constexpr double k_CanopyLandSnowTempScaleC = 10.0;
    constexpr double k_LandGlacierLoC = 12.0;
    constexpr double k_LandGlacierHiC = 30.0;

    // Yang, Cowan & Abbot (2013) / Komacek & Abbot (2019) cloud & geoengineering constants.
    constexpr double k_CloudLwMaxWM2 = 48.0;
    constexpr double k_CloudAlbedoRotating = 0.37;
    constexpr double k_CloudAlbedoLockedFast = 0.34;
    constexpr double k_CloudAlbedoLockedSlowDelta = 0.26;
    constexpr double k_Ch4RefBar = 1.8e-6;
    constexpr double k_Ch4ForcingCoeff = 2.5;
    constexpr double k_AerosolSwDecay = 0.25;
    constexpr double k_AerosolLwMax = 6.0;
    constexpr double k_AerosolLwDecay = 0.5;

    constexpr int32_t k_BandCount = 24;
    constexpr int32_t k_FloatLanes = 8;
    constexpr int32_t k_MonthCount = 12;

    struct SpectralBand
    {
        float Nu;
        float Dnu;
        float C1Nu3Dnu;
        float C2Nu;
        float LnKappaCo2;
        float LnKappaH2o;
    };

    constexpr std::array<float, k_BandCount + 1> k_BandEdges
    {
        0.0f, 100.0f, 220.0f, 340.0f, 440.0f, 540.0f,
        570.0f, 595.0f, 620.0f, 645.0f, 690.0f, 715.0f, 740.0f, 765.0f, 795.0f,
        880.0f, 970.0f, 1060.0f, 1155.0f, 1250.0f,
        1400.0f, 1580.0f, 1780.0f, 2050.0f, 2500.0f,
    };

    const std::array<SpectralBand, k_BandCount>& GetSpectralBands() noexcept;
    double SmoothStep(double edge0, double edge1, double x) noexcept;
    math::FloatVector8 SmoothStepVec8(math::FloatVector8 edge0,
                                      math::FloatVector8 edge1,
                                      math::FloatVector8 x) noexcept;
    math::FloatVector8 Exp2Vec8(math::FloatVector8 x) noexcept;
    math::FloatVector8 ExpVec8(math::FloatVector8 x) noexcept;
    math::FloatVector8 PowVec8(math::FloatVector8 base, math::FloatVector8 exponent) noexcept;
    double ComputeMoistGammaLr(double temp_k, const RadiationParams& rad) noexcept;
    double EvaluateKjl23RawScalar(double temp_k, double gamma_lr, const RadiationParams& rad) noexcept;
    double EvaluateClearSkyOlrScalarInternal(double temp_k,
                                             double gamma_lr,
                                             const RadiationParams& rad) noexcept;
    math::FloatVector8 EvaluateClearSkyOlrVec8(math::FloatVector8 temp_k,
                                               const RadiationParams& rad) noexcept;
    double CloudLwTrappingScalar(double cloud_frac, double temp_k, double cloud_lw_max) noexcept;
    math::FloatVector8 CloudLwTrappingVec8(math::FloatVector8 cloud_frac,
                                           math::FloatVector8 temp_k,
                                           math::FloatVector8 cloud_lw_max) noexcept;
    double SumLanes(math::FloatVector8 value) noexcept;
}

ShieldsClearSkyAlbedos ComputeMaskedShieldsAlbedos(double star_temperature_k,
                                                   double co2_bar,
                                                   bool use_custom_land,
                                                   double custom_land_albedo) noexcept
{
    const ShieldsClearSkyAlbedos base = InterpolateShieldsClearSkyAlbedos(star_temperature_k);
    const double mask = 1.0 - std::exp(-std::max(co2_bar, 0.0) / k_Co2SnowMaskScaleBar);

    ShieldsClearSkyAlbedos out{};
    out.Snow = base.Snow + mask * (k_HighCo2RefSnow - base.Snow);
    out.SnowIce50 = base.SnowIce50 + mask * (k_HighCo2RefSnowIce50 - base.SnowIce50);
    out.BlueIce = base.BlueIce + mask * (k_HighCo2RefBlueIce - base.BlueIce);
    out.Ocean = base.Ocean + mask * (k_HighCo2RefOcean - base.Ocean);
    out.Land = use_custom_land ? std::clamp(custom_land_albedo, 0.05, 0.85) : base.Land;
    return out;
}

double ComputeStarAdaptedPlantAlbedo(double star_temperature_k) noexcept
{
    // Kiang et al. (2007) photosynthetic canopy reflectance: M-dwarfs favor dark NIR-absorbing pigments (~0.09),
    // K-stars ~0.12, G-stars (Earth chlorophyll) ~0.16, F-stars reflective blue/yellow-shielded pigments ~0.21.
    constexpr std::array<double, 4> k_Temps{ 3400.0, 4600.0, 5770.0, 7200.0 };
    constexpr std::array<double, 4> k_Albedos{ 0.09, 0.12, 0.16, 0.21 };

    if (star_temperature_k <= k_Temps.front())
    {
        return k_Albedos.front();
    }

    if (star_temperature_k >= k_Temps.back())
    {
        return k_Albedos.back();
    }

    for (size_t i = 0u; i + 1u < k_Temps.size(); ++i)
    {
        if (star_temperature_k <= k_Temps[i + 1u])
        {
            const double t = (star_temperature_k - k_Temps[i]) / (k_Temps[i + 1u] - k_Temps[i]);
            return k_Albedos[i] + t * (k_Albedos[i + 1u] - k_Albedos[i]);
        }
    }

    return k_Albedos.back();
}

RadiationParams MakeRadiationParams(const ClimateConstants& pc,
                                    const GenotypeParams& params) noexcept
{
    RadiationParams rad{};
    const ShieldsClearSkyAlbedos rawShields = ComputeMaskedShieldsAlbedos(pc.StarTemperatureK,
                                                                          pc.CO2Bar,
                                                                          params.UseCustomLandAlbedo,
                                                                          params.LandAlbedo);
    rad.ClearSkyAlbedos = rawShields;
    rad.StarLandScale = InterpolateShieldsClearSkyAlbedos(pc.StarTemperatureK).Land / k_ShieldsGStarLandAlbedo;

    if (!params.UseCustomLandAlbedo)
    {
        // Shields (2013) Table 2 land (~0.39) is bright kaolinite desert sand. Use a neutral average crustal
        // rock baseline (~0.24 at G-star) preserving Shields' F/G/K/M spectral slope; coupled biosphere feedback
        // and per-cell continuum rock families refine this per cell without coupling to PlantRecycling.
        rad.ClearSkyAlbedos.Land = std::clamp(k_DefaultCrustLandAlbedo * rad.StarLandScale, 0.08, 0.85);
    }
    rad.SurfacePressurePa = std::max(pc.SurfacePressurePa, 100.0);
    rad.GravityMS2 = std::max(pc.GravityMS2, 0.1);
    rad.GasConstantRd = std::max(pc.GasConstantRd, 10.0);
    rad.SpecificHeatCp = std::max(pc.SpecificHeatCp, 100.0);
    rad.WaterAirMolarRatio = std::clamp(pc.WaterAirMolarRatio, 0.05, 4.0);
    rad.BulkGammaLr = std::clamp((pc.LapseRateKPerKm * 1.0e-3) * rad.GasConstantRd / rad.GravityMS2,
                                 0.05,
                                 rad.GasConstantRd / rad.SpecificHeatCp);
    rad.RelHumidity = std::clamp(pc.RelHumidity, 0.02, 1.0);

    const double co2Pa = std::max(pc.CO2Bar, 0.0) * k_PascalPerBar;
    const double co2Vmr = std::clamp(co2Pa / rad.SurfacePressurePa, 1.0e-8, 1.0);
    rad.Co2MassMixingRatio = std::clamp(co2Vmr * (k_Co2MolarMassGPerMol / pc.MolarMassGPerMol),
                                        1.0e-8,
                                        1.0);

    // KJL23 Eqs. 23-25 with linear pressure broadening p_s / p_0 for CO2 and H2O lines.
    const double pBroad = rad.SurfacePressurePa / k_KjlRefPressurePa;
    const double gCos = rad.GravityMS2 * k_KjlCosTheta;
    rad.TauCo2Scale = (rad.SurfacePressurePa / (2.0 * gCos)) * pBroad;
    rad.TauH2oScale = ((k_KjlE0StarPa / gCos) * rad.WaterAirMolarRatio) * pBroad;
    rad.TauCntScale = (k_KjlKappaCnt * k_KjlE0StarPa / gCos) * rad.WaterAirMolarRatio;

    // Match the C1 grey floor emissivity to KJL23 at T = 250 K so the transition is smooth and monotonic.
    const double gamma250 = ComputeMoistGammaLr(k_FloorColdHighK, rad);
    const double olr250 = EvaluateKjl23RawScalar(k_FloorColdHighK, gamma250, rad);
    const double bb250 = k_StefanBoltzmann * k_FloorColdHighK * k_FloorColdHighK
        * k_FloorColdHighK * k_FloorColdHighK;
    rad.GreyFloorEmissivity = std::clamp(olr250 / std::max(bb250, 1.0), 0.35, 0.98);

    const double ch4Forcing = (pc.CH4Bar > 0.0)
        ? (k_Ch4ForcingCoeff * std::log(1.0 + pc.CH4Bar / k_Ch4RefBar))
        : 0.0;
    const double aeroLwForcing = (pc.StratosphericAerosolTau > 0.0)
        ? (k_AerosolLwMax * (1.0 - std::exp(-k_AerosolLwDecay * pc.StratosphericAerosolTau)))
        : 0.0;
    rad.ExtraLwForcingWM2 = pc.ExtraGreenhouseWPerM2 + ch4Forcing + aeroLwForcing;
    rad.AerosolSwTransmittance = std::exp(-k_AerosolSwDecay * std::max(pc.StratosphericAerosolTau, 0.0));
    rad.MarineSulfateAlbedoDelta = std::clamp(pc.MarineSulfateAlbedoDelta, -0.35, 0.45);
    rad.CloudLwMaxWM2 = k_CloudLwMaxWM2;
    rad.SlowRotatorCloudDeck = SmoothStep(0.70, 1.75, pc.NonDim.RossbyWavenumberK);
    rad.SeaIceFreezeC = pc.SeaFreezingC;
    rad.LandFreezeC = 0.0;
    rad.InvMaxTidalQ = 1.0 / std::max(4.0 * pc.MeanInsolationQ, 1.0);
    rad.LockedToStar = (pc.Spin == SpinMode::LockedToStar);

    return rad;
}

OlrEvaluation EvaluateKjl23ClearSkyOlr(double temp_k, const RadiationParams& rad) noexcept
{
    const double tClamped = std::clamp(temp_k, 80.0, 420.0);
    const double gamma = ComputeMoistGammaLr(tClamped, rad);
    const double olr = EvaluateClearSkyOlrScalarInternal(tClamped, gamma, rad);

    const double tLo = std::max(tClamped - k_FiniteDiffDtK, 75.0);
    const double tHi = std::min(tClamped + k_FiniteDiffDtK, 425.0);
    const double olrLo = EvaluateClearSkyOlrScalarInternal(tLo, ComputeMoistGammaLr(tLo, rad), rad);
    const double olrHi = EvaluateClearSkyOlrScalarInternal(tHi, ComputeMoistGammaLr(tHi, rad), rad);
    const double beff = std::max((olrHi - olrLo) / std::max(tHi - tLo, 1.0e-3), k_MinBeffWM2K);

    return OlrEvaluation{ olr, beff };
}

OlrEvaluation EvaluateKjl23ClearSkyOlrWithGamma(double temp_k,
                                                double gamma_lr,
                                                const RadiationParams& rad) noexcept
{
    const double tClamped = std::clamp(temp_k, 80.0, 420.0);
    const double olr = EvaluateClearSkyOlrScalarInternal(tClamped, gamma_lr, rad);

    const double tLo = std::max(tClamped - k_FiniteDiffDtK, 75.0);
    const double tHi = std::min(tClamped + k_FiniteDiffDtK, 425.0);
    const double olrLo = EvaluateClearSkyOlrScalarInternal(tLo, gamma_lr, rad);
    const double olrHi = EvaluateClearSkyOlrScalarInternal(tHi, gamma_lr, rad);
    const double beff = std::max((olrHi - olrLo) / std::max(tHi - tLo, 1.0e-3), k_MinBeffWM2K);

    return OlrEvaluation{ olr, beff };
}

void EvaluateKjl23ClearSkyOlrBatch(std::span<const float> temp_c,
                                   const RadiationParams& rad,
                                   std::span<float> out_olr_w_m2,
                                   std::span<float> out_beff_w_m2_k) noexcept
{
    const size_t n = temp_c.size();
    const math::FloatVector8 vKelvin = math::FloatVector8::Replicate(static_cast<float>(k_KelvinOffset));
    const math::FloatVector8 vDt = math::FloatVector8::Replicate(static_cast<float>(k_FiniteDiffDtK));
    const math::FloatVector8 vInv2Dt = math::FloatVector8::Replicate(static_cast<float>(0.5 / k_FiniteDiffDtK));
    const math::FloatVector8 vMinT = math::FloatVector8::Replicate(80.0f);
    const math::FloatVector8 vMaxT = math::FloatVector8::Replicate(420.0f);
    const math::FloatVector8 vMinBeff = math::FloatVector8::Replicate(static_cast<float>(k_MinBeffWM2K));

    for (size_t next = 0u; next < n; next += static_cast<size_t>(k_FloatLanes))
    {
        const size_t i = (n >= static_cast<size_t>(k_FloatLanes))
            ? std::min(next, n - static_cast<size_t>(k_FloatLanes))
            : 0u;

        if (n < static_cast<size_t>(k_FloatLanes))
        {
            for (size_t j = 0u; j < n; ++j)
            {
                const OlrEvaluation ev = EvaluateKjl23ClearSkyOlr(
                    static_cast<double>(temp_c[j]) + k_KelvinOffset,
                    rad);
                out_olr_w_m2[j] = static_cast<float>(ev.OlrWM2);
                out_beff_w_m2_k[j] = static_cast<float>(ev.BeffWM2K);
            }

            return;
        }

        const math::FloatVector8 tK = (math::FloatVector8::Load(temp_c.data() + i) + vKelvin)
            .Max(vMinT)
            .Min(vMaxT);
        const math::FloatVector8 olr = EvaluateClearSkyOlrVec8(tK, rad);
        const math::FloatVector8 olrLo = EvaluateClearSkyOlrVec8(tK - vDt, rad);
        const math::FloatVector8 olrHi = EvaluateClearSkyOlrVec8(tK + vDt, rad);
        const math::FloatVector8 beff = ((olrHi - olrLo) * vInv2Dt).Max(vMinBeff);

        olr.Store(out_olr_w_m2.data() + i);
        beff.Store(out_beff_w_m2_k.data() + i);
    }
}

double EvaluateClearSkySurfaceAlbedo(bool is_ocean,
                                     double temp_c,
                                     double land_albedo,
                                     double canopy_snow_mask,
                                     const RadiationParams& rad) noexcept
{
    const double freezeC = is_ocean ? rad.SeaIceFreezeC : rad.LandFreezeC;
    const double iceFree = is_ocean ? rad.ClearSkyAlbedos.Ocean : land_albedo;

    if (temp_c >= freezeC)
    {
        return iceFree;
    }

    const double coldDeg = std::max(freezeC - temp_c, 0.0);

    if (is_ocean)
    {
        const double hIceM = k_IceMetersPerDegCold * coldDeg;
        const double snowFrac = SmoothStep(0.15, 0.90, hIceM);
        const double aMax = rad.ClearSkyAlbedos.BlueIce
            + snowFrac * (rad.ClearSkyAlbedos.Snow - rad.ClearSkyAlbedos.BlueIce);
        const double blend = 1.0 - std::exp(-hIceM / k_IceThicknessScaleM);

        return iceFree + (aMax - iceFree) * blend;
    }

    // Bare rock / tundra / lifeless land (canopy_snow_mask = 0) ramps directly toward full Shields snow;
    // tall vascular canopy (canopy_snow_mask = 1) masks seasonal snowpack (~SnowIce50) until deep glaciation.
    const double mask = std::clamp(canopy_snow_mask, 0.0, 1.0);
    const double bareBlend = 1.0 - std::exp(-coldDeg / k_BareLandSnowTempScaleC);
    const double bareAlb = iceFree + (rad.ClearSkyAlbedos.Snow - iceFree) * bareBlend;

    const double aSeasonal = 0.5 * (rad.ClearSkyAlbedos.BlueIce + rad.ClearSkyAlbedos.Snow);
    const double glacierFrac = SmoothStep(k_LandGlacierLoC, k_LandGlacierHiC, coldDeg);
    const double aTarget = aSeasonal + glacierFrac * (rad.ClearSkyAlbedos.Snow - aSeasonal);
    const double canopyBlend = 1.0 - std::exp(-coldDeg / k_CanopyLandSnowTempScaleC);
    const double canopyAlb = iceFree + (aTarget - iceFree) * canopyBlend;

    return bareAlb + mask * (canopyAlb - bareAlb);
}

double EvaluateClearSkySurfaceAlbedo(bool is_ocean,
                                     double temp_c,
                                     const RadiationParams& rad) noexcept
{
    return EvaluateClearSkySurfaceAlbedo(is_ocean, temp_c, rad.ClearSkyAlbedos.Land, 0.0, rad);
}

void ResolveCellSurfaceProps(const ClimateMask& mask,
                             const RadiationParams& rad,
                             bool use_custom_land,
                             std::span<float> out_land_albedo,
                             std::span<float> out_canopy_snow_mask) noexcept
{
    const size_t n = out_land_albedo.size();
    const bool hasOverride = (mask.LandAlbedoOverride.size() == n);
    const bool hasBare = (!use_custom_land) && (mask.BareLandAlbedo.size() == n);
    const bool hasCanopy = (mask.CanopySnowMask.size() == n);
    const float defaultLand = static_cast<float>(rad.ClearSkyAlbedos.Land);
    const float starScale = static_cast<float>(rad.StarLandScale);
    const math::FloatVector8 vDefault = math::FloatVector8::Replicate(defaultLand);
    const math::FloatVector8 vStarScale = math::FloatVector8::Replicate(starScale);
    const math::FloatVector8 vAlbLo = math::FloatVector8::Replicate(0.05f);
    const math::FloatVector8 vAlbHi = math::FloatVector8::Replicate(0.85f);
    const math::FloatVector8 vZero = math::FloatVector8::Zero();
    const math::FloatVector8 vOne = math::FloatVector8::Replicate(1.0f);

    for (size_t next = 0u; next < n; next += static_cast<size_t>(k_FloatLanes))
    {
        const size_t i = (n >= static_cast<size_t>(k_FloatLanes))
            ? std::min(next, n - static_cast<size_t>(k_FloatLanes))
            : 0u;

        if (n < static_cast<size_t>(k_FloatLanes))
        {
            for (size_t j = 0u; j < n; ++j)
            {
                const float landAlb = hasOverride
                    ? std::clamp(mask.LandAlbedoOverride[j], 0.05f, 0.85f)
                    : (hasBare ? std::clamp(mask.BareLandAlbedo[j] * starScale, 0.05f, 0.85f) : defaultLand);
                out_land_albedo[j] = landAlb;
                out_canopy_snow_mask[j] = hasCanopy ? std::clamp(mask.CanopySnowMask[j], 0.0f, 1.0f) : 0.0f;
            }

            return;
        }

        math::FloatVector8 landAlb = vDefault;

        if (hasOverride)
        {
            landAlb = math::FloatVector8::Load(mask.LandAlbedoOverride.data() + i).Max(vAlbLo).Min(vAlbHi);
        }
        else if (hasBare)
        {
            landAlb = (math::FloatVector8::Load(mask.BareLandAlbedo.data() + i) * vStarScale)
                .Max(vAlbLo)
                .Min(vAlbHi);
        }

        const math::FloatVector8 canopyMask = hasCanopy
            ? math::FloatVector8::Load(mask.CanopySnowMask.data() + i).Max(vZero).Min(vOne)
            : vZero;

        landAlb.Store(out_land_albedo.data() + i);
        canopyMask.Store(out_canopy_snow_mask.data() + i);
    }
}

ClimateMask BuildCoupledBiosphereMask(const ClimateMask& base_mask,
                                      const ClimateStateM3& pass1_state,
                                      const RadiationParams& rad,
                                      const GenotypeParams& params)
{
    ClimateMask out = base_mask;
    const size_t n = base_mask.ConnectedOcean.size();

    if (n == 0u
        || pass1_state.Base.TempMeanC.size() != n
        || pass1_state.Moisture.AridityIndex.size() != n)
    {
        return out;
    }

    out.LandAlbedoOverride.resize(n);
    out.CanopySnowMask.resize(n);

    // Resolve bare-rock baseline first (without any prior override).
    ClimateMask bareOnly = base_mask;
    bareOnly.LandAlbedoOverride.clear();
    bareOnly.CanopySnowMask.clear();
    ResolveCellSurfaceProps(bareOnly, rad, params.UseCustomLandAlbedo, out.LandAlbedoOverride, out.CanopySnowMask);

    if (params.Biosphere == BiosphereMode::None)
    {
        return out;
    }

    const double plantAlbScalar = params.UseCustomPlantAlbedo
        ? std::clamp(params.PlantAlbedo, 0.04, 0.50)
        : ComputeStarAdaptedPlantAlbedo(params.StarTemperatureK);
    const math::FloatVector8 vPlantAlb = math::FloatVector8::Replicate(static_cast<float>(plantAlbScalar));
    const math::FloatVector8 vZero = math::FloatVector8::Zero();
    const math::FloatVector8 vOne = math::FloatVector8::Replicate(1.0f);
    const math::FloatVector8 vAlbLo = math::FloatVector8::Replicate(0.05f);
    const math::FloatVector8 vAlbHi = math::FloatVector8::Replicate(0.85f);

    const bool isLichen = (params.Biosphere == BiosphereMode::Lichen);
    const math::FloatVector8 vTempLo = math::FloatVector8::Replicate(isLichen ? -6.0f : -4.0f);
    const math::FloatVector8 vTempHi = math::FloatVector8::Replicate(isLichen ? 8.0f : 12.0f);
    const math::FloatVector8 vAiLo = math::FloatVector8::Replicate(isLichen ? 0.10f : 0.12f);
    const math::FloatVector8 vAiHi = math::FloatVector8::Replicate(isLichen ? 0.45f : 0.75f);
    const math::FloatVector8 vMaxCover = math::FloatVector8::Replicate(isLichen ? 0.35f : 1.0f);
    const math::FloatVector8 vTreeAiLo = math::FloatVector8::Replicate(0.30f);
    const math::FloatVector8 vTreeAiHi = math::FloatVector8::Replicate(0.75f);

    for (size_t next = 0u; next < n; next += static_cast<size_t>(k_FloatLanes))
    {
        const size_t i = std::min(next, n - static_cast<size_t>(k_FloatLanes));
        const math::FloatVector8 bareAlb = math::FloatVector8::Load(out.LandAlbedoOverride.data() + i);
        const math::FloatVector8 tC = math::FloatVector8::Load(pass1_state.Base.TempMeanC.data() + i);
        const math::FloatVector8 ai = math::FloatVector8::Load(pass1_state.Moisture.AridityIndex.data() + i);

        const math::FloatVector8 wTemp = SmoothStepVec8(vTempLo, vTempHi, tC);
        const math::FloatVector8 wMoist = SmoothStepVec8(vAiLo, vAiHi, ai);
        const math::FloatVector8 fVeg = (vMaxCover * wTemp * wMoist).Max(vZero).Min(vOne);
        const math::FloatVector8 effAlb = (bareAlb + fVeg * (vPlantAlb - bareAlb)).Max(vAlbLo).Min(vAlbHi);
        const math::FloatVector8 snowMask = isLichen
            ? vZero
            : (fVeg * SmoothStepVec8(vTreeAiLo, vTreeAiHi, ai)).Max(vZero).Min(vOne);

        effAlb.Store(out.LandAlbedoOverride.data() + i);
        snowMask.Store(out.CanopySnowMask.data() + i);
    }

    return out;
}

CloudEvaluation EvaluateCloudForcing(bool is_ocean,
                                     double temp_c,
                                     double wind_conv_s,
                                     double tidal_mu,
                                     const RadiationParams& rad) noexcept
{
    const double tempK = temp_c + k_KelvinOffset;
    const double warmth = SmoothStep(245.0, 295.0, tempK) * rad.RelHumidity;
    double cloudFrac = 0.0;
    double cloudAlbedo = k_CloudAlbedoRotating;

    if (rad.LockedToStar)
    {
        const double mu = std::clamp(tidal_mu, 0.0, 1.0);
        const double muPow = std::pow(mu, 0.65);
        const double bgCloud = 0.12 + 0.18 * warmth;
        const double subCloud = (0.12 + 0.72 * rad.SlowRotatorCloudDeck) * muPow * warmth;
        cloudFrac = std::clamp(bgCloud + subCloud, 0.05, 0.92);
        cloudAlbedo = k_CloudAlbedoLockedFast + k_CloudAlbedoLockedSlowDelta * rad.SlowRotatorCloudDeck;
    }
    else
    {
        const double convNorm = std::clamp(wind_conv_s * 1.5e5, -1.0, 1.0);
        const double oceanBias = is_ocean ? 0.10 : 0.0;
        cloudFrac = std::clamp(0.32 + 0.24 * warmth + 0.16 * convNorm + oceanBias, 0.10, 0.88);
        cloudAlbedo = k_CloudAlbedoRotating;
    }

    if (is_ocean && temp_c >= rad.SeaIceFreezeC)
    {
        cloudAlbedo = std::clamp(cloudAlbedo + rad.MarineSulfateAlbedoDelta, 0.05, 0.92);
    }

    const double cloudLw = CloudLwTrappingScalar(cloudFrac, tempK, rad.CloudLwMaxWM2);
    return CloudEvaluation{ cloudFrac, cloudAlbedo, cloudLw };
}

void EvaluateNetOlrAndBeffBatch(std::span<const float> temp_c,
                                std::span<const float> cloud_frac_mean,
                                const RadiationParams& rad,
                                std::span<float> out_olr_net_w_m2,
                                std::span<float> out_beff_w_m2_k) noexcept
{
    const size_t n = temp_c.size();
    const math::FloatVector8 vKelvin = math::FloatVector8::Replicate(static_cast<float>(k_KelvinOffset));
    const math::FloatVector8 vDt = math::FloatVector8::Replicate(static_cast<float>(k_FiniteDiffDtK));
    const math::FloatVector8 vInv2Dt = math::FloatVector8::Replicate(static_cast<float>(0.5 / k_FiniteDiffDtK));
    const math::FloatVector8 vMinT = math::FloatVector8::Replicate(80.0f);
    const math::FloatVector8 vMaxT = math::FloatVector8::Replicate(420.0f);
    const math::FloatVector8 vMinBeff = math::FloatVector8::Replicate(static_cast<float>(k_MinBeffWM2K));
    const math::FloatVector8 vCloudLwMax = math::FloatVector8::Replicate(static_cast<float>(rad.CloudLwMaxWM2));
    const math::FloatVector8 vExtraLw = math::FloatVector8::Replicate(static_cast<float>(rad.ExtraLwForcingWM2));
    const math::FloatVector8 vMinOlr = math::FloatVector8::Replicate(5.0f);

    for (size_t next = 0u; next < n; next += static_cast<size_t>(k_FloatLanes))
    {
        const size_t i = std::min(next, n - static_cast<size_t>(k_FloatLanes));
        const math::FloatVector8 tK = (math::FloatVector8::Load(temp_c.data() + i) + vKelvin)
            .Max(vMinT)
            .Min(vMaxT);
        const math::FloatVector8 cf = math::FloatVector8::Load(cloud_frac_mean.data() + i);

        const math::FloatVector8 olrClr = EvaluateClearSkyOlrVec8(tK, rad);
        const math::FloatVector8 olrLo = EvaluateClearSkyOlrVec8(tK - vDt, rad);
        const math::FloatVector8 olrHi = EvaluateClearSkyOlrVec8(tK + vDt, rad);
        const math::FloatVector8 beff = ((olrHi - olrLo) * vInv2Dt).Max(vMinBeff);

        const math::FloatVector8 cloudLw = CloudLwTrappingVec8(cf, tK, vCloudLwMax);
        const math::FloatVector8 olrNet = (olrClr - cloudLw - vExtraLw).Max(vMinOlr);

        olrNet.Store(out_olr_net_w_m2.data() + i);
        beff.Store(out_beff_w_m2_k.data() + i);
    }
}

void ComputeWindConvergence(const SphereMeshFV& mesh,
                            std::span<const float> wind_east,
                            std::span<const float> wind_north,
                            std::span<float> out_conv_s) noexcept
{
    const size_t n = static_cast<size_t>(mesh.CellCount);

    if (n == 0u || wind_east.size() != n || wind_north.size() != n || out_conv_s.size() != n)
    {
        return;
    }

    // Subtract ring-mean zonal wind (which is analytically divergence-free) before taking discrete FV div
    // so HEALPix polar-cap seam quadrature error on zonal flow vanishes identically.
    const size_t ringCount = static_cast<size_t>(mesh.RingCount);
    std::vector<double> ringSumU(ringCount, 0.0);
    std::vector<int32_t> ringCnt(ringCount, 0);

    for (size_t i = 0u; i < n; ++i)
    {
        const size_t r = static_cast<size_t>(mesh.RingIndex[i]);
        ringSumU[r] += static_cast<double>(wind_east[i]);
        ++ringCnt[r];
    }

    std::vector<float> anomEast(n);

    for (size_t i = 0u; i < n; ++i)
    {
        const size_t r = static_cast<size_t>(mesh.RingIndex[i]);
        const float ringMean = (ringCnt[r] > 0)
            ? static_cast<float>(ringSumU[r] / static_cast<double>(ringCnt[r]))
            : 0.0f;
        anomEast[i] = wind_east[i] - ringMean;
    }

    const float invArea = static_cast<float>(1.0 / std::max(mesh.CellAreaM2, 1.0));
    const math::FloatVector8 vInvArea = math::FloatVector8::Replicate(invArea);
    const math::FloatVector8 vHalf = math::FloatVector8::Replicate(0.5f);
    const math::FloatVector8 vZero = math::FloatVector8::Zero();

    for (size_t next = 0u; next < n; next += static_cast<size_t>(k_FloatLanes))
    {
        const size_t i = std::min(next, n - static_cast<size_t>(k_FloatLanes));
        const math::FloatVector8 u0 = math::FloatVector8::Load(anomEast.data() + i);
        const math::FloatVector8 v0 = math::FloatVector8::Load(wind_north.data() + i);
        const math::FloatVector8 ex0 = math::FloatVector8::Load(mesh.EastX.data() + i);
        const math::FloatVector8 ey0 = math::FloatVector8::Load(mesh.EastY.data() + i);
        const math::FloatVector8 ez0 = math::FloatVector8::Load(mesh.EastZ.data() + i);
        const math::FloatVector8 nx0 = math::FloatVector8::Load(mesh.NorthX.data() + i);
        const math::FloatVector8 ny0 = math::FloatVector8::Load(mesh.NorthY.data() + i);
        const math::FloatVector8 nz0 = math::FloatVector8::Load(mesh.NorthZ.data() + i);

        const math::FloatVector8 w0x = u0.MultiplyAdd(ex0, v0 * nx0);
        const math::FloatVector8 w0y = u0.MultiplyAdd(ey0, v0 * ny0);
        const math::FloatVector8 w0z = u0.MultiplyAdd(ez0, v0 * nz0);
        math::FloatVector8 divSum = vZero;

        for (size_t e = 0u; e < 4u; ++e)
        {
            const math::IntVector8 nb = math::IntVector8::Load(mesh.EdgeNbr[e].data() + i);
            const math::FloatVector8 u1 = math::FloatVector8::Gather(anomEast.data(), nb);
            const math::FloatVector8 v1 = math::FloatVector8::Gather(wind_north.data(), nb);
            const math::FloatVector8 ex1 = math::FloatVector8::Gather(mesh.EastX.data(), nb);
            const math::FloatVector8 ey1 = math::FloatVector8::Gather(mesh.EastY.data(), nb);
            const math::FloatVector8 ez1 = math::FloatVector8::Gather(mesh.EastZ.data(), nb);
            const math::FloatVector8 nx1 = math::FloatVector8::Gather(mesh.NorthX.data(), nb);
            const math::FloatVector8 ny1 = math::FloatVector8::Gather(mesh.NorthY.data(), nb);
            const math::FloatVector8 nz1 = math::FloatVector8::Gather(mesh.NorthZ.data(), nb);

            const math::FloatVector8 w1x = u1.MultiplyAdd(ex1, v1 * nx1);
            const math::FloatVector8 w1y = u1.MultiplyAdd(ey1, v1 * ny1);
            const math::FloatVector8 w1z = u1.MultiplyAdd(ez1, v1 * nz1);

            const math::FloatVector8 enx = math::FloatVector8::Load(mesh.EdgeNormX[e].data() + i);
            const math::FloatVector8 eny = math::FloatVector8::Load(mesh.EdgeNormY[e].data() + i);
            const math::FloatVector8 enz = math::FloatVector8::Load(mesh.EdgeNormZ[e].data() + i);
            const math::FloatVector8 len = math::FloatVector8::Load(mesh.EdgeLenM[e].data() + i);

            const math::FloatVector8 midX = vHalf * (w0x + w1x);
            const math::FloatVector8 midY = vHalf * (w0y + w1y);
            const math::FloatVector8 midZ = vHalf * (w0z + w1z);
            const math::FloatVector8 flux = midX.MultiplyAdd(enx, midY.MultiplyAdd(eny, midZ * enz));
            divSum = flux.MultiplyAdd(len, divSum);
        }

        // Convergence is -div(u).
        (-(divSum * vInvArea)).Store(out_conv_s.data() + i);
    }
}

void UpdateRadiationAlbedoAndClouds(const SphereMeshFV& mesh,
                                    const ClimateMask& mask,
                                    const RadiationParams& rad,
                                    std::span<const float> temp_monthly_c,
                                    std::span<const float> wind_conv_s,
                                    std::span<const float> tidal_q,
                                    double relax,
                                    std::span<float> io_albedo_monthly,
                                    std::span<float> out_sea_ice_frac,
                                    std::span<float> out_cloud_frac_mean,
                                    double& out_mean_ice_frac) noexcept
{
    const size_t n = static_cast<size_t>(mesh.CellCount);
    const math::FloatVector8 vZero = math::FloatVector8::Zero();
    const math::FloatVector8 vOne = math::FloatVector8::Replicate(1.0f);
    const math::FloatVector8 vRelax = math::FloatVector8::Replicate(static_cast<float>(relax));
    const math::FloatVector8 vKelvin = math::FloatVector8::Replicate(static_cast<float>(k_KelvinOffset));
    const math::FloatVector8 vSeaFreeze = math::FloatVector8::Replicate(static_cast<float>(rad.SeaIceFreezeC));
    const math::FloatVector8 vLandFreeze = math::FloatVector8::Replicate(static_cast<float>(rad.LandFreezeC));
    const math::FloatVector8 vOceanAlb = math::FloatVector8::Replicate(static_cast<float>(rad.ClearSkyAlbedos.Ocean));
    const math::FloatVector8 vLandAlb = math::FloatVector8::Replicate(static_cast<float>(rad.ClearSkyAlbedos.Land));
    const math::FloatVector8 vBlueIce = math::FloatVector8::Replicate(static_cast<float>(rad.ClearSkyAlbedos.BlueIce));
    const math::FloatVector8 vSnow = math::FloatVector8::Replicate(static_cast<float>(rad.ClearSkyAlbedos.Snow));
    const math::FloatVector8 vIceMPerDeg = math::FloatVector8::Replicate(static_cast<float>(k_IceMetersPerDegCold));
    const math::FloatVector8 vNegInvIceH = math::FloatVector8::Replicate(static_cast<float>(-1.0 / k_IceThicknessScaleM));
    const math::FloatVector8 vSnowLo = math::FloatVector8::Replicate(0.15f);
    const math::FloatVector8 vSnowHi = math::FloatVector8::Replicate(0.90f);
    const math::FloatVector8 vLandSeasonal = (vBlueIce + vSnow) * math::FloatVector8::Replicate(0.5f);
    const math::FloatVector8 vLandGlacLo = math::FloatVector8::Replicate(static_cast<float>(k_LandGlacierLoC));
    const math::FloatVector8 vLandGlacHi = math::FloatVector8::Replicate(static_cast<float>(k_LandGlacierHiC));
    const math::FloatVector8 vNegInvBareSnowT =
        math::FloatVector8::Replicate(static_cast<float>(-1.0 / k_BareLandSnowTempScaleC));
    const math::FloatVector8 vNegInvCanopySnowT =
        math::FloatVector8::Replicate(static_cast<float>(-1.0 / k_CanopyLandSnowTempScaleC));
    const math::FloatVector8 vStarLandScale = math::FloatVector8::Replicate(static_cast<float>(rad.StarLandScale));
    const math::FloatVector8 vLandMin = math::FloatVector8::Replicate(0.05f);
    const math::FloatVector8 vLandMax = math::FloatVector8::Replicate(0.85f);
    const bool hasLandOverride = (mask.LandAlbedoOverride.size() == n);
    const bool hasBareLand = (mask.BareLandAlbedo.size() == n);
    const bool hasCanopyMask = (mask.CanopySnowMask.size() == n);
    const math::FloatVector8 vWarmLo = math::FloatVector8::Replicate(245.0f);
    const math::FloatVector8 vWarmHi = math::FloatVector8::Replicate(295.0f);
    const math::FloatVector8 vRh = math::FloatVector8::Replicate(static_cast<float>(rad.RelHumidity));
    const math::FloatVector8 vAeroTrans = math::FloatVector8::Replicate(static_cast<float>(rad.AerosolSwTransmittance));
    const math::FloatVector8 vSulfateDelta = math::FloatVector8::Replicate(static_cast<float>(rad.MarineSulfateAlbedoDelta));
    const math::FloatVector8 vInv12 = math::FloatVector8::Replicate(1.0f / 12.0f);
    const math::FloatVector8 vInvMaxTidalQ = math::FloatVector8::Replicate(static_cast<float>(rad.InvMaxTidalQ));
    const math::FloatVector8 vSlowDeck = math::FloatVector8::Replicate(static_cast<float>(rad.SlowRotatorCloudDeck));
    const math::FloatVector8 vLockedSubCoeff = math::FloatVector8::Replicate(
        static_cast<float>(0.12 + 0.72 * rad.SlowRotatorCloudDeck));
    const math::FloatVector8 vLockedCldAlb = math::FloatVector8::Replicate(
        static_cast<float>(k_CloudAlbedoLockedFast + k_CloudAlbedoLockedSlowDelta * rad.SlowRotatorCloudDeck));
    const math::FloatVector8 vRotCldAlb = math::FloatVector8::Replicate(static_cast<float>(k_CloudAlbedoRotating));
    const math::FloatVector8 vMuExp = math::FloatVector8::Replicate(0.65f);
    const math::FloatVector8 vConvScale = math::FloatVector8::Replicate(1.5e5f);
    const math::FloatVector8 vNegOne = math::FloatVector8::Replicate(-1.0f);
    const math::FloatVector8 vMinCld = math::FloatVector8::Replicate(rad.LockedToStar ? 0.05f : 0.10f);
    const math::FloatVector8 vMaxCld = math::FloatVector8::Replicate(rad.LockedToStar ? 0.92f : 0.88f);
    const math::FloatVector8 vAlbMin = math::FloatVector8::Replicate(0.05f);
    const math::FloatVector8 vAlbMax = math::FloatVector8::Replicate(0.95f);
    const math::FloatVector8 vCldAlbMax = math::FloatVector8::Replicate(0.92f);

    (void)vSlowDeck;
    const bool hasTidalQ = rad.LockedToStar && (tidal_q.size() == n);
    double totalIceMonths = 0.0;

    for (size_t i = 0u; i < n; i += static_cast<size_t>(k_FloatLanes))
    {
        const math::VectorMask8 isOcean = math::VectorMask8::LoadBytes(mask.ConnectedOcean.data() + i);
        const math::FloatVector8 freezeC = math::Select(isOcean, vLandFreeze, vSeaFreeze);
        math::FloatVector8 cellLandAlb = vLandAlb;

        if (hasLandOverride)
        {
            cellLandAlb = math::FloatVector8::Load(mask.LandAlbedoOverride.data() + i).Max(vLandMin).Min(vLandMax);
        }
        else if (hasBareLand)
        {
            cellLandAlb = (math::FloatVector8::Load(mask.BareLandAlbedo.data() + i) * vStarLandScale)
                .Max(vLandMin)
                .Min(vLandMax);
        }

        const math::FloatVector8 cellCanopyMask = hasCanopyMask
            ? math::FloatVector8::Load(mask.CanopySnowMask.data() + i).Max(vZero).Min(vOne)
            : vZero;
        const math::FloatVector8 iceFreeAlb = math::Select(isOcean, cellLandAlb, vOceanAlb);
        const math::FloatVector8 convNorm = (math::FloatVector8::Load(wind_conv_s.data() + i) * vConvScale)
            .Max(vNegOne)
            .Min(vOne);
        const math::FloatVector8 oceanBias = math::Select(isOcean, vZero, math::FloatVector8::Replicate(0.10f));
        math::FloatVector8 muPow = vZero;

        if (hasTidalQ)
        {
            const math::FloatVector8 mu = (math::FloatVector8::Load(tidal_q.data() + i) * vInvMaxTidalQ)
                .Max(vZero)
                .Min(vOne);
            const math::VectorMask8 posMu = mu.CompareGreater(math::FloatVector8::Replicate(1.0e-6f));
            muPow = math::Select(posMu, vZero, PowVec8(mu.Max(math::FloatVector8::Replicate(1.0e-6f)), vMuExp));
        }

        math::FloatVector8 iceMonths = vZero;
        math::FloatVector8 cloudSum = vZero;

        for (size_t m = 0u; m < static_cast<size_t>(k_MonthCount); ++m)
        {
            const size_t idx = m * n + i;
            const math::FloatVector8 tC = math::FloatVector8::Load(temp_monthly_c.data() + idx);
            const math::VectorMask8 frozen = tC.CompareLess(freezeC);

            // Shields2013 + Bhatnagar2026 Eq. 3 sea ice & canopy/terrain-masked land snowpack albedo.
            const math::FloatVector8 coldDeg = (freezeC - tC).Max(vZero);
            const math::FloatVector8 hIce = coldDeg * vIceMPerDeg;
            const math::FloatVector8 snowFrac = SmoothStepVec8(vSnowLo, vSnowHi, hIce);
            const math::FloatVector8 aMaxOcean = vBlueIce + snowFrac * (vSnow - vBlueIce);
            const math::FloatVector8 oceanBlend = vOne - ExpVec8(hIce * vNegInvIceH);
            const math::FloatVector8 oceanFrozenAlb = iceFreeAlb + (aMaxOcean - iceFreeAlb) * oceanBlend;

            const math::FloatVector8 bareBlend = vOne - ExpVec8(coldDeg * vNegInvBareSnowT);
            const math::FloatVector8 bareSnowAlb = iceFreeAlb + (vSnow - iceFreeAlb) * bareBlend;

            const math::FloatVector8 glacierFrac = SmoothStepVec8(vLandGlacLo, vLandGlacHi, coldDeg);
            const math::FloatVector8 aMaxLand = vLandSeasonal + glacierFrac * (vSnow - vLandSeasonal);
            const math::FloatVector8 canopyBlend = vOne - ExpVec8(coldDeg * vNegInvCanopySnowT);
            const math::FloatVector8 canopySnowAlb = iceFreeAlb + (aMaxLand - iceFreeAlb) * canopyBlend;

            const math::FloatVector8 landFrozenAlb = bareSnowAlb + cellCanopyMask * (canopySnowAlb - bareSnowAlb);

            const math::FloatVector8 frozenAlb = math::Select(isOcean, landFrozenAlb, oceanFrozenAlb);
            const math::FloatVector8 clearAlb = math::Select(frozen, iceFreeAlb, frozenAlb);

            // Dynamical cloud fraction & cloud-top albedo.
            const math::FloatVector8 tK = tC + vKelvin;
            const math::FloatVector8 warmth = SmoothStepVec8(vWarmLo, vWarmHi, tK) * vRh;
            math::FloatVector8 cloudFrac = vZero;
            math::FloatVector8 cloudAlb = vRotCldAlb;

            if (rad.LockedToStar)
            {
                const math::FloatVector8 bgCloud = math::FloatVector8::Replicate(0.12f)
                    + math::FloatVector8::Replicate(0.18f) * warmth;
                const math::FloatVector8 subCloud = vLockedSubCoeff * muPow * warmth;
                cloudFrac = (bgCloud + subCloud).Max(vMinCld).Min(vMaxCld);
                cloudAlb = vLockedCldAlb;
            }
            else
            {
                cloudFrac = (math::FloatVector8::Replicate(0.32f)
                    + math::FloatVector8::Replicate(0.24f) * warmth
                    + math::FloatVector8::Replicate(0.16f) * convNorm
                    + oceanBias).Max(vMinCld).Min(vMaxCld);
            }

            const math::VectorMask8 iceFreeOcean = isOcean & (~frozen);
            const math::FloatVector8 sulfateAlb = (cloudAlb + vSulfateDelta).Max(vAlbMin).Min(vCldAlbMax);
            const math::FloatVector8 effCloudAlb = math::Select(iceFreeOcean, cloudAlb, sulfateAlb);

            // TOA planetary albedo (clear-sky + clouds) with stratospheric aerosol SW attenuation.
            const math::FloatVector8 toaRaw = clearAlb + cloudFrac * (effCloudAlb - clearAlb);
            const math::FloatVector8 targetAlb = (vOne - (vOne - toaRaw) * vAeroTrans).Max(vAlbMin).Min(vAlbMax);

            const math::FloatVector8 curAlb = math::FloatVector8::Load(io_albedo_monthly.data() + idx);
            vRelax.MultiplyAdd(targetAlb - curAlb, curAlb).Store(io_albedo_monthly.data() + idx);

            const math::FloatVector8 vHalfRamp = math::FloatVector8::Replicate(0.25f);
            const math::FloatVector8 iceConc = vOne - SmoothStepVec8(freezeC - vHalfRamp, freezeC + vHalfRamp, tC);
            iceMonths = iceMonths + iceConc;
            cloudSum = cloudSum + cloudFrac;
        }

        math::Select(isOcean, vZero, iceMonths * vInv12).Store(out_sea_ice_frac.data() + i);
        (cloudSum * vInv12).Store(out_cloud_frac_mean.data() + i);
        totalIceMonths += SumLanes(iceMonths);
    }

    out_mean_ice_frac = totalIceMonths / (static_cast<double>(k_MonthCount) * static_cast<double>(n));
}

namespace
{
    const std::array<SpectralBand, k_BandCount>& GetSpectralBands() noexcept
    {
        static const std::array<SpectralBand, k_BandCount> k_Bands = []() noexcept
        {
            std::array<SpectralBand, k_BandCount> bands{};

            for (int32_t k = 0; k < k_BandCount; ++k)
            {
                const size_t sk = static_cast<size_t>(k);
                const double lo = static_cast<double>(k_BandEdges[sk]);
                const double hi = static_cast<double>(k_BandEdges[sk + 1u]);
                const double nu = 0.5 * (lo + hi);
                const double dnu = hi - lo;
                const double kappaCo2 = k_KjlKappaCo2 * std::exp(-std::abs(nu - k_KjlNuCo2) / k_KjlLnuCo2);
                const double kappaH2o = k_KjlKappaRot * std::exp(-std::abs(nu - k_KjlNuRot) / k_KjlLnuRot)
                    + k_KjlKappaVr * std::exp(-std::abs(nu - k_KjlNuVr) / k_KjlLnuVr);

                bands[sk] = SpectralBand
                {
                    .Nu = static_cast<float>(nu),
                    .Dnu = static_cast<float>(dnu),
                    .C1Nu3Dnu = static_cast<float>(k_PlanckC1 * nu * nu * nu * dnu),
                    .C2Nu = static_cast<float>(k_PlanckC2 * nu),
                    .LnKappaCo2 = static_cast<float>(std::log(std::max(kappaCo2, 1.0e-30))),
                    .LnKappaH2o = static_cast<float>(std::log(std::max(kappaH2o, 1.0e-30))),
                };
            }

            return bands;
        }();

        return k_Bands;
    }

    double SmoothStep(double edge0, double edge1, double x) noexcept
    {
        const double t = std::clamp((x - edge0) / std::max(edge1 - edge0, 1.0e-12), 0.0, 1.0);
        return t * t * (3.0 - 2.0 * t);
    }

    math::FloatVector8 SmoothStepVec8(math::FloatVector8 edge0,
                                      math::FloatVector8 edge1,
                                      math::FloatVector8 x) noexcept
    {
        const math::FloatVector8 vZero = math::FloatVector8::Zero();
        const math::FloatVector8 vOne = math::FloatVector8::Replicate(1.0f);
        const math::FloatVector8 t = ((x - edge0) / (edge1 - edge0)).Max(vZero).Min(vOne);
        return t * t * (math::FloatVector8::Replicate(3.0f) - math::FloatVector8::Replicate(2.0f) * t);
    }

    math::FloatVector8 Exp2Vec8(math::FloatVector8 x) noexcept
    {
        const math::FloatVector8 xClamped = x.Max(math::FloatVector8::Replicate(-60.0f))
            .Min(math::FloatVector8::Replicate(60.0f));
        const math::FloatVector8 kFloat = xClamped.RoundHalfAway();
        const math::FloatVector8 frac = xClamped - kFloat;
        const math::FloatVector8 r = frac * math::FloatVector8::Replicate(0.69314718056f);

        // Degree-6 Horner polynomial for exp(r) on [-0.35, 0.35] (< 1.5e-7 error).
        math::FloatVector8 poly = math::FloatVector8::Replicate(1.0f / 720.0f);
        poly = poly.MultiplyAdd(r, math::FloatVector8::Replicate(1.0f / 120.0f));
        poly = poly.MultiplyAdd(r, math::FloatVector8::Replicate(1.0f / 24.0f));
        poly = poly.MultiplyAdd(r, math::FloatVector8::Replicate(1.0f / 6.0f));
        poly = poly.MultiplyAdd(r, math::FloatVector8::Replicate(0.5f));
        poly = poly.MultiplyAdd(r, math::FloatVector8::Replicate(1.0f));
        poly = poly.MultiplyAdd(r, math::FloatVector8::Replicate(1.0f));

        // Exact power-of-2 scaling via 6 branchless bit-mask Selects (zero divides, zero scalar ping-pong).
        const math::IntVector8 kInt = kFloat.ToInt();
        const math::IntVector8 iZero = math::IntVector8::Zero();
        const math::VectorMask8 isNeg = kInt.CompareLess(iZero);
        const math::IntVector8 absK = math::Select(isNeg, kInt, iZero - kInt);

        const math::FloatVector8 vOne = math::FloatVector8::Replicate(1.0f);
        const math::FloatVector8 b0 = math::Select(isNeg,
                                                   math::FloatVector8::Replicate(2.0f),
                                                   math::FloatVector8::Replicate(0.5f));
        const math::FloatVector8 b1 = math::Select(isNeg,
                                                   math::FloatVector8::Replicate(4.0f),
                                                   math::FloatVector8::Replicate(0.25f));
        const math::FloatVector8 b2 = math::Select(isNeg,
                                                   math::FloatVector8::Replicate(16.0f),
                                                   math::FloatVector8::Replicate(0.0625f));
        const math::FloatVector8 b3 = math::Select(isNeg,
                                                   math::FloatVector8::Replicate(256.0f),
                                                   math::FloatVector8::Replicate(1.0f / 256.0f));
        const math::FloatVector8 b4 = math::Select(isNeg,
                                                   math::FloatVector8::Replicate(65536.0f),
                                                   math::FloatVector8::Replicate(1.0f / 65536.0f));
        const math::FloatVector8 b5 = math::Select(isNeg,
                                                   math::FloatVector8::Replicate(4294967296.0f),
                                                   math::FloatVector8::Replicate(1.0f / 4294967296.0f));

        math::FloatVector8 scale = math::Select((absK & math::IntVector8::Replicate(1)).CompareNotEqual(iZero), vOne, b0);
        scale = scale * math::Select((absK & math::IntVector8::Replicate(2)).CompareNotEqual(iZero), vOne, b1);
        scale = scale * math::Select((absK & math::IntVector8::Replicate(4)).CompareNotEqual(iZero), vOne, b2);
        scale = scale * math::Select((absK & math::IntVector8::Replicate(8)).CompareNotEqual(iZero), vOne, b3);
        scale = scale * math::Select((absK & math::IntVector8::Replicate(16)).CompareNotEqual(iZero), vOne, b4);
        scale = scale * math::Select((absK & math::IntVector8::Replicate(32)).CompareNotEqual(iZero), vOne, b5);

        return poly * scale;
    }

    math::FloatVector8 ExpVec8(math::FloatVector8 x) noexcept
    {
        return Exp2Vec8(x * math::FloatVector8::Replicate(1.44269504089f));
    }

    math::FloatVector8 PowVec8(math::FloatVector8 base, math::FloatVector8 exponent) noexcept
    {
        return Exp2Vec8(exponent * base.Log2());
    }

    double ComputeMoistGammaLr(double /*temp_k*/, const RadiationParams& rad) noexcept
    {
        return rad.BulkGammaLr;
    }

    double EvaluateKjl23RawScalar(double temp_k, double gamma_lr, const RadiationParams& rad) noexcept
    {
        const std::array<SpectralBand, k_BandCount>& bands = GetSpectralBands();
        const double safeGamma = std::max(gamma_lr, 1.0e-4);
        const double tauCo2Base = std::max(rad.TauCo2Scale * rad.Co2MassMixingRatio, 1.0e-30);
        const double lnTauCo2Base = std::log(tauCo2Base);
        const double denomH2o = 1.0 + k_KjlGammaWv * safeGamma;
        const double h2oExp = safeGamma / denomH2o;
        const double tauH2oRh = std::max(rad.TauH2oScale * rad.RelHumidity, 1.0e-30);
        const double lnH2oBase = std::log(denomH2o) - std::log(tauH2oRh);
        const double tsRatio = temp_k / k_KjlT0;
        const double tsH2oFactor = k_KjlT0 * std::pow(tsRatio, 1.0 / denomH2o);
        const double tauH2oTsBase = (tauH2oRh / denomH2o) * std::pow(tsRatio, k_KjlGammaWv);

        const double cntPower = 2.0 * k_KjlGammaWv - k_KjlContinuumA;
        const double cntDenom = std::max(rad.TauCntScale * rad.RelHumidity * rad.RelHumidity, 1.0e-12);
        const double cntArg = (cntPower * safeGamma) / cntDenom;
        const double tCnt = k_KjlT0 * std::pow(cntArg, 1.0 / cntPower);
        const double tauCntSfc = (cntDenom / (cntPower * safeGamma)) * std::pow(tsRatio, cntPower);
        const double tCap = std::min(temp_k, tCnt);

        double olr = 0.0;

        for (int32_t k = 0; k < k_BandCount; ++k)
        {
            const SpectralBand& band = bands[static_cast<size_t>(k)];
            const double lnTauCo2 = std::max(lnTauCo2Base + static_cast<double>(band.LnKappaCo2), 0.0);
            const double tCo2 = temp_k * std::exp(-0.5 * safeGamma * lnTauCo2);
            const double lnRatioH2o = lnH2oBase - static_cast<double>(band.LnKappaH2o);
            const double tH2o = tsH2oFactor * std::exp(h2oExp * lnRatioH2o);
            const double tAtm = std::max(k_KjlTstrat, std::min(tCap, std::min(tCo2, tH2o)));

            const double tauCo2Band = std::exp(std::min(lnTauCo2Base + static_cast<double>(band.LnKappaCo2), 20.0));
            const double tauH2oBand = tauH2oTsBase * std::exp(std::min(static_cast<double>(band.LnKappaH2o), 20.0));
            const double tauTot = std::min(tauCo2Band + tauH2oBand + tauCntSfc, 20.0);
            const double transGas = std::exp(-tauTot);
            const double tTrop = std::max(k_KjlTstrat, 0.85 * temp_k);

            const double xSfc = std::min(static_cast<double>(band.C2Nu) / temp_k, 60.0);
            const double xTrop = std::min(static_cast<double>(band.C2Nu) / tTrop, 60.0);
            const double xAtm = std::min(static_cast<double>(band.C2Nu) / tAtm, 60.0);
            const double fSfc = static_cast<double>(band.C1Nu3Dnu) / std::max(std::exp(xSfc) - 1.0, 1.0e-12);
            const double fTrop = static_cast<double>(band.C1Nu3Dnu) / std::max(std::exp(xTrop) - 1.0, 1.0e-12);
            const double fAtm = static_cast<double>(band.C1Nu3Dnu) / std::max(std::exp(xAtm) - 1.0, 1.0e-12);
            const double fWindow = k_KjlCSurf * fSfc + (1.0 - k_KjlCSurf) * fTrop;
            olr += transGas * fWindow + (1.0 - transGas) * fAtm;
        }

        return olr;
    }

    double EvaluateClearSkyOlrScalarInternal(double temp_k,
                                             double gamma_lr,
                                             const RadiationParams& rad) noexcept
    {
        const double t2 = temp_k * temp_k;
        const double olrGrey = rad.GreyFloorEmissivity * k_StefanBoltzmann * t2 * t2;
        const double wT = SmoothStep(k_FloorColdLowK, k_FloorColdHighK, temp_k);
        const double wGamma = SmoothStep(0.0, k_FloorGammaHigh, gamma_lr);
        const double w = wT * wGamma;

        if (w <= 0.0)
        {
            return olrGrey;
        }

        const double olrKjl = EvaluateKjl23RawScalar(temp_k, gamma_lr, rad);
        return olrGrey + w * (olrKjl - olrGrey);
    }

    math::FloatVector8 EvaluateClearSkyOlrVec8(math::FloatVector8 temp_k,
                                               const RadiationParams& rad) noexcept
    {
        const std::array<SpectralBand, k_BandCount>& bands = GetSpectralBands();
        const math::FloatVector8 gamma = math::FloatVector8::Replicate(static_cast<float>(rad.BulkGammaLr));
        const math::FloatVector8 safeGamma = gamma.Max(math::FloatVector8::Replicate(1.0e-4f));

        const math::FloatVector8 vZero = math::FloatVector8::Zero();
        const math::FloatVector8 vOne = math::FloatVector8::Replicate(1.0f);
        const math::FloatVector8 vT0 = math::FloatVector8::Replicate(static_cast<float>(k_KjlT0));
        const math::FloatVector8 vInvT0 = math::FloatVector8::Replicate(static_cast<float>(1.0 / k_KjlT0));
        const math::FloatVector8 vTstrat = math::FloatVector8::Replicate(static_cast<float>(k_KjlTstrat));
        const math::FloatVector8 vGammaWv = math::FloatVector8::Replicate(static_cast<float>(k_KjlGammaWv));
        const math::FloatVector8 vLn2 = math::FloatVector8::Replicate(0.69314718056f);

        const math::FloatVector8 vLnTauCo2Base = math::FloatVector8::Replicate(
            static_cast<float>(std::log(std::max(rad.TauCo2Scale * rad.Co2MassMixingRatio, 1.0e-30))));
        const math::FloatVector8 denomH2o = vOne + vGammaWv * safeGamma;
        const math::FloatVector8 h2oExp = safeGamma / denomH2o;
        const float tauH2oRh = static_cast<float>(std::max(rad.TauH2oScale * rad.RelHumidity, 1.0e-30));
        const math::FloatVector8 lnH2oBase = denomH2o.Log2() * vLn2
            - math::FloatVector8::Replicate(std::log(tauH2oRh));
        const math::FloatVector8 tsRatio = temp_k * vInvT0;
        const math::FloatVector8 tsH2oFactor = vT0 * PowVec8(tsRatio, vOne / denomH2o);
        const math::FloatVector8 tauH2oTsBase = (math::FloatVector8::Replicate(tauH2oRh) / denomH2o)
            * PowVec8(tsRatio, vGammaWv);

        const float cntPower = static_cast<float>(2.0 * k_KjlGammaWv - k_KjlContinuumA);
        const float cntDenom = static_cast<float>(
            std::max(rad.TauCntScale * rad.RelHumidity * rad.RelHumidity, 1.0e-12));
        const float invCntDenom = 1.0f / cntDenom;
        const math::FloatVector8 cntArg = safeGamma * math::FloatVector8::Replicate(cntPower * invCntDenom);
        const math::FloatVector8 tCnt = vT0 * PowVec8(cntArg, math::FloatVector8::Replicate(1.0f / cntPower));
        const math::FloatVector8 tauCntSfc = (math::FloatVector8::Replicate(cntDenom / cntPower) / safeGamma)
            * PowVec8(tsRatio, math::FloatVector8::Replicate(cntPower));
        const math::FloatVector8 tCap = temp_k.Min(tCnt);
        const math::FloatVector8 negHalfGamma = math::FloatVector8::Replicate(-0.5f) * safeGamma;

        const math::FloatVector8 vMaxTau = math::FloatVector8::Replicate(20.0f);
        const math::FloatVector8 vMaxExp = math::FloatVector8::Replicate(60.0f);
        const math::FloatVector8 vMinDenom = math::FloatVector8::Replicate(1.0e-12f);
        math::FloatVector8 olrKjl = vZero;

        for (int32_t k = 0; k < k_BandCount; ++k)
        {
            const SpectralBand& band = bands[static_cast<size_t>(k)];
            const math::FloatVector8 lnTauCo2Raw = vLnTauCo2Base + math::FloatVector8::Replicate(band.LnKappaCo2);
            const math::FloatVector8 lnTauCo2 = lnTauCo2Raw.Max(vZero);
            const math::FloatVector8 tCo2 = temp_k * ExpVec8(negHalfGamma * lnTauCo2);
            const math::FloatVector8 lnRatioH2o = lnH2oBase - math::FloatVector8::Replicate(band.LnKappaH2o);
            const math::FloatVector8 tH2o = tsH2oFactor * ExpVec8(h2oExp * lnRatioH2o);
            const math::FloatVector8 tAtm = tCap.Min(tCo2.Min(tH2o)).Max(vTstrat);

            const math::FloatVector8 tauCo2Band = ExpVec8(lnTauCo2Raw.Min(vMaxTau));
            const math::FloatVector8 tauH2oBand = tauH2oTsBase
                * math::FloatVector8::Replicate(std::exp(std::min(band.LnKappaH2o, 20.0f)));
            const math::FloatVector8 tauTot = (tauCo2Band + tauH2oBand + tauCntSfc).Min(vMaxTau);
            const math::FloatVector8 transGas = ExpVec8(-tauTot);
            const math::FloatVector8 tTrop = (temp_k * math::FloatVector8::Replicate(0.85f)).Max(vTstrat);

            const math::FloatVector8 vC1 = math::FloatVector8::Replicate(band.C1Nu3Dnu);
            const math::FloatVector8 vC2 = math::FloatVector8::Replicate(band.C2Nu);
            const math::FloatVector8 vCSurf = math::FloatVector8::Replicate(static_cast<float>(k_KjlCSurf));
            const math::FloatVector8 xSfc = (vC2 / temp_k).Min(vMaxExp);
            const math::FloatVector8 xTrop = (vC2 / tTrop).Min(vMaxExp);
            const math::FloatVector8 xAtm = (vC2 / tAtm).Min(vMaxExp);
            const math::FloatVector8 fSfc = vC1 / (ExpVec8(xSfc) - vOne).Max(vMinDenom);
            const math::FloatVector8 fTrop = vC1 / (ExpVec8(xTrop) - vOne).Max(vMinDenom);
            const math::FloatVector8 fAtm = vC1 / (ExpVec8(xAtm) - vOne).Max(vMinDenom);
            const math::FloatVector8 fWindow = vCSurf.MultiplyAdd(fSfc - fTrop, fTrop);
            olrKjl = olrKjl + transGas.MultiplyAdd(fWindow - fAtm, fAtm);
        }

        const math::FloatVector8 t2 = temp_k * temp_k;
        const math::FloatVector8 olrGrey = math::FloatVector8::Replicate(
            static_cast<float>(rad.GreyFloorEmissivity * k_StefanBoltzmann)) * t2 * t2;
        const math::FloatVector8 wT = SmoothStepVec8(
            math::FloatVector8::Replicate(static_cast<float>(k_FloorColdLowK)),
            math::FloatVector8::Replicate(static_cast<float>(k_FloorColdHighK)),
            temp_k);
        const math::FloatVector8 wGamma = SmoothStepVec8(
            vZero,
            math::FloatVector8::Replicate(static_cast<float>(k_FloorGammaHigh)),
            gamma);
        const math::FloatVector8 w = wT * wGamma;

        return olrGrey + w * (olrKjl - olrGrey);
    }

    double CloudLwTrappingScalar(double cloud_frac, double temp_k, double cloud_lw_max) noexcept
    {
        const double warmWeight = SmoothStep(220.0, 275.0, temp_k);
        return cloud_frac * cloud_lw_max * warmWeight;
    }

    math::FloatVector8 CloudLwTrappingVec8(math::FloatVector8 cloud_frac,
                                           math::FloatVector8 temp_k,
                                           math::FloatVector8 cloud_lw_max) noexcept
    {
        const math::FloatVector8 warmWeight = SmoothStepVec8(
            math::FloatVector8::Replicate(220.0f),
            math::FloatVector8::Replicate(275.0f),
            temp_k);
        return cloud_frac * cloud_lw_max * warmWeight;
    }

    double SumLanes(math::FloatVector8 value) noexcept
    {
        return static_cast<double>(value.HorizontalSum());
    }
}
}
