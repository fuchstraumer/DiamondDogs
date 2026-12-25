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
}

#endif // !DIAMOND_DOGS_PLANET_GEN_CLIMATE_CONSTANTS_HPP
