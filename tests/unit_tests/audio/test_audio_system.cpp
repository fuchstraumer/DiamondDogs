#include "AudioSettings.hpp"
#include "AudioSystem.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <numbers>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    constexpr int32_t k_EngineRate = 48000;
    constexpr size_t k_Channels = 2u;
    // 20 ms at 48 kHz
    constexpr int64_t k_FadeFrames = 960;

    enum class WavSample : uint8_t
    {
        Invalid = 0,
        Float32,
        Int24,
    };

    struct TemporaryFile
    {
        explicit TemporaryFile(std::string_view name);
        ~TemporaryFile();
        TemporaryFile(const TemporaryFile&) = delete;
        TemporaryFile& operator=(const TemporaryFile&) = delete;

        void Write(std::string_view bytes) const;

        std::filesystem::path Path;
    };

    template<typename T>
    void AppendValue(std::string& bytes, T value)
    {
        char raw[sizeof(T)];
        std::memcpy(raw, &value, sizeof(T));
        bytes.append(raw, sizeof(T));
    }

    [[nodiscard]] std::string MakeWav(std::span<const float> samples, int32_t sample_rate, WavSample kind);
    [[nodiscard]] audio::AudioConfig HeadlessConfig(const std::filesystem::path& path);
    [[nodiscard]] std::vector<float> RenderFrames(audio::AudioSystem& system, int64_t frame_count, int64_t block_frames);
    [[nodiscard]] float LargestStep(std::span<const float> samples);
    // no two neighbours are equal, so a loop that wraps one frame early or late does not match
    [[nodiscard]] std::vector<float> MakePattern(size_t frame_count);
}

TEST(AudioSystem, LoopsTheFileSampleExact)
{
    constexpr size_t k_LoopFrames = 1009u;
    const std::vector<float> pattern = MakePattern(k_LoopFrames);
    const TemporaryFile file{ "dd_audio_loop.wav" };
    file.Write(MakeWav(pattern, k_EngineRate, WavSample::Float32));

    for (const int64_t blockFrames : { int64_t{ 128 }, int64_t{ 480 }, int64_t{ 1024 } })
    {
        audio::AudioSystem system;
        ASSERT_EQ(system.Start(HeadlessConfig(file.Path), audio::AudioSettings{}), audio::AudioResult::Success);
        EXPECT_EQ(system.Status().LoopFrameCount, static_cast<int64_t>(k_LoopFrames));

        const std::vector<float> rendered = RenderFrames(system, 8192, blockFrames);
        int64_t mismatches = 0;

        // the first fade ends within the block that follows it
        for (size_t frame = static_cast<size_t>(k_FadeFrames); frame < rendered.size() / k_Channels; ++frame)
        {
            for (size_t channel = 0u; channel < k_Channels; ++channel)
            {
                const float expected = pattern[((frame % k_LoopFrames) * k_Channels) + channel];
                mismatches += rendered[(frame * k_Channels) + channel] != expected ? 1 : 0;
            }
        }

        EXPECT_EQ(mismatches, 0) << "block of " << blockFrames;
    }
}

TEST(AudioSystem, VolumeChangesFade)
{
    constexpr float k_Level = 0.5f;
    const std::vector<float> constant(4800u * k_Channels, k_Level);
    const TemporaryFile file{ "dd_audio_constant.wav" };
    file.Write(MakeWav(constant, k_EngineRate, WavSample::Float32));

    audio::AudioSystem system;
    audio::AudioSettings settings{};
    ASSERT_EQ(system.Start(HeadlessConfig(file.Path), settings), audio::AudioResult::Success);

    std::vector<float> rendered = RenderFrames(system, 4800, 480);
    EXPECT_FLOAT_EQ(rendered.back(), k_Level);

    settings.Enabled = false;
    system.Apply(settings);
    rendered.append_range(RenderFrames(system, 4800, 480));
    EXPECT_EQ(rendered.back(), 0.0f);

    settings.Enabled = true;
    settings.VolumeDb = -6.0f;
    system.Apply(settings);
    rendered.append_range(RenderFrames(system, 4800, 480));
    EXPECT_NEAR(rendered.back(), k_Level * 0.501187f, 1.0e-5f);

    // a full fade spreads the level over 960 frames
    EXPECT_EQ(rendered.front(), 0.0f);
    EXPECT_LT(LargestStep(rendered), (k_Level / static_cast<float>(k_FadeFrames)) * 1.5f);
}

TEST(AudioSystem, RenderingDoesNotAllocate)
{
    const TemporaryFile file{ "dd_audio_allocation.wav" };
    file.Write(MakeWav(MakePattern(1009u), k_EngineRate, WavSample::Float32));

    audio::AudioSystem system;
    audio::AudioSettings settings{};
    ASSERT_EQ(system.Start(HeadlessConfig(file.Path), settings), audio::AudioResult::Success);

    const int64_t before = system.Status().BackendAllocationCount;
    EXPECT_GT(before, 0);
    settings.VolumeDb = -12.0f;
    system.Apply(settings);
    (void)RenderFrames(system, k_EngineRate, 480);
    EXPECT_EQ(system.Status().BackendAllocationCount, before);
}

TEST(AudioSystem, ResamplesTo48Kilohertz)
{
    // the format of the ocean loop: 24-bit at 96 kHz
    constexpr int32_t k_FileRate = 96000;
    constexpr double k_Amplitude = 0.5;
    std::vector<float> sine;
    sine.reserve(static_cast<size_t>(k_FileRate) * k_Channels);

    for (int32_t frame = 0; frame < k_FileRate; ++frame)
    {
        const double phase = 2.0 * std::numbers::pi * 1000.0 * frame / k_FileRate;
        const float value = static_cast<float>(k_Amplitude * std::sin(phase));
        sine.push_back(value);
        sine.push_back(value);
    }

    const TemporaryFile file{ "dd_audio_resample.wav" };
    file.Write(MakeWav(sine, k_FileRate, WavSample::Int24));

    audio::AudioSystem system;
    ASSERT_EQ(system.Start(HeadlessConfig(file.Path), audio::AudioSettings{}), audio::AudioResult::Success);
    EXPECT_NEAR(static_cast<double>(system.Status().LoopFrameCount), k_EngineRate, 1.0);

    const std::vector<float> rendered = RenderFrames(system, 24000, 480);
    double sumOfSquares = 0.0;
    int64_t count = 0;

    for (size_t i = static_cast<size_t>(k_FadeFrames) * k_Channels; i < rendered.size(); i += k_Channels)
    {
        sumOfSquares += static_cast<double>(rendered[i]) * rendered[i];
        ++count;
    }

    EXPECT_NEAR(std::sqrt(sumOfSquares / static_cast<double>(count)), k_Amplitude / std::numbers::sqrt2, 0.002);
}

TEST(AudioSystem, ReportsBadFiles)
{
    audio::AudioSystem system;
    const std::filesystem::path missing = std::filesystem::temp_directory_path() / "dd_audio_no_such_file.wav";
    EXPECT_EQ(system.Start(HeadlessConfig(missing), audio::AudioSettings{}), audio::AudioResult::FileUnreadable);

    const TemporaryFile text{ "dd_audio_text.wav" };
    text.Write("this is not a sound file, it only has the name of one");
    EXPECT_EQ(system.Start(HeadlessConfig(text.Path), audio::AudioSettings{}), audio::AudioResult::DecodeFailed);
    EXPECT_FALSE(system.FailureDetail().empty());
    EXPECT_FALSE(system.Status().Playing);

    // calls on a system that did not start do nothing
    system.Apply(audio::AudioSettings{});
    std::vector<float> samples(960u);
    EXPECT_EQ(system.Render(samples), 0);
}

TEST(AudioSystem, StartsAgainAfterStop)
{
    const TemporaryFile file{ "dd_audio_restart.wav" };
    file.Write(MakeWav(MakePattern(1009u), k_EngineRate, WavSample::Float32));
    audio::AudioSystem system;

    for (int32_t round = 0; round < 2; ++round)
    {
        ASSERT_EQ(system.Start(HeadlessConfig(file.Path), audio::AudioSettings{}), audio::AudioResult::Success);
        EXPECT_EQ(system.Start(HeadlessConfig(file.Path), audio::AudioSettings{}), audio::AudioResult::AlreadyStarted);
        EXPECT_NE(LargestStep(RenderFrames(system, 4800, 480)), 0.0f);
        system.Stop();
        EXPECT_FALSE(system.Status().Playing);
    }

    system.Stop();
}

namespace
{
    TemporaryFile::TemporaryFile(std::string_view name) : Path{ std::filesystem::temp_directory_path() / name }
    {
    }

    TemporaryFile::~TemporaryFile()
    {
        std::error_code ignored;
        std::filesystem::remove(Path, ignored);
    }

    void TemporaryFile::Write(std::string_view bytes) const
    {
        std::ofstream stream{ Path, std::ios::binary | std::ios::trunc };
        stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }

    std::string MakeWav(std::span<const float> samples, int32_t sample_rate, WavSample kind)
    {
        const bool isFloat = kind == WavSample::Float32;
        const uint32_t sampleBytes = isFloat ? 4u : 3u;
        const uint32_t frameBytes = sampleBytes * static_cast<uint32_t>(k_Channels);
        const uint32_t dataBytes = sampleBytes * static_cast<uint32_t>(samples.size());

        std::string bytes{ "RIFF" };
        AppendValue(bytes, 36u + dataBytes);
        bytes += "WAVEfmt ";
        AppendValue(bytes, uint32_t{ 16u });
        AppendValue(bytes, static_cast<uint16_t>(isFloat ? 3u : 1u));
        AppendValue(bytes, static_cast<uint16_t>(k_Channels));
        AppendValue(bytes, static_cast<uint32_t>(sample_rate));
        AppendValue(bytes, static_cast<uint32_t>(sample_rate) * frameBytes);
        AppendValue(bytes, static_cast<uint16_t>(frameBytes));
        AppendValue(bytes, static_cast<uint16_t>(sampleBytes * 8u));
        bytes += "data";
        AppendValue(bytes, dataBytes);

        for (const float sample : samples)
        {
            if (isFloat)
            {
                AppendValue(bytes, sample);
                continue;
            }

            const int32_t value = static_cast<int32_t>(std::lround(static_cast<double>(sample) * 8388607.0));
            char raw[sizeof(value)];
            std::memcpy(raw, &value, sizeof(value));
            bytes.append(raw, 3u);
        }

        return bytes;
    }

    audio::AudioConfig HeadlessConfig(const std::filesystem::path& path)
    {
        return audio::AudioConfig{ .LoopFile = path, .Output = audio::AudioOutput::Headless };
    }

    std::vector<float> RenderFrames(audio::AudioSystem& system, int64_t frame_count, int64_t block_frames)
    {
        std::vector<float> samples(static_cast<size_t>(frame_count) * k_Channels);
        int64_t done = 0;

        while (done < frame_count)
        {
            const int64_t frames = std::min(block_frames, frame_count - done);
            const std::span<float> block = std::span{ samples }.subspan(static_cast<size_t>(done) * k_Channels,
                                                                        static_cast<size_t>(frames) * k_Channels);
            EXPECT_EQ(system.Render(block), frames);
            done += frames;
        }

        return samples;
    }

    float LargestStep(std::span<const float> samples)
    {
        float largest = 0.0f;

        for (size_t i = k_Channels; i < samples.size(); ++i)
        {
            largest = std::max(largest, std::abs(samples[i] - samples[i - k_Channels]));
        }

        return largest;
    }

    std::vector<float> MakePattern(size_t frame_count)
    {
        std::vector<float> samples(frame_count * k_Channels);

        for (size_t i = 0u; i < samples.size(); ++i)
        {
            samples[i] = (static_cast<float>((i * 7919u) % 1999u) / 1999.0f) - 0.5f;
        }

        return samples;
    }
}
