#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_DESCRIPTOR_PLANET_CONSTANTS_HPP
#define DIAMOND_DOGS_PLANET_GEN_DESCRIPTOR_PLANET_CONSTANTS_HPP
#include "PlanetDescriptor.hpp"

namespace planet
{
/** @brief The physical values of one world, each in one fixed unit. The programs read this and never see the
 *  units of the file. MakePlanetConstants is the only place that computes the derived values. */
struct PlanetConstants
{
    double SunlightWPerM2;
    double StarTemperatureK;

    double YearSeconds;
    double Eccentricity;
    double PerihelionDeg;
    double ObliquityDeg;
    SpinKind Spin;
    double RotationSeconds;
    double SpinRateRadPerS;

    double MassKg;
    double RadiusM;
    double RadiusKm;
    double GravityMPerS2;
    double AgeMy;
    double HeatFlowWPerM2;

    double CrustThicknessKm;
    double ElasticThicknessKm;
    double CrustDensityKgPerM3;
    double MantleDensityKgPerM3;
    // surface height per unit of crust thickness, for crust that floats
    double CrustBuoyancy;

    double WaterEarthOceans;
    double SeaWaterDensityKgPerM3;
    double WaterVolumeKm3;
    double SeaFreezingC;
    double WarmSeaDepthM;

    double SurfacePressurePa;
    double AirMolarMassGPerMol;
    // at the surface pressure and 288.15 K
    double AirDensityKgPerM3;
    double AirHeatCapacityJPerKgK;
    double WaterToAirMassRatio;
    // at 288.15 K
    double ScaleHeightKm;
    double LapseRateKPerKm;

    double CarbonDioxideBar;
    double MethaneBar;
    double ExtraGreenhouseWPerM2;
    double StratosphericAerosolTau;
    double MarineSulfateAlbedoDelta;
    double PlantRecycling;

    bool operator==(const PlanetConstants&) const = default;
};

/** @brief Converts a valid descriptor and computes every value that follows from it. */
[[nodiscard]] PlanetConstants MakePlanetConstants(const PlanetDescriptor& descriptor) noexcept;

/** @brief Returns the gravity of the world divided by that of Earth. It is exactly 1 for Earth. */
[[nodiscard]] double GravityInEarths(const PlanetConstants& world) noexcept;
}

#endif // !DIAMOND_DOGS_PLANET_GEN_DESCRIPTOR_PLANET_CONSTANTS_HPP
