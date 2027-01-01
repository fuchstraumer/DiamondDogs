#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_DESCRIPTOR_PLANET_DESCRIPTOR_HPP
#define DIAMOND_DOGS_PLANET_GEN_DESCRIPTOR_PLANET_DESCRIPTOR_HPP
#include "Units.hpp"
#include <cstdint>
#include <optional>
#include <string>

namespace planet
{
inline constexpr int32_t k_PlanetDescriptorVersion = 1;

// 23.9345 h agrees with the measured sidereal day within one part in a million.
inline constexpr double k_EarthRotationHours = 23.9345;

enum class SpinKind : uint8_t
{
    Invalid = 0,
    Free,
    LockedToStar,
    LockedToPlanet,
};

enum class TectonicRegime : uint8_t
{
    Invalid = 0,
    FromHeat,
    MobileLid,
    StagnantLid,
    EpisodicLid,
    TidalRunaway,
    Cryotectonic,
};

struct StarLight
{
    HeatFlux Sunlight{ 1360.0, HeatFluxUnit::WattPerSquareMeter };
    Temperature StarTemperature{ 5770.0, TemperatureUnit::Kelvin };

    bool operator==(const StarLight&) const = default;
};

struct OrbitAndSpin
{
    Duration Year{ 365.25, DurationUnit::Day };
    double Eccentricity{ 0.0 };
    Angle Perihelion{ 0.0, AngleUnit::Degree };
    SpinKind Spin{ SpinKind::Free };
    Duration Rotation{ k_EarthRotationHours, DurationUnit::Hour };
    Angle Obliquity{ 23.45, AngleUnit::Degree };

    bool operator==(const OrbitAndSpin&) const = default;
};

struct SolidBody
{
    planet::Mass Mass{ 1.0, MassUnit::EarthMass };
    Length Radius{ 6371.0, LengthUnit::Kilometer };
    Duration Age{ 4500.0, DurationUnit::MillionYears };
    HeatFlux HeatFlow{ 90.0, HeatFluxUnit::MilliwattPerSquareMeter };
    double IronToMagnesium{ 0.9 };
    double SiliconToMagnesium{ 0.9 };
    double CarbonToOxygen{ 0.5 };

    bool operator==(const SolidBody&) const = default;
};

struct CrustState
{
    TectonicRegime Regime{ TectonicRegime::FromHeat };
    double ContinentShare{ 0.55 };
    Length MeanThickness{ 36.0, LengthUnit::Kilometer };
    Length ElasticThickness{ 40.0, LengthUnit::Kilometer };
    Density CrustDensity{ 2800.0, DensityUnit::KilogramPerCubicMeter };
    Density MantleDensity{ 3300.0, DensityUnit::KilogramPerCubicMeter };
    double LowerCrustFlow{ 1.0 };

    bool operator==(const CrustState&) const = default;
};

struct WaterAndAir
{
    Mass Water{ 1.0, MassUnit::EarthOcean };
    double Salinity{ 0.035 };
    Length WarmSeaDepth{ 75.0, LengthUnit::Meter };
    Pressure SurfacePressure{ 101325.0, PressureUnit::Pascal };
    MolarMass AirMolarMass{ 28.97, MolarMassUnit::GramPerMole };
    Pressure CarbonDioxide{ 40.0, PressureUnit::Pascal };
    Pressure Methane{ 0.0, PressureUnit::Pascal };
    HeatFlux ExtraGreenhouse{ 0.0, HeatFluxUnit::WattPerSquareMeter };
    double StratosphericAerosolTau{ 0.0 };
    double MarineSulfateAlbedoDelta{ 0.0 };
    double PlantRecycling{ 0.65 };

    bool operator==(const WaterAndAir&) const = default;
};

// Each scale multiplies the physical result, so 1 means "no change".
struct ArtDials
{
    double RainReachScale{ 1.0 };
    double StormTrackScale{ 1.0 };
    double HotspotScale{ 1.0 };
    double HotspotFrequency{ 1.0 };
    double FloodBasaltScale{ 1.0 };
    int32_t BiomeCount{ 0 };
    double BiomeSpread{ 1.0 };

    bool operator==(const ArtDials&) const = default;
};

/** @brief The character of the tectonics, each 0 to 1 with 0.5 like Earth. When one is set, the others count as 0.5.
 *  When none is set, the tectonics use their own settings. A setting that the file names wins over a control. */
struct PlanetControls
{
    std::optional<double> Land;
    std::optional<double> Relief;
    std::optional<double> Patchwork;
    std::optional<double> Volcanoes;
    std::optional<double> Dryness;

    bool operator==(const PlanetControls&) const = default;
};

/** @brief One solid world, as its file describes it. A descriptor with no changes is Earth. */
struct PlanetDescriptor
{
    std::string Name{ "earth" };
    std::string Host{ "sun" };
    uint32_t Seed{ 1u };
    StarLight Light;
    OrbitAndSpin Orbit;
    SolidBody Body;
    CrustState Crust;
    WaterAndAir Water;
    ArtDials Art;
    PlanetControls Controls;

    bool operator==(const PlanetDescriptor&) const = default;
};
}

#endif // !DIAMOND_DOGS_PLANET_GEN_DESCRIPTOR_PLANET_DESCRIPTOR_HPP
