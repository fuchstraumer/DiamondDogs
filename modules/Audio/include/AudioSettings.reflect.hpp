#pragma once
#ifndef DIAMOND_DOGS_AUDIO_SETTINGS_REFLECT_HPP
#define DIAMOND_DOGS_AUDIO_SETTINGS_REFLECT_HPP
#include "AudioSettings.hpp"
#include "reflect/Describe.hpp"
#include <string_view>
#include <tuple>

template<>
struct foundation::reflect::Describe<audio::AudioSettings>
{
    using T = audio::AudioSettings;

    static constexpr std::string_view Name{ "audio.AudioSettings" };
    static constexpr std::string_view Doc{ "The ambiance loop: on or off, and its volume" };

    static constexpr std::tuple Fields
    {
        Field<T, bool>{ "Enabled", &T::Enabled, { .Doc = "Off fades to silence. The loop keeps its place" } },
        Field<T, float>
        {
            "VolumeDb",
            &T::VolumeDb,
            {
                .Unit = "dB",
                .Range = FieldRange{ audio::k_MinVolumeDb, audio::k_MaxVolumeDb },
                .Doc = "0 dB plays the file at its own level",
                .Ui = { .Label = "Volume" },
            },
        },
    };
};

#endif // !DIAMOND_DOGS_AUDIO_SETTINGS_REFLECT_HPP
