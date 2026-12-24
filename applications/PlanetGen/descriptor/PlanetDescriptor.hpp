#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_DESCRIPTOR_PLANET_DESCRIPTOR_HPP
#define DIAMOND_DOGS_PLANET_GEN_DESCRIPTOR_PLANET_DESCRIPTOR_HPP
#include "reflect/Describe.hpp"
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <tuple>

namespace planet
{
inline constexpr int32_t k_PlanetDescriptorVersion = 1;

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
    double FluxWPerM2{ 1360.0 };
    double StarTemperatureK{ 5770.0 };
};

struct OrbitAndSpin
{
    double YearDays{ 365.25 };
    double Eccentricity{ 0.0 };
    double PerihelionDeg{ 0.0 };
    SpinKind Spin{ SpinKind::Free };
    double RotationHours{ 23.934 };
    double ObliquityDeg{ 23.45 };
};

// Gravity follows from the mass and the radius, so it is not a field.
struct SolidBody
{
    double MassEarths{ 1.0 };
    double RadiusKm{ 6371.0 };
    double AgeMy{ 4500.0 };
    double HeatFlowWPerM2{ 0.09 };
    double IronToMagnesium{ 0.9 };
    double SiliconToMagnesium{ 0.9 };
    double CarbonToOxygen{ 0.5 };
};

struct CrustState
{
    TectonicRegime Regime{ TectonicRegime::FromHeat };
    double ContinentShare{ 0.55 };
    double ElasticThicknessKm{ 25.0 };
    double LowerCrustFlow{ 1.0 };
};

struct WaterAndAir
{
    double WaterEarthOceans{ 1.0 };
    double SurfacePressurePa{ 101325.0 };
    double MolarMassGPerMol{ 28.97 };
    double ExtraGreenhouseWPerM2{ 0.0 };
    double PlantRecycling{ 0.65 };
};

// Each scale multiplies the physical result, so 1 means "no change".
struct ArtDials
{
    double RainReachScale{ 1.0 };
    double StormTrackScale{ 1.0 };
    double HotspotScale{ 1.0 };
    double FloodBasaltScale{ 1.0 };
    int32_t BiomeCount{ 0 };
    double BiomeSpread{ 1.0 };
};

struct PlanetDescriptor
{
    std::string Name;
    std::string Host;
    uint32_t Seed{ 0u };
    StarLight Light;
    OrbitAndSpin Orbit;
    SolidBody Body;
    CrustState Crust;
    WaterAndAir Water;
    ArtDials Art;
};
}

namespace foundation::reflect
{
template<>
struct Describe<planet::SpinKind>
{
    using E = planet::SpinKind;

    static constexpr std::string_view Name = "planet.SpinKind";
    static constexpr std::array Cases
    {
        EnumCase<E>{ "Free", E::Free, "The world turns on its own." },
        EnumCase<E>{ "LockedToStar", E::LockedToStar, "One side always faces the star. There is no day." },
        EnumCase<E>{ "LockedToPlanet", E::LockedToPlanet, "A moon with one side to its planet. The sun still rises." },
    };
};

template<>
struct Describe<planet::TectonicRegime>
{
    using E = planet::TectonicRegime;

    static constexpr std::string_view Name = "planet.TectonicRegime";
    static constexpr std::array Cases
    {
        EnumCase<E>{ "FromHeat", E::FromHeat, "Select the regime from the heat flow and the composition." },
        EnumCase<E>{ "MobileLid", E::MobileLid, "Moving plates, continents and ocean basins." },
        EnumCase<E>{ "StagnantLid", E::StagnantLid, "Volcanism without plate recycling." },
        EnumCase<E>{ "EpisodicLid", E::EpisodicLid, "Quiet periods between global resurfacing events." },
        EnumCase<E>{ "TidalRunaway", E::TidalRunaway, "Continuous resurfacing from tidal heat." },
        EnumCase<E>{ "Cryotectonic", E::Cryotectonic, "A shell of ice, with water as the magma." },
    };
};

template<>
struct Describe<planet::StarLight>
{
    using T = planet::StarLight;

    static constexpr std::string_view Name = "planet.StarLight";
    static constexpr std::tuple Fields
    {
        Field<T, double>{ "FluxWPerM2", &T::FluxWPerM2,
                          { .Unit = "W/m2", .Range = FieldRange{ 0.0, k_NoLimit },
                            .Doc = "Light of all stars at the mean distance of the world." } },
        Field<T, double>{ "StarTemperatureK", &T::StarTemperatureK,
                          { .Unit = "K", .Range = FieldRange{ 2000.0, 50000.0 },
                            .Doc = "Color of the main star. Ice reflects less of the light of a red star." } },
    };
};

template<>
struct Describe<planet::OrbitAndSpin>
{
    using T = planet::OrbitAndSpin;

    static constexpr std::string_view Name = "planet.OrbitAndSpin";
    static constexpr std::tuple Fields
    {
        Field<T, double>{ "YearDays", &T::YearDays,
                          { .Unit = "d", .Range = FieldRange{ 0.01, k_NoLimit },
                            .Doc = "Period around the star. For a moon, the period of its planet." } },
        Field<T, double>{ "Eccentricity", &T::Eccentricity, { .Range = FieldRange{ 0.0, 0.9 } } },
        Field<T, double>{ "PerihelionDeg", &T::PerihelionDeg, { .Unit = "deg", .Range = FieldRange{ 0.0, 360.0 } } },
        Field<T, planet::SpinKind>{ "Spin", &T::Spin, {} },
        Field<T, double>{ "RotationHours", &T::RotationHours,
                          { .Unit = "h", .Range = FieldRange{ 1.0, k_NoLimit },
                            .Doc = "Time of one full turn against the stars." } },
        Field<T, double>{ "ObliquityDeg", &T::ObliquityDeg, { .Unit = "deg", .Range = FieldRange{ 0.0, 90.0 } } },
    };
};

template<>
struct Describe<planet::SolidBody>
{
    using T = planet::SolidBody;

    static constexpr std::string_view Name = "planet.SolidBody";
    static constexpr std::tuple Fields
    {
        Field<T, double>{ "MassEarths", &T::MassEarths, { .Range = FieldRange{ 0.0001, 20.0 } } },
        Field<T, double>{ "RadiusKm", &T::RadiusKm, { .Unit = "km", .Range = FieldRange{ 200.0, 20000.0 } } },
        Field<T, double>{ "AgeMy", &T::AgeMy, { .Unit = "My", .Range = FieldRange{ 1.0, 15000.0 } } },
        Field<T, double>{ "HeatFlowWPerM2", &T::HeatFlowWPerM2,
                          { .Unit = "W/m2", .Range = FieldRange{ 0.0, 100.0 },
                            .Doc = "Heat from the inside: radioactive, tidal and left over from the birth of the world." } },
        Field<T, double>{ "IronToMagnesium", &T::IronToMagnesium, { .Range = FieldRange{ 0.0, 10.0 } } },
        Field<T, double>{ "SiliconToMagnesium", &T::SiliconToMagnesium, { .Range = FieldRange{ 0.0, 10.0 } } },
        Field<T, double>{ "CarbonToOxygen", &T::CarbonToOxygen, { .Range = FieldRange{ 0.0, 5.0 } } },
    };
};

template<>
struct Describe<planet::CrustState>
{
    using T = planet::CrustState;

    static constexpr std::string_view Name = "planet.CrustState";
    static constexpr std::tuple Fields
    {
        Field<T, planet::TectonicRegime>{ "Regime", &T::Regime, {} },
        Field<T, double>{ "ContinentShare", &T::ContinentShare,
                          { .Range = FieldRange{ 0.0, 1.0 },
                            .Doc = "Share of the surface with continental crust at the start. It is not the share of dry land." } },
        Field<T, double>{ "ElasticThicknessKm", &T::ElasticThicknessKm,
                          { .Unit = "km", .Range = FieldRange{ 0.0, 120.0 } } },
        Field<T, double>{ "LowerCrustFlow", &T::LowerCrustFlow,
                          { .Range = FieldRange{ 0.0, 10.0 },
                            .Doc = "1 is Earth. Low is dry rock with blocky ranges, high is wet rock with wide plateaus." } },
    };
};

template<>
struct Describe<planet::WaterAndAir>
{
    using T = planet::WaterAndAir;

    static constexpr std::string_view Name = "planet.WaterAndAir";
    static constexpr std::tuple Fields
    {
        Field<T, double>{ "WaterEarthOceans", &T::WaterEarthOceans,
                          { .Range = FieldRange{ 0.0, 1000.0 }, .Doc = "Total water, in Earth oceans." } },
        Field<T, double>{ "SurfacePressurePa", &T::SurfacePressurePa,
                          { .Unit = "Pa", .Range = FieldRange{ 0.0, k_NoLimit } } },
        Field<T, double>{ "MolarMassGPerMol", &T::MolarMassGPerMol,
                          { .Unit = "g/mol", .Range = FieldRange{ 2.0, 150.0 } } },
        Field<T, double>{ "ExtraGreenhouseWPerM2", &T::ExtraGreenhouseWPerM2,
                          { .Unit = "W/m2", .Range = FieldRange{ -200.0, k_NoLimit },
                            .Doc = "Heat that the air holds back, above the air of Earth." } },
        Field<T, double>{ "PlantRecycling", &T::PlantRecycling,
                          { .Range = FieldRange{ 0.0, 0.95 },
                            .Doc = "Share of the rain that land gives back: bare rock 0.15, forest 0.65, jungle 0.85." } },
    };
};

template<>
struct Describe<planet::ArtDials>
{
    using T = planet::ArtDials;

    static constexpr std::string_view Name = "planet.ArtDials";
    static constexpr std::tuple Fields
    {
        Field<T, double>{ "RainReachScale", &T::RainReachScale, { .Range = FieldRange{ 0.05, 20.0 } } },
        Field<T, double>{ "StormTrackScale", &T::StormTrackScale, { .Range = FieldRange{ 0.0, 5.0 } } },
        Field<T, double>{ "HotspotScale", &T::HotspotScale, { .Range = FieldRange{ 0.0, 5.0 } } },
        Field<T, double>{ "FloodBasaltScale", &T::FloodBasaltScale, { .Range = FieldRange{ 0.0, 5.0 } } },
        Field<T, int32_t>{ "BiomeCount", &T::BiomeCount,
                           { .Range = FieldRange{ 0.0, 5.0 }, .Doc = "0 is physical, 1 is a planet with one identity." } },
        Field<T, double>{ "BiomeSpread", &T::BiomeSpread,
                          { .Range = FieldRange{ 0.0, 1.0 }, .Doc = "1 is physical, 0.15 to 0.35 is Endless Space." } },
    };
};

template<>
struct Describe<planet::PlanetDescriptor>
{
    using T = planet::PlanetDescriptor;

    static constexpr std::string_view Name = "planet.PlanetDescriptor";
    static constexpr std::tuple Fields
    {
        Field<T, std::string>{ "Name", &T::Name, {} },
        Field<T, std::string>{ "Host", &T::Host, { .Doc = "The star, or the planet of a moon." } },
        Field<T, uint32_t>{ "Seed", &T::Seed, {} },
        Field<T, planet::StarLight>{ "Light", &T::Light, {} },
        Field<T, planet::OrbitAndSpin>{ "Orbit", &T::Orbit, {} },
        Field<T, planet::SolidBody>{ "Body", &T::Body, {} },
        Field<T, planet::CrustState>{ "Crust", &T::Crust, {} },
        Field<T, planet::WaterAndAir>{ "Water", &T::Water, {} },
        Field<T, planet::ArtDials>{ "Art", &T::Art, {} },
    };
};
}

#endif // !DIAMOND_DOGS_PLANET_GEN_DESCRIPTOR_PLANET_DESCRIPTOR_HPP
