#pragma once
#ifndef DIAMOND_DOGS_AUDIO_SYSTEM_HPP
#define DIAMOND_DOGS_AUDIO_SYSTEM_HPP
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <span>
#include <string_view>

namespace audio
{

enum class AudioResult : uint8_t
{
    Invalid = 0,
    Success,
    InvalidConfig,
    AlreadyStarted,
    NotStarted,
    FileUnreadable,
    DecodeFailed,
    EngineFailed,
    DeviceFailed,
    UnknownSound,
    InvalidRequest,
    NoFreeVoice,
    // the voice has ended, or the id never named one
    StaleVoice,
    // the audio thread has not read the older commands yet. Try again in a later frame
    CommandRingFull,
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
    int32_t SampleRate{ 48000 };
    int32_t ChannelCount{ 2 };
    int32_t PeriodMilliseconds{ 10 };
    float MasterGain{ 1.0f };
    AudioOutput Output{ AudioOutput::Device };
};

struct SoundId
{
    int32_t Index{ -1 };
};

/** @brief Identifies one playback of a sound. It becomes stale when that playback ends, and is never used again. */
struct VoiceId
{
    int32_t Index{ -1 };
    uint32_t Generation{ 0u };

    [[nodiscard]] bool operator==(const VoiceId&) const noexcept = default;
};

struct PlayRequest
{
    SoundId Sound;
    float Gain{ 1.0f };
    int32_t FadeInMilliseconds{ 0 };
    bool Looping{ false };
};

struct AudioStatus
{
    bool Playing{ false };
    int32_t SampleRate{ 0 };
    // the voices whose end CollectEndedVoices has not returned
    int32_t ActiveVoiceCount{ 0 };
    // how often a full command ring refused a command
    int32_t RefusedCommandCount{ 0 };
    // how often the output moved to another device
    int32_t RerouteCount{ 0 };
    // every allocation that miniaudio made since Start
    int64_t BackendAllocationCount{ 0 };
};

/** @brief Plays sounds on a fixed pool of voices. The README, section "Threads", explains what each thread may touch.
 * Every member function is for the frame thread, and none of them waits for the audio thread except Stop. */
class AudioSystem final
{
public:
    AudioSystem() noexcept;
    ~AudioSystem();
    AudioSystem(const AudioSystem&) = delete;
    AudioSystem& operator=(const AudioSystem&) = delete;

    /** @brief Creates the voices and starts the output, which is silent until Play. */
    [[nodiscard]] AudioResult Start(const AudioConfig& config);
    /** @brief Stops the output and frees every voice and sound. Does nothing when audio is not started. */
    void Stop() noexcept;

    /** @brief Decodes a whole WAV, FLAC or MP3 file into memory. Blocks until that is done. The sound stays loaded
     * until Stop. */
    [[nodiscard]] std::expected<SoundId, AudioResult> LoadSound(const std::filesystem::path& path);
    /** @brief Returns the length of a sound at the engine rate, or 0 for an unknown sound. */
    [[nodiscard]] int64_t SoundFrameCount(SoundId sound) const noexcept;

    [[nodiscard]] std::expected<VoiceId, AudioResult> Play(const PlayRequest& request) noexcept;
    /** @brief Fades a voice out and then ends it. The id stays valid until CollectEndedVoices returns it. */
    [[nodiscard]] AudioResult StopVoice(VoiceId voice, int32_t fade_milliseconds) noexcept;
    /** @brief Sets the gain that the voice fades to over 20 ms. */
    [[nodiscard]] AudioResult SetVoiceGain(VoiceId voice, float gain) noexcept;
    /** @brief Sets the gain that the whole mix fades to over 20 ms. */
    [[nodiscard]] AudioResult SetMasterGain(float gain) noexcept;

    /** @brief Returns the voices that ended since the last call, and frees them for Play. Call it once per frame. The
     * span is valid until the next call. */
    [[nodiscard]] std::span<const VoiceId> CollectEndedVoices() noexcept;

    /** @brief Fills `frames` with interleaved samples, and returns the frame count. Headless output only. */
    [[nodiscard]] int64_t Render(std::span<float> frames) noexcept;

    [[nodiscard]] AudioStatus Status() const noexcept;
    /** @brief Returns miniaudio's description of the last failure. Empty when miniaudio reported none. */
    [[nodiscard]] std::string_view FailureDetail() const noexcept;

private:
    struct State;

    [[nodiscard]] AudioResult startEngine(const AudioConfig& config);
    [[nodiscard]] AudioResult startOutput(const AudioConfig& config);
    [[nodiscard]] bool isActive(VoiceId voice) const noexcept;

    std::unique_ptr<State> state;
    std::string_view failureDetail;
};

/** @brief Returns the factor that the samples are multiplied by: 1 at 0 dB. */
[[nodiscard]] float DecibelsToGain(float decibels) noexcept;

}

#endif // !DIAMOND_DOGS_AUDIO_SYSTEM_HPP
