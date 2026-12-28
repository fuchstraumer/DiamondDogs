#include "AudioSystem.hpp"
#include "AudioSettings.hpp"
#include "SoundClip.hpp"
#include <miniaudio.h>
#include <mimalloc.h>
#include <atomic>
#include <cstddef>
#include <utility>
#include <vector>

namespace audio
{

namespace
{
    constexpr int32_t k_VolumeFadeMilliseconds = 20;

    [[nodiscard]] int32_t MillisecondsToFrames(int32_t milliseconds, int32_t sample_rate) noexcept;
    [[nodiscard]] ma_allocation_callbacks CountedAllocation(std::atomic<int64_t>& allocation_count) noexcept;
    void* CountedMalloc(size_t byte_size, void* user_data);
    void* CountedRealloc(void* block, size_t byte_size, void* user_data);
    void CountedFree(void* block, void* user_data);
    void OnDeviceNotification(const ma_device_notification* notification);
}

struct AudioSystem::State
{
    ma_engine Engine{};
    ma_audio_buffer_ref LoopSource{};
    ma_sound LoopSound{};
    SoundClip Clip;
    std::atomic<int64_t> AllocationCount{ 0 };
    std::atomic<int32_t> RerouteCount{ 0 };
    AudioOutput Output{ AudioOutput::Invalid };
    bool EngineReady{ false };
    bool SoundReady{ false };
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
    case AudioResult::FileUnreadable:
        return "FileUnreadable";
    case AudioResult::DecodeFailed:
        return "DecodeFailed";
    case AudioResult::EngineFailed:
        return "EngineFailed";
    case AudioResult::DeviceFailed:
        return "DeviceFailed";
    }

    return "Unknown";
}

AudioSystem::AudioSystem() noexcept = default;

AudioSystem::~AudioSystem()
{
    Stop();
}

AudioResult AudioSystem::Start(const AudioConfig& config, const AudioSettings& settings)
{
    if (state)
    {
        return AudioResult::AlreadyStarted;
    }

    failureDetail = {};

    if (config.SampleRate <= 0 || config.ChannelCount <= 0 || config.PeriodMilliseconds <= 0 ||
        config.Output == AudioOutput::Invalid)
    {
        return AudioResult::InvalidConfig;
    }

    state = std::make_unique<State>();
    state->Output = config.Output;

    ClipLoadResult loaded = LoadSoundClip(config.LoopFile,
                                          ClipFormat{ config.SampleRate, config.ChannelCount },
                                          CountedAllocation(state->AllocationCount));
    AudioResult result = loaded.Code;

    if (result == AudioResult::Success)
    {
        state->Clip = std::move(loaded.Clip);
        result = startEngine(config);
    }
    else if (loaded.Backend != MA_SUCCESS)
    {
        failureDetail = ma_result_description(loaded.Backend);
    }

    if (result == AudioResult::Success)
    {
        result = startLoop(settings);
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

    // ends the audio thread first, so nothing reads the sound while it goes
    if (state->EngineReady && state->Output == AudioOutput::Device)
    {
        (void)ma_engine_stop(&state->Engine);
    }

    if (state->SoundReady)
    {
        ma_sound_uninit(&state->LoopSound);
        ma_audio_buffer_ref_uninit(&state->LoopSource);
    }

    if (state->EngineReady)
    {
        ma_engine_uninit(&state->Engine);
    }

    state.reset();
}

void AudioSystem::Apply(const AudioSettings& settings) noexcept
{
    if (state)
    {
        ma_sound_set_volume(&state->LoopSound, LinearGain(settings));
    }
}

int64_t AudioSystem::Render(std::span<float> frames) noexcept
{
    if (!state || state->Output != AudioOutput::Headless)
    {
        return 0;
    }

    const size_t frameCount = frames.size() / static_cast<size_t>(state->Clip.ChannelCount);
    ma_uint64 framesRead = 0u;
    (void)ma_engine_read_pcm_frames(&state->Engine, frames.data(), frameCount, &framesRead);
    return static_cast<int64_t>(framesRead);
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
        .SampleRate = static_cast<int32_t>(ma_engine_get_sample_rate(&state->Engine)),
        .LoopFrameCount = state->Clip.FrameCount,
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
    engineConfig.notificationCallback = &OnDeviceNotification;
    engineConfig.pProcessUserData = &state->RerouteCount;

    const ma_result result = ma_engine_init(&engineConfig, &state->Engine);

    if (result != MA_SUCCESS)
    {
        failureDetail = ma_result_description(result);
        return usesDevice ? AudioResult::DeviceFailed : AudioResult::EngineFailed;
    }

    state->EngineReady = true;
    return AudioResult::Success;
}

AudioResult AudioSystem::startLoop(const AudioSettings& settings)
{
    constexpr ma_uint32 k_LoopFlags = MA_SOUND_FLAG_LOOPING | MA_SOUND_FLAG_NO_PITCH | MA_SOUND_FLAG_NO_SPATIALIZATION;

    ma_result result = ma_audio_buffer_ref_init(ma_format_f32,
                                                static_cast<ma_uint32>(state->Clip.ChannelCount),
                                                state->Clip.Samples.data(),
                                                static_cast<ma_uint64>(state->Clip.FrameCount),
                                                &state->LoopSource);

    if (result == MA_SUCCESS)
    {
        state->LoopSource.sampleRate = ma_engine_get_sample_rate(&state->Engine);
        result = ma_sound_init_from_data_source(&state->Engine,
                                                &state->LoopSource,
                                                k_LoopFlags,
                                                nullptr,
                                                &state->LoopSound);
    }

    if (result != MA_SUCCESS)
    {
        failureDetail = ma_result_description(result);
        return AudioResult::EngineFailed;
    }

    state->SoundReady = true;

    // miniaudio never fades the first volume change of a sound. Spend it here on silence, before the output runs, so
    // that the loop fades in and every later change fades too
    const ma_uint32 primeFrames = ma_node_graph_get_processing_size_in_frames(ma_engine_get_node_graph(&state->Engine));
    std::vector<float> discarded(static_cast<size_t>(primeFrames) * static_cast<size_t>(state->Clip.ChannelCount));
    ma_sound_set_volume(&state->LoopSound, 0.0f);
    result = ma_sound_start(&state->LoopSound);

    if (result == MA_SUCCESS)
    {
        result = ma_engine_read_pcm_frames(&state->Engine, discarded.data(), primeFrames, nullptr);
    }

    if (result == MA_SUCCESS)
    {
        result = ma_sound_seek_to_pcm_frame(&state->LoopSound, 0u);
    }

    if (result != MA_SUCCESS)
    {
        failureDetail = ma_result_description(result);
        return AudioResult::EngineFailed;
    }

    Apply(settings);

    if (state->Output == AudioOutput::Device)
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

namespace
{
    int32_t MillisecondsToFrames(int32_t milliseconds, int32_t sample_rate) noexcept
    {
        return static_cast<int32_t>((static_cast<int64_t>(milliseconds) * sample_rate) / 1000);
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

    // runs on a thread that miniaudio or Windows owns
    void OnDeviceNotification(const ma_device_notification* notification)
    {
        if (notification->type == ma_device_notification_type_rerouted)
        {
            // the engine is the device's user data, and it carries ours
            const ma_engine* engine = static_cast<const ma_engine*>(notification->pDevice->pUserData);
            static_cast<std::atomic<int32_t>*>(engine->pProcessUserData)->fetch_add(1, std::memory_order_relaxed);
        }
    }
}

}
