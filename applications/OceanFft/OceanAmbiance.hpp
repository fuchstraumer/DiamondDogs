#pragma once
#ifndef OCEAN_FFT_LOOM_OCEAN_AMBIANCE_HPP
#define OCEAN_FFT_LOOM_OCEAN_AMBIANCE_HPP
#include "AudioSystem.hpp"
#include <array>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace ocean_loom
{

inline constexpr float k_MinVolumeDb = -60.0f;
inline constexpr float k_MaxVolumeDb = 6.0f;

struct AmbianceSettings
{
    bool Enabled{ true };
    float VolumeDb{ 0.0f };
    float WaterDb{ 0.0f };
    float WindDb{ 0.0f };
};

enum class AmbianceLayer : uint8_t
{
    Invalid = 0,
    Water,
    Wind,
};

inline constexpr int32_t k_AmbianceLayerCount = 2;

struct AmbianceLayerState
{
    AmbianceLayer Layer{ AmbianceLayer::Invalid };
    // empty: nobody asked for this layer
    std::filesystem::path File;
    // the outcome of the load and the play, as a line for the log
    std::string Report;
    double Seconds{ 0.0 };
    audio::AudioResult Result{ audio::AudioResult::Invalid };
    audio::VoiceId Voice;
    float SentGain{ 0.0f };
};

struct OneShotRequest
{
    std::filesystem::path File;
    float VolumeDb{ 0.0f };
    int32_t FadeInMilliseconds{ 0 };
};

struct StartedOneShot
{
    double Seconds{ 0.0 };
    audio::VoiceId Voice;
};

[[nodiscard]] const char* ToString(AmbianceLayer layer) noexcept;

/** @brief Loops one sound per layer, and sends the settings to the audio thread when they change. Frame thread only. */
class OceanAmbiance
{
public:
    OceanAmbiance() noexcept;

    /** @brief Starts the output if a layer has a file, and blocks while the files decode. A layer that fails stays
     * silent and the others play. */
    void Start(const std::filesystem::path& water_file, const std::filesystem::path& wind_file, const AmbianceSettings& settings);
    void Stop() noexcept;
    /** @brief Call this once per frame. */
    void Apply(const AmbianceSettings& settings) noexcept;

    /** @brief Plays a file once over the layers, or returns the reason why not. The first play of a file blocks while it
     * decodes. */
    [[nodiscard]] std::expected<StartedOneShot, std::string> PlayOnce(const OneShotRequest& request);

    [[nodiscard]] std::span<const AmbianceLayerState> Layers() const noexcept;
    [[nodiscard]] audio::AudioStatus Status() const noexcept;

private:
    struct LoadedFile
    {
        std::filesystem::path File;
        audio::SoundId Sound;
    };

    [[nodiscard]] std::expected<audio::SoundId, audio::AudioResult> loadOnce(const std::filesystem::path& file);
    void startLayer(AmbianceLayerState& layer, const AmbianceSettings& settings);

    audio::AudioSystem system;
    std::array<AmbianceLayerState, k_AmbianceLayerCount> layers;
    std::vector<LoadedFile> oneShotFiles;
    float sentMasterGain{ 0.0f };
};

}

#endif // !OCEAN_FFT_LOOM_OCEAN_AMBIANCE_HPP
