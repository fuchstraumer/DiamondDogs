#pragma once
#ifndef DIAMOND_DOGS_AUDIO_SYSTEM_HPP
#define DIAMOND_DOGS_AUDIO_SYSTEM_HPP
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string_view>

namespace audio
{

struct AudioSettings;

enum class AudioResult : uint8_t
{
    Invalid = 0,
    Success,
    InvalidConfig,
    AlreadyStarted,
    FileUnreadable,
    DecodeFailed,
    EngineFailed,
    DeviceFailed,
};

[[nodiscard]] std::string_view ToString(AudioResult result) noexcept;

enum class AudioOutput : uint8_t
{
    Invalid = 0,
    // the default playback device. miniaudio follows the system when the default changes
    Device,
    // no device: the caller pulls the frames with Render
    Headless,
};

struct AudioConfig
{
    std::filesystem::path LoopFile;
    int32_t SampleRate{ 48000 };
    int32_t ChannelCount{ 2 };
    int32_t PeriodMilliseconds{ 10 };
    AudioOutput Output{ AudioOutput::Device };
};

struct AudioStatus
{
    bool Playing{ false };
    int32_t SampleRate{ 0 };
    int64_t LoopFrameCount{ 0 };
    // how often the output moved to another device
    int32_t RerouteCount{ 0 };
    // every allocation that miniaudio made since Start
    int64_t BackendAllocationCount{ 0 };
};

/** @brief Plays one looping sound file. The README, section "Threads", explains what each thread may touch. Every
 * member function is for the frame thread. */
class AudioSystem final
{
public:
    AudioSystem() noexcept;
    ~AudioSystem();
    AudioSystem(const AudioSystem&) = delete;
    AudioSystem& operator=(const AudioSystem&) = delete;

    /** @brief Decodes the whole file into memory, then starts the output. Blocks until both are done. */
    [[nodiscard]] AudioResult Start(const AudioConfig& config, const AudioSettings& settings);
    /** @brief Stops the output and frees the sound. Does nothing when audio is not started. */
    void Stop() noexcept;

    /** @brief Sets the volume that the audio thread fades to. Call it once per frame. */
    void Apply(const AudioSettings& settings) noexcept;
    /** @brief Fills `frames` with interleaved samples, and returns the frame count. Headless output only. */
    [[nodiscard]] int64_t Render(std::span<float> frames) noexcept;

    [[nodiscard]] AudioStatus Status() const noexcept;
    /** @brief Returns miniaudio's description of the last failure. Empty when miniaudio reported none. */
    [[nodiscard]] std::string_view FailureDetail() const noexcept;

private:
    struct State;

    [[nodiscard]] AudioResult startEngine(const AudioConfig& config);
    [[nodiscard]] AudioResult startLoop(const AudioSettings& settings);

    std::unique_ptr<State> state;
    std::string_view failureDetail;
};

}

#endif // !DIAMOND_DOGS_AUDIO_SYSTEM_HPP
