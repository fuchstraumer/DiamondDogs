#pragma once
#ifndef DIAMOND_DOGS_AUDIO_SOUND_CLIP_HPP
#define DIAMOND_DOGS_AUDIO_SOUND_CLIP_HPP
#include "AudioSystem.hpp"
#include <miniaudio.h>
#include <cstdint>
#include <filesystem>
#include <vector>

namespace audio
{

struct SoundClip
{
    // interleaved
    std::vector<float> Samples;
    int32_t ChannelCount{ 0 };
    int64_t FrameCount{ 0 };
};

struct ClipFormat
{
    int32_t SampleRate{ 0 };
    int32_t ChannelCount{ 0 };
};

struct ClipLoadResult
{
    AudioResult Code{ AudioResult::Invalid };
    ma_result Backend{ MA_SUCCESS };
    SoundClip Clip;
};

/** @brief Decodes a WAV, FLAC or MP3 file into memory, and converts it to `format`. */
[[nodiscard]] ClipLoadResult LoadSoundClip(const std::filesystem::path& path,
                                           ClipFormat format,
                                           const ma_allocation_callbacks& allocation);

}

#endif // !DIAMOND_DOGS_AUDIO_SOUND_CLIP_HPP
