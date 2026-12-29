#include "AudioSystem.hpp"
#include "SoundClip.hpp"
#include "VoicePool.hpp"
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <miniaudio.h>
#include <mimalloc.h>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace audio
{

namespace
{
    constexpr int32_t k_VolumeFadeMilliseconds = 20;

    // the frame thread's record of one pool voice
    struct VoiceSlot
    {
        uint32_t Generation{ 0u };
        bool InUse{ false };
    };

    [[nodiscard]] int64_t MillisecondsToFrames(int32_t milliseconds, int32_t sample_rate) noexcept;
    [[nodiscard]] bool IsValidGain(float gain) noexcept;
    [[nodiscard]] ma_allocation_callbacks CountedAllocation(std::atomic<int64_t>& allocation_count) noexcept;
    void* CountedMalloc(size_t byte_size, void* user_data);
    void* CountedRealloc(void* block, size_t byte_size, void* user_data);
    void CountedFree(void* block, void* user_data);
}

struct AudioSystem::State
{
    [[nodiscard]] AudioResult Submit(const AudioCommand& command) noexcept;
    // the whole audio thread: apply the commands, mix one block, report the voices that ended in it
    [[nodiscard]] int64_t RenderBlock(float* frames, int64_t frame_count) noexcept;

    static void OnDeviceData(ma_device* device, void* output, const void* input, ma_uint32 frame_count);
    static void OnDeviceNotification(const ma_device_notification* notification);

    // both threads
    CommandRing Commands;
    EventRing Events;
    std::atomic<int64_t> AllocationCount{ 0 };
    std::atomic<int32_t> RerouteCount{ 0 };

    // the audio thread, while the output runs
    ma_engine Engine{};
    VoicePool Voices;

    // frame thread. A vector of clips can grow while voices play, because a move keeps each clip's sample memory
    std::vector<SoundClip> Clips;
    std::array<VoiceSlot, k_VoiceCount> Slots{};
    std::array<int32_t, k_VoiceCount> FreeSlots{};
    std::array<VoiceId, k_VoiceCount> EndedVoices{};
    int32_t FreeSlotCount{ 0 };
    int32_t RefusedCommandCount{ 0 };
    int32_t SampleRate{ 0 };
    int32_t ChannelCount{ 0 };
    AudioOutput Output{ AudioOutput::Invalid };
    bool EngineReady{ false };
};

std::string_view ToString(AudioResult result) noexcept
{
    switch (result)
    {
    case AudioResult::Invalid:
        return "Invalid";
    case AudioResult::Success:
        return "Success";
    case AudioResult::InvalidConfig:
        return "InvalidConfig";
    case AudioResult::AlreadyStarted:
        return "AlreadyStarted";
    case AudioResult::NotStarted:
        return "NotStarted";
    case AudioResult::FileUnreadable:
        return "FileUnreadable";
    case AudioResult::DecodeFailed:
        return "DecodeFailed";
    case AudioResult::EngineFailed:
        return "EngineFailed";
    case AudioResult::DeviceFailed:
        return "DeviceFailed";
    case AudioResult::UnknownSound:
        return "UnknownSound";
    case AudioResult::InvalidRequest:
        return "InvalidRequest";
    case AudioResult::NoFreeVoice:
        return "NoFreeVoice";
    case AudioResult::StaleVoice:
        return "StaleVoice";
    case AudioResult::CommandRingFull:
        return "CommandRingFull";
    }

    return "Unknown";
}

AudioSystem::AudioSystem() noexcept = default;

AudioSystem::~AudioSystem()
{
    Stop();
}

AudioResult AudioSystem::Start(const AudioConfig& config)
{
    if (state)
    {
        return AudioResult::AlreadyStarted;
    }

    failureDetail = {};

    if (config.SampleRate <= 0 || config.ChannelCount <= 0 || config.PeriodMilliseconds <= 0 ||
        !IsValidGain(config.MasterGain) || config.Output == AudioOutput::Invalid)
    {
        return AudioResult::InvalidConfig;
    }

    state = std::make_unique<State>();
    state->Output = config.Output;
    state->SampleRate = config.SampleRate;
    state->ChannelCount = config.ChannelCount;

    // the last entry is the next one that Play takes, so voice 0 goes first
    for (int32_t i = 0; i < k_VoiceCount; ++i)
    {
        state->FreeSlots[static_cast<size_t>(i)] = k_VoiceCount - 1 - i;
    }

    state->FreeSlotCount = k_VoiceCount;
    AudioResult result = startEngine(config);

    if (result == AudioResult::Success)
    {
        result = startOutput(config);
    }

    if (result != AudioResult::Success)
    {
        Stop();
    }

    return result;
}

void AudioSystem::Stop() noexcept
{
    if (!state)
    {
        return;
    }

    // ends the audio thread first, so nothing reads the voices or the clips while they go
    if (state->EngineReady && state->Output == AudioOutput::Device)
    {
        (void)ma_engine_stop(&state->Engine);
    }

    state->Voices.Destroy();

    if (state->EngineReady)
    {
        ma_engine_uninit(&state->Engine);
    }

    state.reset();
}

std::expected<SoundId, AudioResult> AudioSystem::LoadSound(const std::filesystem::path& path)
{
    failureDetail = {};

    if (!state)
    {
        return std::unexpected{ AudioResult::NotStarted };
    }

    ClipLoadResult loaded = LoadSoundClip(path,
                                          ClipFormat{ state->SampleRate, state->ChannelCount },
                                          CountedAllocation(state->AllocationCount));

    if (loaded.Code != AudioResult::Success)
    {
        if (loaded.Backend != MA_SUCCESS)
        {
            failureDetail = ma_result_description(loaded.Backend);
        }

        return std::unexpected{ loaded.Code };
    }

    state->Clips.push_back(std::move(loaded.Clip));
    return SoundId{ .Index = static_cast<int32_t>(std::ssize(state->Clips)) - 1 };
}

int64_t AudioSystem::SoundFrameCount(SoundId sound) const noexcept
{
    if (!state || sound.Index < 0 || sound.Index >= std::ssize(state->Clips))
    {
        return 0;
    }

    return state->Clips[static_cast<size_t>(sound.Index)].FrameCount;
}

std::expected<VoiceId, AudioResult> AudioSystem::Play(const PlayRequest& request) noexcept
{
    if (!state)
    {
        return std::unexpected{ AudioResult::NotStarted };
    }

    if (request.Sound.Index < 0 || request.Sound.Index >= std::ssize(state->Clips))
    {
        return std::unexpected{ AudioResult::UnknownSound };
    }

    if (!IsValidGain(request.Gain) || request.FadeInMilliseconds < 0)
    {
        return std::unexpected{ AudioResult::InvalidRequest };
    }

    if (state->FreeSlotCount == 0)
    {
        return std::unexpected{ AudioResult::NoFreeVoice };
    }

    const SoundClip& clip = state->Clips[static_cast<size_t>(request.Sound.Index)];
    const int32_t voiceIndex = state->FreeSlots[static_cast<size_t>(state->FreeSlotCount - 1)];
    const AudioResult submitted = state->Submit(AudioCommand
    {
        .Kind = AudioCommandKind::PlayVoice,
        .Looping = request.Looping,
        .VoiceIndex = voiceIndex,
        .Gain = request.Gain,
        .FadeFrames = MillisecondsToFrames(request.FadeInMilliseconds, state->SampleRate),
        .Samples = clip.Samples.data(),
        .FrameCount = clip.FrameCount,
    });

    if (submitted != AudioResult::Success)
    {
        return std::unexpected{ submitted };
    }

    --state->FreeSlotCount;
    VoiceSlot& slot = state->Slots[static_cast<size_t>(voiceIndex)];
    slot.InUse = true;
    return VoiceId{ .Index = voiceIndex, .Generation = slot.Generation };
}

AudioResult AudioSystem::StopVoice(VoiceId voice, int32_t fade_milliseconds) noexcept
{
    if (!isActive(voice))
    {
        return AudioResult::StaleVoice;
    }

    if (fade_milliseconds < 0)
    {
        return AudioResult::InvalidRequest;
    }

    return state->Submit(AudioCommand
    {
        .Kind = AudioCommandKind::StopVoice,
        .VoiceIndex = voice.Index,
        .FadeFrames = MillisecondsToFrames(fade_milliseconds, state->SampleRate),
    });
}

AudioResult AudioSystem::SetVoiceGain(VoiceId voice, float gain) noexcept
{
    if (!isActive(voice))
    {
        return AudioResult::StaleVoice;
    }

    if (!IsValidGain(gain))
    {
        return AudioResult::InvalidRequest;
    }

    return state->Submit(AudioCommand
    {
        .Kind = AudioCommandKind::SetVoiceGain,
        .VoiceIndex = voice.Index,
        .Gain = gain,
    });
}

AudioResult AudioSystem::SetMasterGain(float gain) noexcept
{
    if (!state)
    {
        return AudioResult::NotStarted;
    }

    if (!IsValidGain(gain))
    {
        return AudioResult::InvalidRequest;
    }

    return state->Submit(AudioCommand{ .Kind = AudioCommandKind::SetMasterGain, .Gain = gain });
}

std::span<const VoiceId> AudioSystem::CollectEndedVoices() noexcept
{
    if (!state)
    {
        return {};
    }

    size_t endedCount = 0u;

    while (const std::optional<VoiceEndedEvent> event = state->Events.TryPop())
    {
        VoiceSlot& slot = state->Slots[static_cast<size_t>(event->VoiceIndex)];
        state->EndedVoices[endedCount] = VoiceId{ .Index = event->VoiceIndex, .Generation = slot.Generation };
        ++endedCount;

        slot.InUse = false;
        ++slot.Generation;
        state->FreeSlots[static_cast<size_t>(state->FreeSlotCount)] = event->VoiceIndex;
        ++state->FreeSlotCount;
    }

    return std::span<const VoiceId>{ state->EndedVoices }.first(endedCount);
}

int64_t AudioSystem::Render(std::span<float> frames) noexcept
{
    if (!state || state->Output != AudioOutput::Headless)
    {
        return 0;
    }

    return state->RenderBlock(frames.data(), std::ssize(frames) / state->ChannelCount);
}

AudioStatus AudioSystem::Status() const noexcept
{
    if (!state)
    {
        return AudioStatus{};
    }

    const ma_device* device = ma_engine_get_device(&state->Engine);

    return AudioStatus
    {
        .Playing = device == nullptr || ma_device_is_started(device) == MA_TRUE,
        .SampleRate = state->SampleRate,
        .ActiveVoiceCount = k_VoiceCount - state->FreeSlotCount,
        .RefusedCommandCount = state->RefusedCommandCount,
        .RerouteCount = state->RerouteCount.load(std::memory_order_relaxed),
        .BackendAllocationCount = state->AllocationCount.load(std::memory_order_relaxed),
    };
}

std::string_view AudioSystem::FailureDetail() const noexcept
{
    return failureDetail;
}

AudioResult AudioSystem::startEngine(const AudioConfig& config)
{
    const bool usesDevice = config.Output == AudioOutput::Device;

    ma_engine_config engineConfig = ma_engine_config_init();
    engineConfig.channels = static_cast<ma_uint32>(config.ChannelCount);
    engineConfig.sampleRate = static_cast<ma_uint32>(config.SampleRate);
    engineConfig.periodSizeInFrames =
        static_cast<ma_uint32>(MillisecondsToFrames(config.PeriodMilliseconds, config.SampleRate));
    engineConfig.defaultVolumeSmoothTimeInPCMFrames =
        static_cast<ma_uint32>(MillisecondsToFrames(k_VolumeFadeMilliseconds, config.SampleRate));
    engineConfig.allocationCallbacks = CountedAllocation(state->AllocationCount);
    engineConfig.noAutoStart = MA_TRUE;
    engineConfig.noDevice = usesDevice ? MA_FALSE : MA_TRUE;
    engineConfig.dataCallback = &State::OnDeviceData;
    engineConfig.notificationCallback = &State::OnDeviceNotification;
    engineConfig.pProcessUserData = state.get();

    const ma_result result = ma_engine_init(&engineConfig, &state->Engine);

    if (result != MA_SUCCESS)
    {
        failureDetail = ma_result_description(result);
        return usesDevice ? AudioResult::DeviceFailed : AudioResult::EngineFailed;
    }

    state->EngineReady = true;
    return AudioResult::Success;
}

AudioResult AudioSystem::startOutput(const AudioConfig& config)
{
    ma_result result = state->Voices.Create(state->Engine, config.MasterGain);

    if (result != MA_SUCCESS)
    {
        failureDetail = ma_result_description(result);
        return AudioResult::EngineFailed;
    }

    if (config.Output == AudioOutput::Device)
    {
        result = ma_engine_start(&state->Engine);
    }

    if (result != MA_SUCCESS)
    {
        failureDetail = ma_result_description(result);
        return AudioResult::DeviceFailed;
    }

    return AudioResult::Success;
}

bool AudioSystem::isActive(VoiceId voice) const noexcept
{
    if (!state || voice.Index < 0 || voice.Index >= k_VoiceCount)
    {
        return false;
    }

    const VoiceSlot& slot = state->Slots[static_cast<size_t>(voice.Index)];
    return slot.InUse && slot.Generation == voice.Generation;
}

AudioResult AudioSystem::State::Submit(const AudioCommand& command) noexcept
{
    if (Commands.TryPush(command))
    {
        return AudioResult::Success;
    }

    ++RefusedCommandCount;
    return AudioResult::CommandRingFull;
}

int64_t AudioSystem::State::RenderBlock(float* frames, int64_t frame_count) noexcept
{
    while (const std::optional<AudioCommand> command = Commands.TryPop())
    {
        Voices.Apply(*command);
    }

    ma_uint64 framesRead = 0u;
    (void)ma_engine_read_pcm_frames(&Engine, frames, static_cast<ma_uint64>(frame_count), &framesRead);
    Voices.ReportEndedVoices(Events);
    return static_cast<int64_t>(framesRead);
}

void AudioSystem::State::OnDeviceData(ma_device* device, void* output, const void* input, ma_uint32 frame_count)
{
    (void)input;
    // the engine is the device's user data, and it carries ours
    const ma_engine* engine = static_cast<const ma_engine*>(device->pUserData);
    (void)static_cast<State*>(engine->pProcessUserData)->RenderBlock(static_cast<float*>(output), frame_count);
}

// runs on a thread that miniaudio or Windows owns
void AudioSystem::State::OnDeviceNotification(const ma_device_notification* notification)
{
    if (notification->type == ma_device_notification_type_rerouted)
    {
        const ma_engine* engine = static_cast<const ma_engine*>(notification->pDevice->pUserData);
        static_cast<State*>(engine->pProcessUserData)->RerouteCount.fetch_add(1, std::memory_order_relaxed);
    }
}

float DecibelsToGain(float decibels) noexcept
{
    return std::pow(10.0f, decibels / 20.0f);
}

namespace
{
    int64_t MillisecondsToFrames(int32_t milliseconds, int32_t sample_rate) noexcept
    {
        return (static_cast<int64_t>(milliseconds) * sample_rate) / 1000;
    }

    // false for NaN too
    bool IsValidGain(float gain) noexcept
    {
        return gain >= 0.0f && std::isfinite(gain);
    }

    ma_allocation_callbacks CountedAllocation(std::atomic<int64_t>& allocation_count) noexcept
    {
        return ma_allocation_callbacks
        {
            .pUserData = &allocation_count,
            .onMalloc = &CountedMalloc,
            .onRealloc = &CountedRealloc,
            .onFree = &CountedFree,
        };
    }

    void* CountedMalloc(size_t byte_size, void* user_data)
    {
        static_cast<std::atomic<int64_t>*>(user_data)->fetch_add(1, std::memory_order_relaxed);
        return mi_malloc(byte_size);
    }

    void* CountedRealloc(void* block, size_t byte_size, void* user_data)
    {
        static_cast<std::atomic<int64_t>*>(user_data)->fetch_add(1, std::memory_order_relaxed);
        return mi_realloc(block, byte_size);
    }

    void CountedFree(void* block, void* user_data)
    {
        (void)user_data;
        mi_free(block);
    }
}

}
