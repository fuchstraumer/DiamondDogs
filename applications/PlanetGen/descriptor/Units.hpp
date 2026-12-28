#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_DESCRIPTOR_UNITS_HPP
#define DIAMOND_DOGS_PLANET_GEN_DESCRIPTOR_UNITS_HPP
#include <cstdint>
#include <numbers>

namespace planet
{
enum class LengthUnit : uint8_t
{
    Invalid = 0,
    Meter,
    Kilometer,
    EarthRadius,
};

enum class MassUnit : uint8_t
{
    Invalid = 0,
    Kilogram,
    EarthMass,
    EarthOcean,
};

enum class DurationUnit : uint8_t
{
    Invalid = 0,
    Second,
    Hour,
    Day,
    Year,
    MillionYears,
    BillionYears,
};

enum class AngleUnit : uint8_t
{
    Invalid = 0,
    Degree,
    Radian,
};

enum class TemperatureUnit : uint8_t
{
    Invalid = 0,
    Kelvin,
};

enum class HeatFluxUnit : uint8_t
{
    Invalid = 0,
    WattPerSquareMeter,
    MilliwattPerSquareMeter,
};

enum class PressureUnit : uint8_t
{
    Invalid = 0,
    Pascal,
    Hectopascal,
    Bar,
    Atmosphere,
};

enum class DensityUnit : uint8_t
{
    Invalid = 0,
    KilogramPerCubicMeter,
    GramPerCubicCentimeter,
};

enum class MolarMassUnit : uint8_t
{
    Invalid = 0,
    GramPerMole,
};

template<typename Unit>
struct Quantity
{
    double Value{ 0.0 };
    Unit Units{ Unit::Invalid };

    bool operator==(const Quantity&) const = default;
};

using Length = Quantity<LengthUnit>;
using Mass = Quantity<MassUnit>;
using Duration = Quantity<DurationUnit>;
using Angle = Quantity<AngleUnit>;
using Temperature = Quantity<TemperatureUnit>;
using HeatFlux = Quantity<HeatFluxUnit>;
using Pressure = Quantity<PressureUnit>;
using Density = Quantity<DensityUnit>;
using MolarMass = Quantity<MolarMassUnit>;

inline constexpr double k_EarthRadiusM = 6371000.0;
inline constexpr double k_EarthMassKg = 5.9722e24;
inline constexpr double k_EarthOceanKg = 1.4e21;
inline constexpr double k_SecondsPerHour = 3600.0;
inline constexpr double k_SecondsPerDay = 86400.0;
inline constexpr double k_SecondsPerYear = 31557600.0;

// We divide by 1000 instead of multiplying by 0.001, because 0.001 is already rounded.
struct UnitScale
{
    double Multiply;
    double Divide;
};

[[nodiscard]] constexpr UnitScale ScaleOf(LengthUnit unit) noexcept
{
    switch (unit)
    {
    case LengthUnit::Meter:
        return UnitScale{ 1.0, 1.0 };
    case LengthUnit::Kilometer:
        return UnitScale{ 1000.0, 1.0 };
    case LengthUnit::EarthRadius:
        return UnitScale{ k_EarthRadiusM, 1.0 };
    default:
        return UnitScale{ 0.0, 1.0 };
    }
}

[[nodiscard]] constexpr UnitScale ScaleOf(MassUnit unit) noexcept
{
    switch (unit)
    {
    case MassUnit::Kilogram:
        return UnitScale{ 1.0, 1.0 };
    case MassUnit::EarthMass:
        return UnitScale{ k_EarthMassKg, 1.0 };
    case MassUnit::EarthOcean:
        return UnitScale{ k_EarthOceanKg, 1.0 };
    default:
        return UnitScale{ 0.0, 1.0 };
    }
}

[[nodiscard]] constexpr UnitScale ScaleOf(DurationUnit unit) noexcept
{
    switch (unit)
    {
    case DurationUnit::Second:
        return UnitScale{ 1.0, 1.0 };
    case DurationUnit::Hour:
        return UnitScale{ k_SecondsPerHour, 1.0 };
    case DurationUnit::Day:
        return UnitScale{ k_SecondsPerDay, 1.0 };
    case DurationUnit::Year:
        return UnitScale{ k_SecondsPerYear, 1.0 };
    case DurationUnit::MillionYears:
        return UnitScale{ k_SecondsPerYear * 1.0e6, 1.0 };
    case DurationUnit::BillionYears:
        return UnitScale{ k_SecondsPerYear * 1.0e9, 1.0 };
    default:
        return UnitScale{ 0.0, 1.0 };
    }
}

[[nodiscard]] constexpr UnitScale ScaleOf(AngleUnit unit) noexcept
{
    switch (unit)
    {
    case AngleUnit::Degree:
        return UnitScale{ 1.0, 1.0 };
    case AngleUnit::Radian:
        return UnitScale{ 180.0, std::numbers::pi };
    default:
        return UnitScale{ 0.0, 1.0 };
    }
}

[[nodiscard]] constexpr UnitScale ScaleOf(TemperatureUnit unit) noexcept
{
    switch (unit)
    {
    case TemperatureUnit::Kelvin:
        return UnitScale{ 1.0, 1.0 };
    default:
        return UnitScale{ 0.0, 1.0 };
    }
}

[[nodiscard]] constexpr UnitScale ScaleOf(HeatFluxUnit unit) noexcept
{
    switch (unit)
    {
    case HeatFluxUnit::WattPerSquareMeter:
        return UnitScale{ 1.0, 1.0 };
    case HeatFluxUnit::MilliwattPerSquareMeter:
        return UnitScale{ 1.0, 1000.0 };
    default:
        return UnitScale{ 0.0, 1.0 };
    }
}

[[nodiscard]] constexpr UnitScale ScaleOf(PressureUnit unit) noexcept
{
    switch (unit)
    {
    case PressureUnit::Pascal:
        return UnitScale{ 1.0, 1.0 };
    case PressureUnit::Hectopascal:
        return UnitScale{ 100.0, 1.0 };
    case PressureUnit::Bar:
        return UnitScale{ 100000.0, 1.0 };
    case PressureUnit::Atmosphere:
        return UnitScale{ 101325.0, 1.0 };
    default:
        return UnitScale{ 0.0, 1.0 };
    }
}

[[nodiscard]] constexpr UnitScale ScaleOf(DensityUnit unit) noexcept
{
    switch (unit)
    {
    case DensityUnit::KilogramPerCubicMeter:
        return UnitScale{ 1.0, 1.0 };
    case DensityUnit::GramPerCubicCentimeter:
        return UnitScale{ 1000.0, 1.0 };
    default:
        return UnitScale{ 0.0, 1.0 };
    }
}

[[nodiscard]] constexpr UnitScale ScaleOf(MolarMassUnit unit) noexcept
{
    switch (unit)
    {
    case MolarMassUnit::GramPerMole:
        return UnitScale{ 1.0, 1.0 };
    default:
        return UnitScale{ 0.0, 1.0 };
    }
}

/** @brief Returns the value in the base unit of its dimension: m, kg, s, deg, K, W/m2, Pa, kg/m3 or g/mol. */
template<typename Unit>
[[nodiscard]] constexpr double InBaseUnit(const Quantity<Unit>& quantity) noexcept
{
    const UnitScale scale = ScaleOf(quantity.Units);
    return quantity.Value * scale.Multiply / scale.Divide;
}
}

#endif // !DIAMOND_DOGS_PLANET_GEN_DESCRIPTOR_UNITS_HPP
