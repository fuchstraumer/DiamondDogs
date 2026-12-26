#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_ANALYTIC_RADIATION_HPP
#define DIAMOND_DOGS_PLANET_GEN_ANALYTIC_RADIATION_HPP
#include "ClimateConstants.hpp"
#include "ClimateTypes.hpp"
#include <span>

namespace planet::climate
{
/** Host-precomputed radiative, albedo, cloud, and geoengineering parameters shared by CPU and GPU. */
struct RadiationParams
{
    ShieldsClearSkyAlbedos ClearSkyAlbedos{};
    double SurfacePressurePa{ 101325.0 };
    double GravityMS2{ 9.82 };
    double GasConstantRd{ 287.0 };
    double SpecificHeatCp{ 1004.5 };
    double WaterAirMolarRatio{ 0.622 };
    double BulkGammaLr{ 0.19 };
    double Co2MassMixingRatio{ 6.08e-4 };
    double RelHumidity{ 0.8 };
    double TauCo2Scale{ 0.0 };
    double TauH2oScale{ 0.0 };
    double TauCntScale{ 0.0 };
    double GreyFloorEmissivity{ 0.85 };
    double ExtraLwForcingWM2{ 0.0 };
    double AerosolSwTransmittance{ 1.0 };
    double MarineSulfateAlbedoDelta{ 0.0 };
    double CloudLwMaxWM2{ 44.0 };
    double SlowRotatorCloudDeck{ 0.0 };
    double SeaIceFreezeC{ -1.8 };
    double LandFreezeC{ 0.0 };
    double StarLandScale{ 1.0 };
    double InvMaxTidalQ{ 1.0 };
    double ObliquityRad{ 0.40928 };
    double LapseRateKPerKm{ 6.5 };
    double ScaleHeightKm{ 8.4 };
    bool LockedToStar{ false };
};

/** Clear-sky OLR and positive tangent feedback slope B_eff = d(OLR)/dT_s at one column. */
struct OlrEvaluation
{
    double OlrWM2{ 0.0 };
    double BeffWM2K{ 2.0 };
};

/** Cloud fraction, cloud-top albedo, and LW greenhouse trapping at one column. */
struct CloudEvaluation
{
    double CloudFrac{ 0.0 };
    double CloudAlbedo{ 0.0 };
    double CloudLwWM2{ 0.0 };
};

/** Derives immutable radiation, star-color albedo, cloud, and geoengineering parameters for a planet. */
[[nodiscard]] RadiationParams MakeRadiationParams(const ClimateConstants& pc,
                                                  const GenotypeParams& params) noexcept;

/** Computes Shields (2013) Table 2 clear-sky albedos with §4.3 high-CO2 near-IR snow masking. */
[[nodiscard]] ShieldsClearSkyAlbedos ComputeMaskedShieldsAlbedos(double star_temperature_k,
                                                                   double co2_bar,
                                                                   bool use_custom_land,
                                                                   double custom_land_albedo) noexcept;

/** Returns star-adapted broadband photosynthetic canopy albedo vs. star temperature (Kiang et al. 2007). */
[[nodiscard]] double ComputeStarAdaptedPlantAlbedo(double star_temperature_k) noexcept;

/** Evaluates clear-sky ocean TOA albedo at daytime cos(zenith) mu, anchored to Shields (2013) Table 2 at mu = 0.5. */
[[nodiscard]] double EvaluateZenithOceanAlbedo(double shields_ocean_60, double cos_zenith_mu) noexcept;

/** Evaluates clear-sky surface albedo at one column with explicit land albedo and canopy snow-masking factor. */
[[nodiscard]] double EvaluateClearSkySurfaceAlbedo(bool is_ocean,
                                                   double temp_c,
                                                   double land_albedo,
                                                   double canopy_snow_mask,
                                                   const RadiationParams& rad) noexcept;

/** Builds a coupled-biosphere ClimateMask from Pass-1 climate (TempMeanC, AridityIndex) and base rock albedo. */
[[nodiscard]] ClimateMask BuildCoupledBiosphereMask(const ClimateMask& base_mask,
                                                    const ClimateStateM3& pass1_state,
                                                    const RadiationParams& rad,
                                                    const GenotypeParams& params);

/** Resolves per-cell (clear-sky land albedo, canopy snow-mask) pairs shared by CPU EBM and GPU upload. */
void ResolveCellSurfaceProps(const ClimateMask& mask,
                             const RadiationParams& rad,
                             bool use_custom_land,
                             std::span<float> out_land_albedo,
                             std::span<float> out_canopy_snow_mask) noexcept;

/** Evaluates KJL23 direct spectral clear-sky OLR + smooth C1 cold/inversion floor at temp_k. */
[[nodiscard]] OlrEvaluation EvaluateKjl23ClearSkyOlr(double temp_k,
                                                     const RadiationParams& rad) noexcept;

/** Evaluates KJL23 clear-sky OLR with an explicit lapse-rate exponent gamma_lr (tests inversion safety). */
[[nodiscard]] OlrEvaluation EvaluateKjl23ClearSkyOlrWithGamma(double temp_k,
                                                              double gamma_lr,
                                                              const RadiationParams& rad) noexcept;

/** Evaluates KJL23 clear-sky OLR and B_eff for a contiguous array of cell temperatures (SIMD FloatVector8). */
void EvaluateKjl23ClearSkyOlrBatch(std::span<const float> temp_c,
                                   const RadiationParams& rad,
                                   std::span<float> out_olr_w_m2,
                                   std::span<float> out_beff_w_m2_k) noexcept;

/** Evaluates Shields (2013) + Bhatnagar (2026) Eq. 3 clear-sky surface albedo at one column. */
[[nodiscard]] double EvaluateClearSkySurfaceAlbedo(bool is_ocean,
                                                   double temp_c,
                                                   const RadiationParams& rad) noexcept;

/** Evaluates Yang-Cowan-Abbot (2013) / Komacek-Abbot (2019) dynamical cloud fraction, albedo, and LW CRE. */
[[nodiscard]] CloudEvaluation EvaluateCloudForcing(bool is_ocean,
                                                   double temp_c,
                                                   double wind_conv_s,
                                                   double tidal_mu,
                                                   const RadiationParams& rad) noexcept;

/** Evaluates net OLR (clear-sky minus cloud LW CRE and trace-gas/aerosol/extra LW forcing) and B_eff. */
void EvaluateNetOlrAndBeffBatch(std::span<const float> temp_c,
                                std::span<const float> cloud_frac_mean,
                                const RadiationParams& rad,
                                std::span<float> out_olr_net_w_m2,
                                std::span<float> out_beff_w_m2_k) noexcept;

/** Evaluates elevation-aware net OLR and B_eff at T_surf = T_sl - Gamma * z_pos and p_s(z) = p_0 * exp(-z_pos / H). */
void EvaluateNetOlrAndBeffBatchWithElevation(std::span<const float> temp_sl_c,
                                             std::span<const float> elev_km,
                                             std::span<const float> cloud_frac_mean,
                                             const RadiationParams& rad,
                                             std::span<float> out_olr_net_w_m2,
                                             std::span<float> out_beff_w_m2_k) noexcept;

/** Computes 4-edge finite-volume horizontal wind convergence (-div u) in s^-1. */
void ComputeWindConvergence(const SphereMeshFV& mesh,
                            std::span<const float> wind_east,
                            std::span<const float> wind_north,
                            std::span<float> out_conv_s) noexcept;

/** Updates monthly TOA albedo, annual sea-ice fraction, and annual mean cloud fraction on CPU. */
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
                                    double& out_mean_ice_frac) noexcept;
}

#endif // !DIAMOND_DOGS_PLANET_GEN_ANALYTIC_RADIATION_HPP
