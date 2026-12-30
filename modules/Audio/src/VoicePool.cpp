#include "VoicePool.hpp"
#include <cstddef>

namespace audio
{

namespace
{
    constexpr ma_uint32 k_NodeFlags = MA_SOUND_FLAG_NO_PITCH | MA_SOUND_FLAG_NO_SPATIALIZATION;
    constexpr ma_uint64 k_NoStopTime = ~ma_uint64{ 0u };

    void SetGainWithoutFade(ma_sound& sound, float gain) noexcept;
    void StartFade(ma_sound& sound, int64_t fade_frames) noexcept;
    [[nodiscard]] bool HasEnded(const ma_sound& sound) noexcept;
}

ma_result VoicePool::Create(ma_engine& engine, float master_gain)
{
    ma_result result = ma_sound_group_init(&engine, k_NodeFlags, nullptr, &master);

    if (result != MA_SUCCESS)
    {
        return result;
    }

    masterCreated = true;
    ma_sound_group_set_volume(&master, master_gain);

    for (Voice& voice : voices)
    {
        result = ma_audio_buffer_ref_init(ma_format_f32, ma_engine_get_channels(&engine), nullptr, 0u, &voice.Source);

        if (result != MA_SUCCESS)
        {
            return result;
        }

        voice.Source.sampleRate = ma_engine_get_sample_rate(&engine);
        result = ma_sound_init_from_data_source(&engine, &voice.Source, k_NodeFlags, &master, &voice.Sound);

        if (result != MA_SUCCESS)
        {
            ma_audio_buffer_ref_uninit(&voice.Source);
            return result;
        }

        ++createdVoiceCount;
    }

    return MA_SUCCESS;
}

void VoicePool::Destroy() noexcept
{
    for (int32_t i = 0; i < createdVoiceCount; ++i)
    {
        Voice& voice = voices[static_cast<size_t>(i)];
        ma_sound_uninit(&voice.Sound);
        ma_audio_buffer_ref_uninit(&voice.Source);
    }

    createdVoiceCount = 0;

    if (masterCreated)
    {
        ma_sound_group_uninit(&master);
        masterCreated = false;
    }
}

void VoicePool::Apply(const AudioCommand& command) noexcept
{
    switch (command.Kind)
    {
    case AudioCommandKind::PlayVoice:
        playVoice(command);
        break;
    case AudioCommandKind::StopVoice:
        stopVoice(command);
        break;
    case AudioCommandKind::SetVoiceGain:
        setVoiceGain(command);
        break;
    case AudioCommandKind::SetMasterGain:
        ma_sound_group_set_volume(&master, command.Gain);
        break;
    case AudioCommandKind::Invalid:
        break;
    }
}

void VoicePool::ReportEndedVoices(EventRing& events) noexcept
{
    for (int32_t i = 0; i < k_VoiceCount; ++i)
    {
        Voice& voice = voices[static_cast<size_t>(i)];

        if (!voice.Active || !HasEnded(voice.Sound))
        {
            continue;
        }

        (void)ma_sound_stop(&voice.Sound);
        voice.Active = false;
        voice.Stopping = false;
        (void)events.TryPush(VoiceEndedEvent{ .VoiceIndex = i });
    }
}

void VoicePool::playVoice(const AudioCommand& command) noexcept
{
    Voice& voice = voices[static_cast<size_t>(command.VoiceIndex)];
    ma_sound& sound = voice.Sound;

    (void)ma_audio_buffer_ref_set_data(&voice.Source, command.Samples, static_cast<ma_uint64>(command.FrameCount));
    ma_sound_set_looping(&sound, command.Looping ? MA_TRUE : MA_FALSE);

    // a stopped sound keeps up to one block of its old samples, its gain, its fade and its stop time
    sound.processingCacheFramesRemaining = 0u;
    SetGainWithoutFade(sound, command.Gain);
    StartFade(sound, command.FadeFrames);
    ma_sound_set_stop_time_in_pcm_frames(&sound, k_NoStopTime);

    (void)ma_sound_start(&sound);
    voice.Active = true;
    voice.Stopping = false;
}

void VoicePool::stopVoice(const AudioCommand& command) noexcept
{
    Voice& voice = voices[static_cast<size_t>(command.VoiceIndex)];

    // the voice can end by itself before the frame thread hears of it
    if (!voice.Active || voice.Stopping)
    {
        return;
    }

    (void)ma_sound_stop_with_fade_in_pcm_frames(&voice.Sound, static_cast<ma_uint64>(command.FadeFrames));
    voice.Stopping = true;
}

void VoicePool::setVoiceGain(const AudioCommand& command) noexcept
{
    Voice& voice = voices[static_cast<size_t>(command.VoiceIndex)];

    if (voice.Active)
    {
        ma_sound_set_volume(&voice.Sound, command.Gain);
    }
}

namespace
{
    // miniaudio fades from the last gain that it applied, so a reused voice would start at the gain of its last sound
    void SetGainWithoutFade(ma_sound& sound, float gain) noexcept
    {
        ma_engine_node& node = sound.engineNode;
        (void)ma_gainer_set_gain(&node.volumeGainer, gain);
        node.volumeGainer.t = node.volumeGainer.config.smoothTimeInFrames;
        node.oldVolume = gain;
        ma_sound_set_volume(&sound, gain);
    }

    // the direct call sets the level that a stop in the same block fades from. The second call replaces a pending fade
    void StartFade(ma_sound& sound, int64_t fade_frames) noexcept
    {
        const float firstLevel = fade_frames > 0 ? 0.0f : 1.0f;
        const ma_uint64 length = static_cast<ma_uint64>(fade_frames);
        ma_fader_set_fade(&sound.engineNode.fader, firstLevel, 1.0f, length);
        ma_sound_set_fade_in_pcm_frames(&sound, firstLevel, 1.0f, length);
    }

    // ma_sound_is_playing stays true on the exact frame of the stop time
    bool HasEnded(const ma_sound& sound) noexcept
    {
        const ma_uint64 now = ma_engine_get_time_in_pcm_frames(sound.engineNode.pEngine);
        return ma_sound_at_end(&sound) == MA_TRUE || ma_node_get_state_time(&sound, ma_node_state_stopped) <= now;
    }
}

}
