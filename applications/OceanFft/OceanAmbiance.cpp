#include "OceanAmbiance.hpp"
#include <algorithm>
#include <expected>
#include <format>

namespace ocean_loom
{

namespace
{
    constexpr int32_t k_LayerFadeInMilliseconds = 1000;

    [[nodiscard]] float MasterGain(const AmbianceSettings& settings) noexcept;
    [[nodiscard]] float LayerGain(const AmbianceSettings& settings, AmbianceLayer layer) noexcept;
}

const char* ToString(AmbianceLayer layer) noexcept
{
    switch (layer)
    {
    case AmbianceLayer::Invalid:
        return "Invalid";
    case AmbianceLayer::Water:
        return "Water";
    case AmbianceLayer::Wind:
        return "Wind";
    }

    return "Unknown";
}

OceanAmbiance::OceanAmbiance() noexcept
{
    layers[0].Layer = AmbianceLayer::Water;
    layers[1].Layer = AmbianceLayer::Wind;
}

void OceanAmbiance::Start(const std::filesystem::path& water_file,
                          const std::filesystem::path& wind_file,
                          const AmbianceSettings& settings)
{
    layers[0].File = water_file;
    layers[1].File = wind_file;

    if (water_file.empty() && wind_file.empty())
    {
        return;
    }

    sentMasterGain = MasterGain(settings);
    const audio::AudioResult started = system.Start(audio::AudioConfig{ .MasterGain = sentMasterGain });

    for (AmbianceLayerState& layer : layers)
    {
        if (layer.File.empty())
        {
            continue;
        }

        if (started == audio::AudioResult::Success)
        {
            startLayer(layer, settings);
            continue;
        }

        layer.Result = started;
        layer.Report = std::format("audio: {}: the output did not start: {} {}",
                                   ToString(layer.Layer),
                                   audio::ToString(started),
                                   system.FailureDetail());
    }
}

void OceanAmbiance::Stop() noexcept
{
    system.Stop();
    oneShotFiles.clear();
}

void OceanAmbiance::Apply(const AmbianceSettings& settings) noexcept
{
    // frees the voices that ended. No layer waits for its end today
    (void)system.CollectEndedVoices();

    // a refused command leaves the sent gain as it was, so the next frame sends it again
    const float masterGain = MasterGain(settings);

    if (masterGain != sentMasterGain && system.SetMasterGain(masterGain) == audio::AudioResult::Success)
    {
        sentMasterGain = masterGain;
    }

    for (AmbianceLayerState& layer : layers)
    {
        const float gain = LayerGain(settings, layer.Layer);

        if (gain != layer.SentGain && system.SetVoiceGain(layer.Voice, gain) == audio::AudioResult::Success)
        {
            layer.SentGain = gain;
        }
    }
}

std::expected<StartedOneShot, std::string> OceanAmbiance::PlayOnce(const OneShotRequest& request)
{
    const std::expected<audio::SoundId, audio::AudioResult> sound = loadOnce(request.File);

    if (!sound.has_value())
    {
        return std::unexpected{ std::format("{} for \"{}\" {}",
                                            audio::ToString(sound.error()),
                                            request.File.string(),
                                            system.FailureDetail()) };
    }

    const std::expected<audio::VoiceId, audio::AudioResult> voice = system.Play(audio::PlayRequest
    {
        .Sound = *sound,
        .Gain = audio::DecibelsToGain(request.VolumeDb),
        .FadeInMilliseconds = request.FadeInMilliseconds,
        .Looping = false,
    });

    if (!voice.has_value())
    {
        return std::unexpected{ std::string{ audio::ToString(voice.error()) } };
    }

    return StartedOneShot
    {
        .Seconds = static_cast<double>(system.SoundFrameCount(*sound)) / system.Status().SampleRate,
        .Voice = *voice,
    };
}

std::span<const AmbianceLayerState> OceanAmbiance::Layers() const noexcept
{
    return layers;
}

audio::AudioStatus OceanAmbiance::Status() const noexcept
{
    return system.Status();
}

std::expected<audio::SoundId, audio::AudioResult> OceanAmbiance::loadOnce(const std::filesystem::path& file)
{
    const auto known = std::ranges::find(oneShotFiles, file, &LoadedFile::File);

    if (known != oneShotFiles.end())
    {
        return known->Sound;
    }

    const std::expected<audio::SoundId, audio::AudioResult> sound = system.LoadSound(file);

    if (sound.has_value())
    {
        oneShotFiles.push_back(LoadedFile{ .File = file, .Sound = *sound });
    }

    return sound;
}

void OceanAmbiance::startLayer(AmbianceLayerState& layer, const AmbianceSettings& settings)
{
    const std::expected<audio::SoundId, audio::AudioResult> sound = system.LoadSound(layer.File);

    if (!sound.has_value())
    {
        layer.Result = sound.error();
        layer.Report = std::format("audio: {}: {} for \"{}\" {}",
                                   ToString(layer.Layer),
                                   audio::ToString(sound.error()),
                                   layer.File.string(),
                                   system.FailureDetail());
        return;
    }

    layer.SentGain = LayerGain(settings, layer.Layer);
    const std::expected<audio::VoiceId, audio::AudioResult> voice = system.Play(audio::PlayRequest
    {
        .Sound = *sound,
        .Gain = layer.SentGain,
        .FadeInMilliseconds = k_LayerFadeInMilliseconds,
        .Looping = true,
    });

    if (!voice.has_value())
    {
        layer.Result = voice.error();
        layer.Report = std::format("audio: {}: {}", ToString(layer.Layer), audio::ToString(voice.error()));
        return;
    }

    layer.Voice = *voice;
    layer.Result = audio::AudioResult::Success;
    layer.Seconds = static_cast<double>(system.SoundFrameCount(*sound)) / system.Status().SampleRate;
    layer.Report = std::format("audio: {}: looping \"{}\", {:.1f} s",
                               ToString(layer.Layer),
                               layer.File.filename().string(),
                               layer.Seconds);
}

namespace
{
    float MasterGain(const AmbianceSettings& settings) noexcept
    {
        return settings.Enabled ? audio::DecibelsToGain(settings.VolumeDb) : 0.0f;
    }

    float LayerGain(const AmbianceSettings& settings, AmbianceLayer layer) noexcept
    {
        return audio::DecibelsToGain(layer == AmbianceLayer::Wind ? settings.WindDb : settings.WaterDb);
    }
}

}
