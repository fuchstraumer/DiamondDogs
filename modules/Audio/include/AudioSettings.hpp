#pragma once
#ifndef DIAMOND_DOGS_AUDIO_SETTINGS_HPP
#define DIAMOND_DOGS_AUDIO_SETTINGS_HPP

namespace audio
{

inline constexpr float k_MinVolumeDb = -60.0f;
inline constexpr float k_MaxVolumeDb = 6.0f;

struct AudioSettings
{
    bool Enabled{ true };
    float VolumeDb{ 0.0f };
};

/** @brief Returns the factor that the samples are multiplied by: 0 when audio is off, and 1 at 0 dB. */
[[nodiscard]] float LinearGain(const AudioSettings& settings) noexcept;

}

#endif // !DIAMOND_DOGS_AUDIO_SETTINGS_HPP
