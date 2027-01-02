#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_DESCRIPTOR_UNITS_REFLECT_HPP
#define DIAMOND_DOGS_PLANET_GEN_DESCRIPTOR_UNITS_REFLECT_HPP
#include "Units.hpp"
#include "reflect/Describe.hpp"
#include <array>
#include <cstddef>
#include <string_view>
#include <tuple>

namespace foundation::reflect
{
template<>
struct Describe<planet::LengthUnit>
{
    using E = planet::LengthUnit;

    static constexpr std::string_view Name = "planet.LengthUnit";
    static constexpr std::string_view Doc = "a length";
    // Invalid is intentionally omitted from authored unit choices
    static constexpr size_t UndescribedCases = 1;
    static constexpr std::array Cases
    {
        EnumCase<E>{ "m", E::Meter, "" },
        EnumCase<E>{ "km", E::Kilometer, "" },
        EnumCase<E>{ "earth_radius", E::EarthRadius, "" },
    };
};

template<>
struct Describe<planet::MassUnit>
{
    using E = planet::MassUnit;

    static constexpr std::string_view Name = "planet.MassUnit";
    static constexpr std::string_view Doc = "a mass";
    // Invalid is intentionally omitted from authored unit choices
    static constexpr size_t UndescribedCases = 1;
    static constexpr std::array Cases
    {
        EnumCase<E>{ "kg", E::Kilogram, "" },
        EnumCase<E>{ "earth_mass", E::EarthMass, "" },
        EnumCase<E>{ "earth_ocean", E::EarthOcean, "" },
    };
};

template<>
struct Describe<planet::DurationUnit>
{
    using E = planet::DurationUnit;

    static constexpr std::string_view Name = "planet.DurationUnit";
    static constexpr std::string_view Doc = "a time";
    // Invalid is intentionally omitted from authored unit choices
    static constexpr size_t UndescribedCases = 1;
    static constexpr std::array Cases
    {
        EnumCase<E>{ "s", E::Second, "" },
        EnumCase<E>{ "h", E::Hour, "" },
        EnumCase<E>{ "d", E::Day, "" },
        EnumCase<E>{ "yr", E::Year, "" },
        EnumCase<E>{ "My", E::MillionYears, "" },
        EnumCase<E>{ "Gy", E::BillionYears, "" },
    };
};

template<>
struct Describe<planet::AngleUnit>
{
    using E = planet::AngleUnit;

    static constexpr std::string_view Name = "planet.AngleUnit";
    static constexpr std::string_view Doc = "an angle";
    // Invalid is intentionally omitted from authored unit choices
    static constexpr size_t UndescribedCases = 1;
    static constexpr std::array Cases
    {
        EnumCase<E>{ "deg", E::Degree, "" },
        EnumCase<E>{ "rad", E::Radian, "" },
    };
};

template<>
struct Describe<planet::TemperatureUnit>
{
    using E = planet::TemperatureUnit;

    static constexpr std::string_view Name = "planet.TemperatureUnit";
    static constexpr std::string_view Doc = "a temperature";
    // Invalid is intentionally omitted from authored unit choices
    static constexpr size_t UndescribedCases = 1;
    static constexpr std::array Cases
    {
        EnumCase<E>{ "K", E::Kelvin, "" },
    };
};

template<>
struct Describe<planet::HeatFluxUnit>
{
    using E = planet::HeatFluxUnit;

    static constexpr std::string_view Name = "planet.HeatFluxUnit";
    static constexpr std::string_view Doc = "a heat flux";
    // Invalid is intentionally omitted from authored unit choices
    static constexpr size_t UndescribedCases = 1;
    static constexpr std::array Cases
    {
        EnumCase<E>{ "W/m2", E::WattPerSquareMeter, "" },
        EnumCase<E>{ "mW/m2", E::MilliwattPerSquareMeter, "" },
    };
};

template<>
struct Describe<planet::PressureUnit>
{
    using E = planet::PressureUnit;

    static constexpr std::string_view Name = "planet.PressureUnit";
    static constexpr std::string_view Doc = "a pressure";
    // Invalid is intentionally omitted from authored unit choices
    static constexpr size_t UndescribedCases = 1;
    static constexpr std::array Cases
    {
        EnumCase<E>{ "Pa", E::Pascal, "" },
        EnumCase<E>{ "hPa", E::Hectopascal, "" },
        EnumCase<E>{ "bar", E::Bar, "" },
        EnumCase<E>{ "atm", E::Atmosphere, "" },
    };
};

template<>
struct Describe<planet::DensityUnit>
{
    using E = planet::DensityUnit;

    static constexpr std::string_view Name = "planet.DensityUnit";
    static constexpr std::string_view Doc = "a density";
    // Invalid is intentionally omitted from authored unit choices
    static constexpr size_t UndescribedCases = 1;
    static constexpr std::array Cases
    {
        EnumCase<E>{ "kg/m3", E::KilogramPerCubicMeter, "" },
        EnumCase<E>{ "g/cm3", E::GramPerCubicCentimeter, "" },
    };
};

template<>
struct Describe<planet::MolarMassUnit>
{
    using E = planet::MolarMassUnit;

    static constexpr std::string_view Name = "planet.MolarMassUnit";
    static constexpr std::string_view Doc = "a molar mass";
    // Invalid is intentionally omitted from authored unit choices
    static constexpr size_t UndescribedCases = 1;
    static constexpr std::array Cases
    {
        EnumCase<E>{ "g/mol", E::GramPerMole, "" },
    };
};

// Every quantity has the same type name, so that an editor needs one drawer for all of them.
template<typename Unit>
struct Describe<planet::Quantity<Unit>>
{
    using T = planet::Quantity<Unit>;

    static constexpr std::string_view Name = "planet.Quantity";
    static constexpr std::tuple Fields
    {
        Field<T, double>{ "value", &T::Value, {} },
        Field<T, Unit>{ "units", &T::Units, {} },
    };
};
}

#endif // !DIAMOND_DOGS_PLANET_GEN_DESCRIPTOR_UNITS_REFLECT_HPP
