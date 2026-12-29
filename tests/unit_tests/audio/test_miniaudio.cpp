#include <gtest/gtest.h>
#include <miniaudio.h>
#include <array>
#include <cmath>
#include <cstdint>

// The vendored library alone: a sine through ma_engine, with no device
TEST(Miniaudio, RendersASineWithNoDevice)
{
    constexpr int32_t k_SampleRate = 48000;
    constexpr int32_t k_BlockFrames = 480;
    constexpr int32_t k_BlockCount = 100;

    ma_engine_config engineConfig = ma_engine_config_init();
    engineConfig.noDevice = MA_TRUE;
    engineConfig.channels = 2;
    engineConfig.sampleRate = k_SampleRate;
    ma_engine engine;
    ASSERT_EQ(ma_engine_init(&engineConfig, &engine), MA_SUCCESS);

    const ma_waveform_config waveConfig =
        ma_waveform_config_init(ma_format_f32, 2, k_SampleRate, ma_waveform_type_sine, 0.5, 1000.0);
    ma_waveform wave;
    ASSERT_EQ(ma_waveform_init(&waveConfig, &wave), MA_SUCCESS);

    ma_sound sound;
    ASSERT_EQ(ma_sound_init_from_data_source(&engine, &wave, MA_SOUND_FLAG_NO_SPATIALIZATION, nullptr, &sound), MA_SUCCESS);
    ASSERT_EQ(ma_sound_start(&sound), MA_SUCCESS);

    double sumOfSquares = 0.0;
    int32_t crossings = 0;
    float previous = 0.0f;

    for (int32_t block = 0; block < k_BlockCount; ++block)
    {
        std::array<float, static_cast<size_t>(k_BlockFrames) * 2u> samples{};
        ma_uint64 framesRead = 0u;
        ASSERT_EQ(ma_engine_read_pcm_frames(&engine, samples.data(), k_BlockFrames, &framesRead), MA_SUCCESS);
        ASSERT_EQ(framesRead, static_cast<ma_uint64>(k_BlockFrames));

        for (size_t i = 0u; i < samples.size(); i += 2u)
        {
            const float left = samples[i];
            sumOfSquares += static_cast<double>(left) * left;
            crossings += ((left >= 0.0f) != (previous >= 0.0f)) ? 1 : 0;
            previous = left;
        }
    }

    const double rms = std::sqrt(sumOfSquares / (k_BlockFrames * k_BlockCount));
    RecordProperty("rms", std::to_string(rms));
    RecordProperty("crossings", crossings);
    std::printf("rms %.5f, zero crossings %d\n", rms, crossings);
    EXPECT_NEAR(rms, 0.5 / std::sqrt(2.0), 0.002);
    EXPECT_NEAR(crossings, 2000, 2);

    ma_sound_uninit(&sound);
    ma_waveform_uninit(&wave);
    ma_engine_uninit(&engine);
}
