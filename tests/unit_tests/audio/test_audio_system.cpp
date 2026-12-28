#include "AudioSystem.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <fstream>
#include <numbers>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace
{
    using audio::AudioResult;
    using audio::AudioSystem;
    using audio::PlayRequest;
    using audio::SoundId;
    using audio::VoiceId;

    constexpr int32_t k_EngineRate = 48000;
    constexpr size_t k_Channels = 2u;
    // 20 ms at 48 kHz
    constexpr int64_t k_FadeFrames = 960;
    constexpr int32_t k_PoolSize = 64;

    constexpr audio::AudioConfig k_Headless{ .Output = audio::AudioOutput::Headless };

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
    [[nodiscard]] SoundId LoadSamples(AudioSystem& system, std::span<const float> samples);
    [[nodiscard]] SoundId LoadConstant(AudioSystem& system, float level, size_t frame_count);
    [[nodiscard]] VoiceId MustPlay(AudioSystem& system, const PlayRequest& request);
    [[nodiscard]] std::vector<float> RenderFrames(AudioSystem& system, int64_t frame_count, int64_t block_frames);
    [[nodiscard]] float LargestStep(std::span<const float> samples);
    [[nodiscard]] float LargestLevel(std::span<const float> samples);
    // no two neighbours are equal, so a loop that wraps one frame early or late does not match
    [[nodiscard]] std::vector<float> MakePattern(size_t frame_count);
}

TEST(AudioSystem, LoopsTheFileSampleExact)
{
    constexpr size_t k_LoopFrames = 1009u;
    const std::vector<float> pattern = MakePattern(k_LoopFrames);

    for (const int64_t blockFrames : { int64_t{ 128 }, int64_t{ 480 }, int64_t{ 1024 } })
    {
        AudioSystem system;
        ASSERT_EQ(system.Start(k_Headless), AudioResult::Success);
        const SoundId sound = LoadSamples(system, pattern);
        EXPECT_EQ(system.SoundFrameCount(sound), static_cast<int64_t>(k_LoopFrames));
        (void)MustPlay(system, PlayRequest{ .Sound = sound, .Looping = true });

        const std::vector<float> rendered = RenderFrames(system, 8192, blockFrames);
        int64_t mismatches = 0;

        for (size_t i = 0u; i < rendered.size(); ++i)
        {
            mismatches += rendered[i] != pattern[i % pattern.size()] ? 1 : 0;
        }

        EXPECT_EQ(mismatches, 0) << "block of " << blockFrames;
        EXPECT_TRUE(system.CollectEndedVoices().empty());
    }
}

TEST(AudioSystem, OneShotPlaysOnceAndReportsItsEnd)
{
    const std::vector<float> pattern = MakePattern(1009u);
    AudioSystem system;
    ASSERT_EQ(system.Start(k_Headless), AudioResult::Success);
    const VoiceId voice = MustPlay(system, PlayRequest{ .Sound = LoadSamples(system, pattern) });

    const std::vector<float> rendered = RenderFrames(system, 4800, 480);
    EXPECT_TRUE(std::ranges::equal(std::span{ rendered }.first(pattern.size()), pattern));
    EXPECT_EQ(LargestLevel(std::span{ rendered }.subspan(pattern.size())), 0.0f);

    const std::span<const VoiceId> ended = system.CollectEndedVoices();
    ASSERT_EQ(ended.size(), 1u);
    EXPECT_EQ(ended.front(), voice);
    EXPECT_TRUE(system.CollectEndedVoices().empty());
    EXPECT_EQ(system.Status().ActiveVoiceCount, 0);
}

TEST(AudioSystem, StopFadesToSilenceAndReportsTheEnd)
{
    constexpr float k_Level = 0.5f;
    AudioSystem system;
    ASSERT_EQ(system.Start(k_Headless), AudioResult::Success);
    const SoundId sound = LoadConstant(system, k_Level, 4800u);
    const VoiceId voice = MustPlay(system, PlayRequest{ .Sound = sound, .Looping = true });

    std::vector<float> rendered = RenderFrames(system, k_EngineRate / 2, 480);
    EXPECT_EQ(rendered.back(), k_Level);
    EXPECT_TRUE(system.CollectEndedVoices().empty());

    ASSERT_EQ(system.StopVoice(voice, 10), AudioResult::Success);
    rendered = RenderFrames(system, k_EngineRate / 10, 480);
    // 480 frames of fade
    EXPECT_LT(LargestStep(rendered), (k_Level / 480.0f) * 1.5f);
    EXPECT_GT(rendered[200u * k_Channels], 0.0f);
    EXPECT_EQ(LargestLevel(std::span{ rendered }.subspan(480u * k_Channels)), 0.0f);

    const std::span<const VoiceId> ended = system.CollectEndedVoices();
    ASSERT_EQ(ended.size(), 1u);
    EXPECT_EQ(ended.front(), voice);
    EXPECT_EQ(system.StopVoice(voice, 10), AudioResult::StaleVoice);
    EXPECT_EQ(system.SetVoiceGain(voice, 1.0f), AudioResult::StaleVoice);
}

TEST(AudioSystem, ReusedVoiceKeepsNothingOfItsLastSound)
{
    const std::vector<float> pattern = MakePattern(1009u);
    AudioSystem system;
    ASSERT_EQ(system.Start(k_Headless), AudioResult::Success);
    const SoundId constant = LoadConstant(system, 0.5f, 4800u);
    const SoundId patternSound = LoadSamples(system, pattern);

    // a 5 ms fade ends in the middle of a block, so half a block of the old sound stays in the voice's cache
    const VoiceId first = MustPlay(system, PlayRequest{ .Sound = constant, .Gain = 0.25f, .Looping = true });
    (void)RenderFrames(system, 960, 480);
    ASSERT_EQ(system.StopVoice(first, 5), AudioResult::Success);
    (void)RenderFrames(system, 960, 480);
    ASSERT_EQ(system.CollectEndedVoices().size(), 1u);

    const VoiceId second = MustPlay(system, PlayRequest{ .Sound = patternSound });
    ASSERT_EQ(second.Index, first.Index);
    EXPECT_NE(second.Generation, first.Generation);
    EXPECT_EQ(system.StopVoice(first, 0), AudioResult::StaleVoice);

    const std::vector<float> rendered = RenderFrames(system, 4800, 480);
    EXPECT_TRUE(std::ranges::equal(std::span{ rendered }.first(pattern.size()), pattern));
    ASSERT_EQ(system.CollectEndedVoices().size(), 1u);

    // a play and a stop that arrive in one block: the voice was at full level, and must not sound at it again
    const VoiceId third = MustPlay(system, PlayRequest{ .Sound = constant, .FadeInMilliseconds = 100, .Looping = true });
    ASSERT_EQ(third.Index, first.Index);
    ASSERT_EQ(system.StopVoice(third, 20), AudioResult::Success);
    EXPECT_EQ(LargestLevel(RenderFrames(system, 4800, 480)), 0.0f);
    EXPECT_EQ(system.CollectEndedVoices().size(), 1u);
}

TEST(AudioSystem, VoicesMixAndFadeIndependently)
{
    AudioSystem system;
    ASSERT_EQ(system.Start(k_Headless), AudioResult::Success);
    const VoiceId water = MustPlay(system, PlayRequest{ .Sound = LoadConstant(system, 0.25f, 4800u), .Looping = true });
    (void)MustPlay(system, PlayRequest{ .Sound = LoadConstant(system, 0.125f, 4800u), .Gain = 2.0f, .Looping = true });

    std::vector<float> rendered = RenderFrames(system, 960, 480);
    EXPECT_EQ(rendered.back(), 0.5f);

    ASSERT_EQ(system.SetVoiceGain(water, 0.0f), AudioResult::Success);
    rendered.append_range(RenderFrames(system, 4800, 480));
    EXPECT_EQ(rendered.back(), 0.25f);
    EXPECT_LT(LargestStep(rendered), (0.25f / static_cast<float>(k_FadeFrames)) * 1.5f);
}

TEST(AudioSystem, FadesIn)
{
    AudioSystem system;
    ASSERT_EQ(system.Start(k_Headless), AudioResult::Success);
    const SoundId sound = LoadConstant(system, 0.5f, 4800u);
    (void)MustPlay(system, PlayRequest{ .Sound = sound, .FadeInMilliseconds = 100, .Looping = true });

    const std::vector<float> rendered = RenderFrames(system, 9600, 480);
    EXPECT_EQ(rendered.front(), 0.0f);
    EXPECT_NEAR(rendered[2400u * k_Channels], 0.25f, 0.001f);
    EXPECT_EQ(rendered.back(), 0.5f);
    EXPECT_LT(LargestStep(rendered), (0.5f / 4800.0f) * 1.5f);
}

TEST(AudioSystem, MasterGainFadesTheMix)
{
    constexpr float k_Level = 0.5f;
    audio::AudioConfig config = k_Headless;
    config.MasterGain = 0.5f;
    AudioSystem system;
    ASSERT_EQ(system.Start(config), AudioResult::Success);
    const SoundId sound = LoadConstant(system, k_Level, 4800u);
    (void)MustPlay(system, PlayRequest{ .Sound = sound, .Looping = true });

    // the configured gain applies from the first frame
    std::vector<float> rendered = RenderFrames(system, 960, 480);
    EXPECT_EQ(rendered.front(), k_Level * 0.5f);

    ASSERT_EQ(system.SetMasterGain(audio::DecibelsToGain(-20.0f)), AudioResult::Success);
    rendered.append_range(RenderFrames(system, 4800, 480));
    EXPECT_NEAR(rendered.back(), k_Level * 0.1f, 1.0e-6f);
    EXPECT_LT(LargestStep(rendered), (0.2f / static_cast<float>(k_FadeFrames)) * 1.5f);
}

TEST(AudioSystem, MasterGainAppliesWhileNothingPlays)
{
    AudioSystem system;
    ASSERT_EQ(system.Start(k_Headless), AudioResult::Success);
    const SoundId sound = LoadConstant(system, 0.5f, 4800u);
    (void)RenderFrames(system, 960, 480);
    ASSERT_EQ(system.SetMasterGain(0.0f), AudioResult::Success);
    (void)RenderFrames(system, 4800, 480);

    (void)MustPlay(system, PlayRequest{ .Sound = sound, .Looping = true });
    EXPECT_EQ(LargestLevel(RenderFrames(system, 4800, 480)), 0.0f);
}

TEST(AudioSystem, RefusesWhenThePoolOrTheRingIsFull)
{
    AudioSystem system;
    ASSERT_EQ(system.Start(k_Headless), AudioResult::Success);
    const SoundId sound = LoadConstant(system, 0.001f, 100u);

    for (int32_t round = 0; round < 3; ++round)
    {
        for (int32_t i = 0; i < k_PoolSize; ++i)
        {
            (void)MustPlay(system, PlayRequest{ .Sound = sound });
        }

        EXPECT_EQ(system.Play(PlayRequest{ .Sound = sound }).error(), AudioResult::NoFreeVoice);
        (void)RenderFrames(system, 960, 480);
        EXPECT_EQ(system.CollectEndedVoices().size(), static_cast<size_t>(k_PoolSize));
    }

    int32_t accepted = 0;

    while (accepted < 100000 && system.SetMasterGain(1.0f) == AudioResult::Success)
    {
        ++accepted;
    }

    EXPECT_EQ(accepted, 256);
    EXPECT_EQ(system.Play(PlayRequest{ .Sound = sound }).error(), AudioResult::CommandRingFull);
    EXPECT_EQ(system.Status().RefusedCommandCount, 2);
    // a refused play keeps no voice
    EXPECT_EQ(system.Status().ActiveVoiceCount, 0);

    (void)RenderFrames(system, 480, 480);
    (void)MustPlay(system, PlayRequest{ .Sound = sound });
}

TEST(AudioSystem, RenderingDoesNotAllocate)
{
    AudioSystem system;
    ASSERT_EQ(system.Start(k_Headless), AudioResult::Success);
    const SoundId sound = LoadSamples(system, MakePattern(1009u));
    const int64_t before = system.Status().BackendAllocationCount;
    EXPECT_GT(before, 0);

    for (int32_t round = 0; round < 50; ++round)
    {
        const VoiceId voice = MustPlay(system, PlayRequest{ .Sound = sound, .Gain = 0.1f, .Looping = true });
        (void)RenderFrames(system, 960, 480);
        ASSERT_EQ(system.SetVoiceGain(voice, 0.2f), AudioResult::Success);
        ASSERT_EQ(system.StopVoice(voice, 5), AudioResult::Success);
        (void)RenderFrames(system, 960, 480);
        ASSERT_EQ(system.CollectEndedVoices().size(), 1u);
    }

    EXPECT_EQ(system.Status().BackendAllocationCount, before);
}

// a second thread renders as fast as it can, in the place of the device thread
TEST(AudioSystem, EveryVoiceEndsOnceWhileAnotherThreadRenders)
{
    constexpr int32_t k_PlayCount = 20000;
    AudioSystem system;
    ASSERT_EQ(system.Start(k_Headless), AudioResult::Success);
    const SoundId shortSound = LoadConstant(system, 0.01f, 700u);
    const SoundId loopedSound = LoadConstant(system, 0.01f, 333u);

    std::atomic<bool> finished{ false };
    float loudest = 0.0f;

    const auto render = [&system, &finished, &loudest]()
    {
        std::vector<float> block(480u * k_Channels);

        while (!finished.load(std::memory_order_acquire))
        {
            (void)system.Render(block);
            loudest = std::max(loudest, LargestLevel(block));
        }
    };

    std::thread audioThread{ render };
    std::vector<VoiceId> playing;
    int32_t started = 0;
    int32_t ended = 0;
    int32_t unknownEnds = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{ 30 };

    while ((started < k_PlayCount || !playing.empty()) && std::chrono::steady_clock::now() < deadline)
    {
        const bool loops = started % 3 == 0;
        const PlayRequest request{ .Sound = loops ? loopedSound : shortSound, .Looping = loops };

        if (started < k_PlayCount)
        {
            if (const std::expected<VoiceId, AudioResult> voice = system.Play(request); voice.has_value())
            {
                playing.push_back(*voice);
                ++started;
            }
        }

        // a refused stop is tried again, because every voice in the list gets another stop later
        if (!playing.empty())
        {
            const VoiceId oldest = playing[static_cast<size_t>(started) % playing.size()];
            (void)system.SetVoiceGain(oldest, 0.5f);
            (void)system.StopVoice(oldest, started % 4);
        }

        for (const VoiceId voice : system.CollectEndedVoices())
        {
            ++ended;
            unknownEnds += std::erase(playing, voice) == 1u ? 0 : 1;
        }

        // the last voices: `started` no longer moves, so stop each of them
        if (started == k_PlayCount)
        {
            for (const VoiceId voice : playing)
            {
                (void)system.StopVoice(voice, 0);
            }

            std::this_thread::yield();
        }
    }

    finished.store(true, std::memory_order_release);
    audioThread.join();
    EXPECT_EQ(started, k_PlayCount);
    EXPECT_EQ(ended, k_PlayCount);
    EXPECT_EQ(unknownEnds, 0);
    EXPECT_EQ(system.Status().ActiveVoiceCount, 0);
    EXPECT_GT(loudest, 0.0f);
    // 64 voices at 0.01, with room for rounding
    EXPECT_LE(loudest, 0.641f);
}

// needs an output device, so it runs only when asked for (--gtest_also_run_disabled_tests). It is silent: the master
// gain is 0, and the ends still have to come back from the real device thread
TEST(AudioSystem, DISABLED_VoicesEndOnTheRealDeviceSilently)
{
    AudioSystem system;

    for (int32_t round = 0; round < 3; ++round)
    {
        ASSERT_EQ(system.Start(audio::AudioConfig{ .MasterGain = 0.0f }), AudioResult::Success) << system.FailureDetail();
        EXPECT_TRUE(system.Status().Playing);
        const SoundId sound = LoadConstant(system, 0.1f, 4800u);
        const VoiceId oneShot = MustPlay(system, PlayRequest{ .Sound = sound });
        const VoiceId looped = MustPlay(system, PlayRequest{ .Sound = sound, .Looping = true });
        const int64_t allocations = system.Status().BackendAllocationCount;
        ASSERT_EQ(system.StopVoice(looped, 50), AudioResult::Success);

        std::vector<VoiceId> ended;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{ 5 };

        while (ended.size() < 2u && std::chrono::steady_clock::now() < deadline)
        {
            ended.append_range(system.CollectEndedVoices());
            std::this_thread::sleep_for(std::chrono::milliseconds{ 5 });
        }

        EXPECT_EQ(ended.size(), 2u);
        EXPECT_EQ(std::ranges::count(ended, oneShot), 1);
        EXPECT_EQ(std::ranges::count(ended, looped), 1);
        EXPECT_EQ(system.Status().BackendAllocationCount, allocations);

        // stop the output while a voice plays
        (void)MustPlay(system, PlayRequest{ .Sound = sound, .Looping = true });
        system.Stop();
    }
}
TEST(AudioSystem, ResamplesTo48Kilohertz)
{
    // the format of the first ocean loop: 24-bit at 96 kHz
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

    AudioSystem system;
    ASSERT_EQ(system.Start(k_Headless), AudioResult::Success);
    const std::expected<SoundId, AudioResult> sound = system.LoadSound(file.Path);
    ASSERT_TRUE(sound.has_value());
    EXPECT_NEAR(static_cast<double>(system.SoundFrameCount(*sound)), k_EngineRate, 1.0);
    (void)MustPlay(system, PlayRequest{ .Sound = *sound });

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

TEST(AudioSystem, ReportsBadFilesAndBadRequests)
{
    AudioSystem system;
    std::vector<float> samples(960u);

    // calls on a system that did not start do nothing
    EXPECT_EQ(system.Render(samples), 0);
    EXPECT_EQ(system.SetMasterGain(1.0f), AudioResult::NotStarted);
    EXPECT_EQ(system.Play(PlayRequest{}).error(), AudioResult::NotStarted);
    EXPECT_EQ(system.LoadSound("none.wav").error(), AudioResult::NotStarted);
    EXPECT_TRUE(system.CollectEndedVoices().empty());
    EXPECT_FALSE(system.Status().Playing);

    ASSERT_EQ(system.Start(k_Headless), AudioResult::Success);
    const std::filesystem::path missing = std::filesystem::temp_directory_path() / "dd_audio_no_such_file.wav";
    EXPECT_EQ(system.LoadSound(missing).error(), AudioResult::FileUnreadable);

    const TemporaryFile text{ "dd_audio_text.wav" };
    text.Write("this is not a sound file, it only has the name of one");
    EXPECT_EQ(system.LoadSound(text.Path).error(), AudioResult::DecodeFailed);
    EXPECT_FALSE(system.FailureDetail().empty());

    // the bad files leave the system usable
    const SoundId sound = LoadConstant(system, 0.5f, 480u);
    EXPECT_EQ(system.Play(PlayRequest{ .Sound = SoundId{ .Index = 1 } }).error(), AudioResult::UnknownSound);
    EXPECT_EQ(system.Play(PlayRequest{ .Sound = sound, .Gain = -1.0f }).error(), AudioResult::InvalidRequest);
    EXPECT_EQ(system.Play(PlayRequest{ .Sound = sound, .Gain = std::nanf("") }).error(), AudioResult::InvalidRequest);
    EXPECT_EQ(system.StopVoice(VoiceId{}, 0), AudioResult::StaleVoice);
    EXPECT_EQ(system.StopVoice(VoiceId{ .Index = 0 }, 0), AudioResult::StaleVoice);
    (void)MustPlay(system, PlayRequest{ .Sound = sound });
}

TEST(AudioSystem, StartsAgainAfterStop)
{
    AudioSystem system;

    for (int32_t round = 0; round < 2; ++round)
    {
        ASSERT_EQ(system.Start(k_Headless), AudioResult::Success);
        EXPECT_EQ(system.Start(k_Headless), AudioResult::AlreadyStarted);
        const SoundId sound = LoadSamples(system, MakePattern(1009u));
        (void)MustPlay(system, PlayRequest{ .Sound = sound, .Looping = true });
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

    SoundId LoadSamples(AudioSystem& system, std::span<const float> samples)
    {
        const TemporaryFile file{ "dd_audio_samples.wav" };
        file.Write(MakeWav(samples, k_EngineRate, WavSample::Float32));
        const std::expected<SoundId, AudioResult> sound = system.LoadSound(file.Path);
        EXPECT_TRUE(sound.has_value());
        return sound.value_or(SoundId{});
    }

    SoundId LoadConstant(AudioSystem& system, float level, size_t frame_count)
    {
        return LoadSamples(system, std::vector<float>(frame_count * k_Channels, level));
    }

    VoiceId MustPlay(AudioSystem& system, const PlayRequest& request)
    {
        const std::expected<VoiceId, AudioResult> voice = system.Play(request);
        EXPECT_TRUE(voice.has_value());
        return voice.value_or(VoiceId{});
    }

    std::vector<float> RenderFrames(AudioSystem& system, int64_t frame_count, int64_t block_frames)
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

    float LargestLevel(std::span<const float> samples)
    {
        float largest = 0.0f;

        for (const float sample : samples)
        {
            largest = std::max(largest, std::abs(sample));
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
