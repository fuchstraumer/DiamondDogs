#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_CLIMATE_CONSTANTS_HPP
#define DIAMOND_DOGS_PLANET_GEN_CLIMATE_CONSTANTS_HPP
#include "ClimateTypes.hpp"
#include <span>

namespace planet
{
struct PlanetConstants;
struct PlanetDescriptor;
}

namespace planet::climate
{
/** Broadband clear-sky (Rayleigh-on) planetary albedos interpolated from Shields et al. (2013) Table 2. */
struct ShieldsClearSkyAlbedos
{
    double Snow{ 0.79724 };
    double SnowIce50{ 0.54191 };
    double BlueIce{ 0.29312 };
    double Ocean{ 0.14155 };
    double Land{ 0.38829 };
};

/** Shared LFPM moisture-transport constants used by GPU global moisture and fine-tile downscaling. */
struct LfpmPhysicsConstants
{
    static constexpr double k_GustWindReactionMS = 2.5;
    static constexpr double k_GustWindEvapMS = 3.8;
    static constexpr double k_ArrheniusRefK = 288.0;
    static constexpr double k_ArrheniusSlopeK = 5419.0;
    static constexpr double k_ArrheniusSlopeOverRefSq =
        k_ArrheniusSlopeK / (k_ArrheniusRefK * k_ArrheniusRefK);
    static constexpr double k_BetaMin = 0.5;
    static constexpr double k_BetaMax = 80.0;
};

/** Computes the equilibrium vapour-to-cloud ratio beta0 from condensation, fallout, and reach lengths. */
[[nodiscard]] constexpr double ComputeLfpmBeta0(double l_c_m, double l_f_m, double l_l_m) noexcept
{
    return (1.0 - (l_c_m / l_l_m)) * ((l_l_m / l_f_m) - 1.0);
}

/** Immutable physical constants layered on top of planet::PlanetConstants with temperature-aware derivations. */
struct ClimateConstants
{
    double FluxWPerM2{ 1360.0 };
    double StarTemperatureK{ 5770.0 };
    double YearDays{ 365.25 };
    double Eccentricity{ 0.0 };
    double PerihelionDeg{ 0.0 };
    SpinMode Spin{ SpinMode::Free };
    double RotationRateRadS{ 7.292115e-5 };
    double ObliquityDeg{ 23.45 };
    double MassEarths{ 1.0 };
    double RadiusM{ 6371000.0 };
    double HeatFlowWPerM2{ 0.09 };
    double SurfacePressurePa{ 101325.0 };
    double MolarMassGPerMol{ 28.97 };
    double ExtraGreenhouseWPerM2{ 0.0 };
    double CO2Bar{ 4.0e-4 };
    double CH4Bar{ 0.0 };
    double StratosphericAerosolTau{ 0.0 };
    double MarineSulfateAlbedoDelta{ 0.0 };
    double PlantRecycling{ 0.65 };
    double SeaFreezingC{ -1.8 };
    double WarmSeaDepthM{ 75.0 };
    double WaterEarthOceans{ 1.0 };
    double RelHumidity{ 0.8 };
    FidelityTier Fidelity{ FidelityTier::Standard };

    double MeanInsolationQ{ 0.0 };
    double EquilibriumTempK{ 0.0 };
    double ReferenceTempK{ 0.0 };
    double GravityMS2{ 0.0 };
    double YearSeconds{ 0.0 };
    double MonthSeconds{ 0.0 };
    double OmegaOrbRadS{ 0.0 };
    double GasConstantRd{ 0.0 };
    double SpecificHeatCp{ 0.0 };
    double WaterAirMolarRatio{ 0.0 };
    double ColumnAirMassKgM2{ 0.0 };
    double RhoAirKgM3{ 0.0 };
    double ScaleHeightM{ 0.0 };
    double DryLapseRateKPerKm{ 0.0 };
    double LapseRateKPerKm{ 0.0 };
    double GravityWaveSpeedMS{ 0.0 };
    double RadiativeTimescaleS{ 0.0 };
    double EadyThermalWindCoeff{ 0.0 };
    ShieldsClearSkyAlbedos ClearSkyAlbedos{};
    NonDimNumbers NonDim{};
};

/** Derives all physical climate constants and non-dimensional diagnostics from a PlanetDescriptor. */
[[nodiscard]] ClimateConstants MakeClimateConstants(const planet::PlanetDescriptor& descriptor) noexcept;

/** Layers climate's temperature-aware derivations on top of planet::PlanetConstants. */
[[nodiscard]] ClimateConstants MakeClimateConstants(const planet::PlanetConstants& base) noexcept;

/** Temporary migration bridge deriving ClimateConstants from legacy GenotypeParams. */
[[nodiscard]] ClimateConstants MakeClimateConstants(const GenotypeParams& legacy) noexcept;

/** Populates GenotypeParams fields from a validated PlanetDescriptor before CLI overrides. */
void ApplyDescriptorToGenotypeParams(const planet::PlanetDescriptor& descriptor,
                                     GenotypeParams& io_params) noexcept;

/** Linearly interpolates Shields et al. (2013) Table 2 clear-sky albedos by stellar effective temperature. */
[[nodiscard]] ShieldsClearSkyAlbedos InterpolateShieldsClearSkyAlbedos(double star_temperature_k) noexcept;

/** Computes the seven core non-dimensional climate control numbers for given horizontal and vertical contrasts. */
[[nodiscard]] NonDimNumbers ComputeNonDimNumbers(const ClimateConstants& constants,
                                                 double delta_h,
                                                 double delta_v) noexcept;

/** Returns true only when the planet has a fixed substellar point (SpinMode::LockedToStar). */
[[nodiscard]] bool IsLockedToStar(SpinMode spin, bool legacy_tidal_lock) noexcept;

/** Computes the global area-weighted zonal surface torque integral <tau_x * cos(lat)> in N/m^2. */
[[nodiscard]] double ComputeGlobalNetTorque(const SphereMeshFV& mesh,
                                            std::span<const float> tau_east) noexcept;

/** Host-precomputed radiative, albedo, cloud, and geoengineering parameters uploaded to GPU. */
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

/** Physical parameters for the collapsed 1-scalar spherical damped Matsuno-Gill stationary-wave operator. */
struct MatsunoGillParams
{
    double CEffMS{ 50.0 };
    double C2TauRadM2{ 0.0 };
    double AlphaOceanS{ 0.0 };
    double AlphaLandS{ 0.0 };
    double TauRadS{ 0.0 };
};

/** Computes Shields (2013) Table 2 clear-sky albedos with high-CO2 near-IR snow masking. */
[[nodiscard]] ShieldsClearSkyAlbedos ComputeMaskedShieldsAlbedos(double star_temperature_k,
                                                                   double co2_bar,
                                                                   bool use_custom_land,
                                                                   double custom_land_albedo) noexcept;

/** Returns star-adapted broadband photosynthetic canopy albedo vs. star temperature (Kiang et al. 2007). */
[[nodiscard]] double ComputeStarAdaptedPlantAlbedo(double star_temperature_k) noexcept;

/** Derives immutable radiation, star-color albedo, cloud, and geoengineering parameters for a planet. */
[[nodiscard]] RadiationParams MakeRadiationParams(const ClimateConstants& pc,
                                                  const GenotypeParams& params) noexcept;

/** Resolves per-cell (clear-sky land albedo, canopy snow-mask) pairs for GPU upload. */
void ResolveCellSurfaceProps(const ClimateMask& mask,
                             const RadiationParams& rad,
                             bool use_custom_land,
                             std::span<float> out_land_albedo,
                             std::span<float> out_canopy_snow_mask) noexcept;

/** Builds a coupled-biosphere ClimateMask from Pass-1 climate (TempMeanC, AridityIndex) and base rock albedo. */
[[nodiscard]] ClimateMask BuildCoupledBiosphereMask(const ClimateMask& base_mask,
                                                    const ClimateStateM3& pass1_state,
                                                    const RadiationParams& rad,
                                                    const GenotypeParams& params);

/** Derives Matsuno-Gill gravity-wave speed, drag damping rates, and radiative timescale from ClimateConstants. */
[[nodiscard]] MatsunoGillParams ComputeMatsunoGillParams(const ClimateConstants& constants) noexcept;

/** Returns star-temperature-scaled snow/ice albedo (visible vs. near-IR reflectance). */
[[nodiscard]] double ComputeIceAlbedo(double star_temperature_k) noexcept;

/** Returns effective latitudinal diffusivity D (W m^-2 K^-1) with moist MSE and Vladilo (2015) genotype scaling. */
[[nodiscard]] double ComputeEffectiveDiffusivityD(const GenotypeParams& params, double t0_mean_c) noexcept;
}

#endif // !DIAMOND_DOGS_PLANET_GEN_CLIMATE_CONSTANTS_HPP
