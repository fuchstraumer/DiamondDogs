#include "ErosionAnchor.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace
{
    using namespace planet::erosion;

    constexpr int32_t k_Size = 64;
    constexpr size_t k_Count = static_cast<size_t>(k_Size) * static_cast<size_t>(k_Size);
    constexpr double k_MaxRateMYr = 2.0e-3;
    constexpr double k_WindowYr = 2.0e5;

    // The corrections of one update of flat ground at 1000 m with one peak of peak_m in the middle of each block, which has to
    // rise by rise_m in one window.
    [[nodiscard]] std::vector<float> CorrectionOf(float peak_m, float rise_m)
    {
        std::vector<float> ground(k_Count, 1000.0f);

        for (size_t i = 0u; i < k_Count; ++i)
        {
            const size_t x = i % static_cast<size_t>(k_Size);
            const size_t y = i / static_cast<size_t>(k_Size);
            ground[i] += (((x % 16u) == 8u) && ((y % 16u) == 8u)) ? peak_m : 0.0f;
        }

        const std::vector<double> frameYr{ 0.0, k_WindowYr };
        std::vector<std::vector<float>> frames{ ground, ground };

        for (float& height : frames.back())
        {
            height += rise_m;
        }

        const std::vector<float> sediment(k_Count, 0.0f);
        const std::vector<float> land(k_Count, -1.0e30f);
        const AnchorTarget target
        {
            .Width = k_Size,
            .Height = k_Size,
            .BlockCells = 16,
            .FrameYr = frameYr,
            .FrameH = frames,
            .OceanBase = land,
            .MaxRateMYr = k_MaxRateMYr,
        };
        AnchorController anchor{};
        anchor.Init(target, 1.0);
        anchor.Update(target, ground, sediment, 0.0, k_WindowYr, 0.0f);
        return anchor.CellU;
    }

    // One high cell gets about ten times the rate of its block, because the correction goes to high ground first. The limit
    // of a block must hold for that cell too.
    TEST(ErosionAnchor, NoCellIsFasterThanTheLimit)
    {
        for (const float rise : { 300.0f, -300.0f })
        {
            const std::vector<float> correction = CorrectionOf(3000.0f, rise);
            const auto isSlower = [](float a, float b)
            {
                return std::abs(a) < std::abs(b);
            };
            const float fastest = std::abs(*std::ranges::max_element(correction, isSlower));
            EXPECT_LE(fastest, static_cast<float>(k_MaxRateMYr));
            // The peak needs all of it.
            EXPECT_GT(fastest, 0.99f * static_cast<float>(k_MaxRateMYr));
        }
    }

    // On a plain the highest cell is a bump. It took ten times the correction and grew into a lump.
    TEST(ErosionAnchor, ABumpOnAPlainDoesNotGrow)
    {
        constexpr float k_RiseM = 20.0f;
        const std::vector<float> correction = CorrectionOf(10.0f, k_RiseM);
        const float bump = correction[(8u * static_cast<size_t>(k_Size)) + 8u];
        const float plain = correction[(8u * static_cast<size_t>(k_Size)) + 12u];
        EXPECT_NEAR(bump / plain, 1.0, 0.1);
        const std::vector<float> steep = CorrectionOf(1000.0f, k_RiseM);
        EXPECT_GT(steep[(8u * static_cast<size_t>(k_Size)) + 8u] / steep[(8u * static_cast<size_t>(k_Size)) + 12u], 5.0f);
    }

    TEST(ErosionAnchor, FlatGroundGetsTheRateOfItsTarget)
    {
        constexpr float k_RiseM = 100.0f;
        const std::vector<float> correction = CorrectionOf(0.0f, k_RiseM);

        for (const float rate : correction)
        {
            ASSERT_NEAR(rate, static_cast<double>(k_RiseM) / k_WindowYr, 1.0e-9);
        }
    }
}
