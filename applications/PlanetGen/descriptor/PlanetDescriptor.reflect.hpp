#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_DESCRIPTOR_PLANET_DESCRIPTOR_REFLECT_HPP
#define DIAMOND_DOGS_PLANET_GEN_DESCRIPTOR_PLANET_DESCRIPTOR_REFLECT_HPP
#include "PlanetDescriptor.hpp"
#include "Units.reflect.hpp"
#include "reflect/Describe.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>

// Unit and Range of a quantity are in the base unit of its dimension (Units.hpp, InBaseUnit).
namespace foundation::reflect
{
template<>
struct Describe<planet::SpinKind>
{
    using E = planet::SpinKind;

    static constexpr std::string_view Name = "planet.SpinKind";
    // Invalid is intentionally omitted from authored choices
    static constexpr size_t UndescribedCases = 1;
    static constexpr std::array Cases
    {
        EnumCase<E>{ "Free", E::Free, "The world turns on its own." },
        EnumCase<E>{ "LockedToStar", E::LockedToStar,
                     "One side always faces the star. There is no day, and Rotation is not used." },
        EnumCase<E>{ "LockedToPlanet", E::LockedToPlanet,
                     "A moon with one side to its planet. The sun still rises." },
    };
};

template<>
struct Describe<planet::TectonicRegime>
{
    using E = planet::TectonicRegime;

    static constexpr std::string_view Name = "planet.TectonicRegime";
    // Invalid is intentionally omitted from authored choices
    static constexpr size_t UndescribedCases = 1;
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
        Field<T, planet::HeatFlux>
        {
            "Sunlight",
            &T::Sunlight,
            {
                .Unit = "W/m2",
                .Range = FieldRange{ 0.0, k_NoLimit },
                .Doc = "Light of all stars at the mean distance of the world, before any reflection.",
            },
        },
        Field<T, planet::Temperature>
        {
            "StarTemperature",
            &T::StarTemperature,
            {
                .Unit = "K",
                .Range = FieldRange{ 2000.0, 50000.0 },
                .Doc = "Color of the main star. Ice reflects less of the light of a red star.",
            },
        },
    };
};

template<>
struct Describe<planet::OrbitAndSpin>
{
    using T = planet::OrbitAndSpin;

    static constexpr std::string_view Name = "planet.OrbitAndSpin";
    static constexpr std::tuple Fields
    {
        Field<T, planet::Duration>
        {
            "Year",
            &T::Year,
            {
                .Unit = "s",
                .Range = FieldRange{ 864.0, k_NoLimit },
                .Doc = "Period around the star. For a moon, the period of its planet.",
            },
        },
        Field<T, double>{ "Eccentricity", &T::Eccentricity, { .Range = FieldRange{ 0.0, 0.9 } } },
        Field<T, planet::Angle>
        {
            "Perihelion",
            &T::Perihelion,
            {
                .Unit = "deg",
                .Range = FieldRange{ 0.0, 360.0 },
                .Doc = "Season of the closest approach to the star, as an angle along the orbit.",
            },
        },
        Field<T, planet::SpinKind>{ "Spin", &T::Spin, {} },
        Field<T, planet::Duration>
        {
            "Rotation",
            &T::Rotation,
            {
                .Unit = "s",
                .Range = FieldRange{ 3600.0, k_NoLimit },
                .Doc = "Time of one full turn against the stars.",
            },
        },
        Field<T, planet::Angle>
        {
            "Obliquity",
            &T::Obliquity,
            {
                .Unit = "deg",
                .Range = FieldRange{ 0.0, 90.0 },
                .Doc = "Tilt of the spin axis.",
            },
        },
    };
};

template<>
struct Describe<planet::SolidBody>
{
    using T = planet::SolidBody;

    static constexpr std::string_view Name = "planet.SolidBody";
    static constexpr std::tuple Fields
    {
        Field<T, planet::Mass>
        {
            "Mass",
            &T::Mass,
            {
                .Unit = "kg",
                .Range = FieldRange{ 0.0001 * planet::k_EarthMassKg, 20.0 * planet::k_EarthMassKg },
                .Doc = "Gravity follows from the mass and the radius.",
            },
        },
        Field<T, planet::Length>
        {
            "Radius",
            &T::Radius,
            {
                .Unit = "m",
                .Range = FieldRange{ 200000.0, 20000000.0 },
            },
        },
        Field<T, planet::Duration>
        {
            "Age",
            &T::Age,
            {
                .Unit = "s",
                .Range = FieldRange{ 1.0e6 * planet::k_SecondsPerYear, 15.0e9 * planet::k_SecondsPerYear },
            },
        },
        Field<T, planet::HeatFlux>
        {
            "HeatFlow",
            &T::HeatFlow,
            {
                .Unit = "W/m2",
                .Range = FieldRange{ 0.0, 100.0 },
                .Doc = "Heat from the inside: radioactive, tidal and left over from the birth of "
                       "the world.",
            },
        },
        Field<T, double>{ "IronToMagnesium", &T::IronToMagnesium, { .Range = FieldRange{ 0.0, 10.0 } } },
        Field<T, double>
        {
            "SiliconToMagnesium",
            &T::SiliconToMagnesium,
            {
                .Range = FieldRange{ 0.0, 10.0 },
            },
        },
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
        Field<T, double>
        {
            "ContinentShare",
            &T::ContinentShare,
            {
                .Range = FieldRange{ 0.0, 1.0 },
                .Doc = "Share of the surface with continental crust at the start. It is not the "
                       "share of dry land.",
            },
        },
        Field<T, planet::Length>
        {
            "MeanThickness",
            &T::MeanThickness,
            {
                .Unit = "m",
                .Range = FieldRange{ 5000.0, 100000.0 },
                .Doc = "Mean thickness of the continental crust.",
            },
        },
        Field<T, planet::Length>
        {
            "ElasticThickness",
            &T::ElasticThickness,
            {
                .Unit = "m",
                .Range = FieldRange{ 0.0, 120000.0 },
                .Doc = "Thickness of the plate that bends under a load. 0 means that each place "
                       "floats alone.",
            },
        },
        Field<T, planet::Density>
        {
            "CrustDensity",
            &T::CrustDensity,
            {
                .Unit = "kg/m3",
                .Range = FieldRange{ 500.0, 6000.0 },
            },
        },
        Field<T, planet::Density>
        {
            "MantleDensity",
            &T::MantleDensity,
            {
                .Unit = "kg/m3",
                .Range = FieldRange{ 500.0, 8000.0 },
            },
        },
        Field<T, double>
        {
            "LowerCrustFlow",
            &T::LowerCrustFlow,
            {
                .Range = FieldRange{ 0.0, 10.0 },
                .Doc = "1 is Earth. Low is dry rock with blocky ranges, high is wet rock with wide "
                       "plateaus.",
            },
        },
    };
};

template<>
struct Describe<planet::WaterAndAir>
{
    using T = planet::WaterAndAir;

    static constexpr std::string_view Name = "planet.WaterAndAir";
    static constexpr std::tuple Fields
    {
        Field<T, planet::Mass>
        {
            "Water",
            &T::Water,
            {
                .Unit = "kg",
                .Range = FieldRange{ 0.0, 1000.0 * planet::k_EarthOceanKg },
                .Doc = "All water of the surface: seas, lakes and ice.",
            },
        },
        Field<T, double>
        {
            "Salinity",
            &T::Salinity,
            {
                .Range = FieldRange{ 0.0, 0.3 },
                .Doc = "Mass of salt in one unit of sea water. Earth has 0.035.",
            },
        },
        Field<T, planet::Length>
        {
            "WarmSeaDepth",
            &T::WarmSeaDepth,
            {
                .Unit = "m",
                .Range = FieldRange{ 1.0, 1000.0 },
                .Doc = "Depth of the sea layer that follows the seasons.",
            },
        },
        Field<T, planet::Pressure>
        {
            "SurfacePressure",
            &T::SurfacePressure,
            {
                .Unit = "Pa",
                .Range = FieldRange{ 0.0, k_NoLimit },
            },
        },
        Field<T, planet::MolarMass>
        {
            "AirMolarMass",
            &T::AirMolarMass,
            {
                .Unit = "g/mol",
                .Range = FieldRange{ 2.0, 150.0 },
                .Doc = "28.97 is the air of Earth, 44 is carbon dioxide.",
            },
        },
        Field<T, planet::Pressure>
        {
            "CarbonDioxide",
            &T::CarbonDioxide,
            {
                .Unit = "Pa",
                .Range = FieldRange{ 0.0, k_NoLimit },
                .Doc = "Partial pressure of carbon dioxide at the surface.",
            },
        },
        Field<T, planet::Pressure>
        {
            "Methane",
            &T::Methane,
            {
                .Unit = "Pa",
                .Range = FieldRange{ 0.0, k_NoLimit },
                .Doc = "Partial pressure of methane at the surface. 0 leaves its effect out.",
            },
        },
        Field<T, planet::HeatFlux>
        {
            "ExtraGreenhouse",
            &T::ExtraGreenhouse,
            {
                .Unit = "W/m2",
                .Range = FieldRange{ -200.0, k_NoLimit },
                .Doc = "Heat that the air holds back, above the air of Earth.",
            },
        },
        Field<T, double>
        {
            "StratosphericAerosolTau",
            &T::StratosphericAerosolTau,
            {
                .Range = FieldRange{ 0.0, 10.0 },
                .Doc = "Optical depth of a haze in the stratosphere.",
            },
        },
        Field<T, double>
        {
            "MarineSulfateAlbedoDelta",
            &T::MarineSulfateAlbedoDelta,
            {
                .Range = FieldRange{ 0.0, 0.5 },
                .Doc = "Added albedo of sea clouds that sulfate has brightened.",
            },
        },
        Field<T, double>
        {
            "PlantRecycling",
            &T::PlantRecycling,
            {
                .Range = FieldRange{ 0.0, 0.95 },
                .Doc = "Share of the rain that land gives back: bare rock 0.15, forest 0.65, jungle 0.85.",
            },
        },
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
        Field<T, double>{ "HotspotFrequency", &T::HotspotFrequency, { .Range = FieldRange{ 0.1, 5.0 } } },
        Field<T, double>{ "FloodBasaltScale", &T::FloodBasaltScale, { .Range = FieldRange{ 0.0, 5.0 } } },
        Field<T, int32_t>
        {
            "BiomeCount",
            &T::BiomeCount,
            {
                .Range = FieldRange{ 0.0, 5.0 },
                .Doc = "0 is physical, 1 is a planet with one identity.",
            },
        },
        Field<T, double>
        {
            "BiomeSpread",
            &T::BiomeSpread,
            {
                .Range = FieldRange{ 0.0, 1.0 },
                .Doc = "1 is physical, 0.15 to 0.35 is Endless Space.",
            },
        },
    };
};

template<>
struct Describe<planet::PlanetControls>
{
    using T = planet::PlanetControls;

    static constexpr std::string_view Name = "planet.PlanetControls";
    static constexpr std::tuple Fields
    {
        Field<T, std::optional<double>>
        {
            "Land",
            &T::Land,
            {
                .Range = FieldRange{ 0.0, 1.0 },
                .Doc = "0 has small continents, 1 large ones.",
            },
        },
        Field<T, std::optional<double>>
        {
            "Relief",
            &T::Relief,
            {
                .Range = FieldRange{ 0.0, 1.0 },
                .Doc = "0 is worn and low, 1 high and fresh.",
            },
        },
        Field<T, std::optional<double>>
        {
            "Patchwork",
            &T::Patchwork,
            {
                .Range = FieldRange{ 0.0, 1.0 },
                .Doc = "0 is a few large blocks, 1 many blocks with seams between them.",
            },
        },
        Field<T, std::optional<double>>
        {
            "Volcanoes",
            &T::Volcanoes,
            {
                .Range = FieldRange{ 0.0, 1.0 },
                .Doc = "0 is quiet, 1 has many arcs, hotspots and lava fields.",
            },
        },
        Field<T, std::optional<double>>
        {
            "Dryness",
            &T::Dryness,
            {
                .Range = FieldRange{ 0.0, 1.0 },
                .Doc = "0 is an ocean world with drowned coasts, 1 has small basins between high land.",
            },
        },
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
        Field<T, planet::PlanetControls>{ "Controls", &T::Controls, {} },
    };
};
}

#endif // !DIAMOND_DOGS_PLANET_GEN_DESCRIPTOR_PLANET_DESCRIPTOR_REFLECT_HPP
