#pragma once
#ifndef DIAMOND_DOGS_AUDIO_VOICE_POOL_HPP
#define DIAMOND_DOGS_AUDIO_VOICE_POOL_HPP
#include "containers/SpscRing.hpp"
#include <miniaudio.h>
#include <array>
#include <cstdint>

namespace audio
{

inline constexpr int32_t k_VoiceCount = 64;

enum class AudioCommandKind : uint8_t
{
    Invalid = 0,
    PlayVoice,
    StopVoice,
    SetVoiceGain,
    SetMasterGain,
};

/** @brief One message from the frame thread to the audio thread. Each kind reads only the fields it needs. */
struct AudioCommand
{
    AudioCommandKind Kind{ AudioCommandKind::Invalid };
    bool Looping{ false };
    int32_t VoiceIndex{ -1 };
    float Gain{ 0.0f };
    // the length of the fade in for PlayVoice, and of the fade out for StopVoice
    int64_t FadeFrames{ 0 };
    // PlayVoice only. The samples stay valid and unchanged until the output has stopped
    const float* Samples{ nullptr };
    int64_t FrameCount{ 0 };
};

struct VoiceEndedEvent
{
    int32_t VoiceIndex{ -1 };
};

using CommandRing = SpscRing<AudioCommand, 256>;
// a voice has at most one end that the frame thread has not read, so a push into this ring cannot fail
using EventRing = SpscRing<VoiceEndedEvent, 64>;
static_assert(k_VoiceCount <= 64);

/** @brief A fixed set of miniaudio sounds that all exist and stay attached from Create to Destroy. The audio thread
 * reuses them, so playing a sound allocates nothing and changes no node connection. */
class VoicePool
{
public:
    VoicePool() noexcept = default;
    VoicePool(const VoicePool&) = delete;
    VoicePool& operator=(const VoicePool&) = delete;

    // frame thread, while the output does not run
    [[nodiscard]] ma_result Create(ma_engine& engine, float master_gain);
    void Destroy() noexcept;

    // audio thread
    void Apply(const AudioCommand& command) noexcept;
    void ReportEndedVoices(EventRing& events) noexcept;

private:
    struct Voice
    {
        ma_audio_buffer_ref Source{};
        ma_sound Sound{};
        bool Active{ false };
        bool Stopping{ false };
    };

    void playVoice(const AudioCommand& command) noexcept;
    void stopVoice(const AudioCommand& command) noexcept;
    void setVoiceGain(const AudioCommand& command) noexcept;

    ma_sound_group master{};
    std::array<Voice, k_VoiceCount> voices{};
    int32_t createdVoiceCount{ 0 };
    bool masterCreated{ false };
};

}

#endif // !DIAMOND_DOGS_AUDIO_VOICE_POOL_HPP
