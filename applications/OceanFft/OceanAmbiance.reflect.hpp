#pragma once
#ifndef OCEAN_FFT_LOOM_OCEAN_AMBIANCE_REFLECT_HPP
#define OCEAN_FFT_LOOM_OCEAN_AMBIANCE_REFLECT_HPP
#include "OceanAmbiance.hpp"
#include "reflect/Describe.hpp"
#include <string_view>
#include <tuple>

template<>
struct foundation::reflect::Describe<ocean_loom::AmbianceSettings>
{
    using T = ocean_loom::AmbianceSettings;

    static constexpr std::string_view Name{ "ocean.AmbianceSettings" };
    static constexpr std::string_view Doc{ "The sound of the ocean: on or off, the volume, and the level of each layer" };
    static constexpr FieldRange k_VolumeRange{ ocean_loom::k_MinVolumeDb, ocean_loom::k_MaxVolumeDb };

    static constexpr std::tuple Fields
    {
        Field<T, bool>{ "Enabled", &T::Enabled, { .Doc = "Off fades to silence. The loops keep their place" } },
        Field<T, float>
        {
            "VolumeDb",
            &T::VolumeDb,
            { .Unit = "dB", .Range = k_VolumeRange, .Doc = "The volume of the whole mix", .Ui = { .Label = "Volume" } },
        },
        Field<T, float>
        {
            "WaterDb",
            &T::WaterDb,
            { .Unit = "dB", .Range = k_VolumeRange, .Doc = "0 dB plays the file at its own level", .Ui = { .Label = "Water" } },
        },
        Field<T, float>
        {
            "WindDb",
            &T::WindDb,
            { .Unit = "dB", .Range = k_VolumeRange, .Doc = "0 dB plays the file at its own level", .Ui = { .Label = "Wind" } },
        },
    };
};

#endif // !OCEAN_FFT_LOOM_OCEAN_AMBIANCE_REFLECT_HPP
