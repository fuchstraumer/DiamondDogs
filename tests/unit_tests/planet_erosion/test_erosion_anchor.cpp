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

    // One block that the anchor leaves out, and the height of one cell at its edge over the plain.
    struct LeftOutBlock
    {
        float EdgeCellM;
    };

    constexpr size_t k_EdgeCell = (24u * static_cast<size_t>(k_Size)) + 17u;

    [[nodiscard]] std::vector<float> CorrectionOf(float peak_m, float rise_m);

    // The corrections of one update of flat ground at 1000 m with one peak of peak_m in the middle of each block, which has to
    // rise by rise_m in one window. The second block of the second row can be left out.
    [[nodiscard]] std::vector<float> CorrectionOf(float peak_m, float rise_m, const LeftOutBlock* left_out)
    {
        std::vector<float> ground(k_Count, 1000.0f);
        std::vector<float> oceanBase(k_Count, -1.0e30f);

        for (size_t i = 0u; i < k_Count; ++i)
        {
            const size_t x = i % static_cast<size_t>(k_Size);
            const size_t y = i / static_cast<size_t>(k_Size);
            ground[i] += (((x % 16u) == 8u) && ((y % 16u) == 8u)) ? peak_m : 0.0f;
        }

        if (left_out != nullptr)
        {
            for (size_t i = 0u; i < k_Count; ++i)
            {
                const size_t x = i % static_cast<size_t>(k_Size);
                const size_t y = i / static_cast<size_t>(k_Size);
                oceanBase[i] = ((x / 16u == 1u) && (y / 16u == 1u)) ? 1.0e30f : oceanBase[i];
            }

            ground[k_EdgeCell] = 1000.0f + left_out->EdgeCellM;
        }

        const std::vector<double> frameYr{ 0.0, k_WindowYr };
        std::vector<std::vector<float>> frames{ ground, ground };

        for (float& height : frames.back())
        {
            height += rise_m;
        }

        const std::vector<float> sediment(k_Count, 0.0f);
        const AnchorTarget target
        {
            .Width = k_Size,
            .Height = k_Size,
            .BlockCells = 16,
            .FrameYr = frameYr,
            .FrameH = frames,
            .EndGroundH = frames.back(),
            .OceanBase = oceanBase,
            .MaxRateMYr = k_MaxRateMYr,
        };
        AnchorController anchor{};
        anchor.Init(target, 1.0);
        anchor.Update(target, ground, sediment, sediment, 0.0, k_WindowYr, 0.0f);
        return anchor.CellU;
    }

    std::vector<float> CorrectionOf(float peak_m, float rise_m)
    {
        return CorrectionOf(peak_m, rise_m, nullptr);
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

    // No block counts this cell, so nothing slows it down. It rose faster the higher it stood, and such cells grew a square ring
    // of hills around a block that a lake had taken out.
    TEST(ErosionAnchor, ACellOfALeftOutBlockDoesNotRunAway)
    {
        constexpr float k_RiseM = 20.0f;
        const LeftOutBlock high{ .EdgeCellM = 1000.0f };
        const LeftOutBlock higher{ .EdgeCellM = 4000.0f };
        const float rateHigh = CorrectionOf(1000.0f, k_RiseM, &high)[k_EdgeCell];
        const float rateHigher = CorrectionOf(1000.0f, k_RiseM, &higher)[k_EdgeCell];
        EXPECT_GT(rateHigh, 0.0f);
        EXPECT_NEAR(rateHigher / rateHigh, 1.0, 0.01);
    }

    // Silt on the parent's own rock: an anchor on the ground pushes the rock down to make room for it, an anchor on the rock leaves it.
    TEST(ErosionAnchor, SiltDoesNotPushTheRockDown)
    {
        constexpr float k_SiltM = 100.0f;
        const std::vector<float> rock(k_Count, 1000.0f);
        const std::vector<float> silt(k_Count, k_SiltM);
        const std::vector<float> none(k_Count, 0.0f);
        const std::vector<float> oceanBase(k_Count, -1.0e30f);
        const std::vector<double> frameYr{ 0.0, k_WindowYr };
        const std::vector<std::vector<float>> frames{ rock, rock };
        const AnchorTarget target
        {
            .Width = k_Size,
            .Height = k_Size,
            .BlockCells = 16,
            .FrameYr = frameYr,
            .FrameH = frames,
            .EndGroundH = rock,
            .OceanBase = oceanBase,
            .MaxRateMYr = k_MaxRateMYr,
        };

        AnchorController onGround{};
        onGround.Init(target, 1.0);
        onGround.Update(target, rock, silt, silt, 0.0, k_WindowYr, 0.0f);
        AnchorController onRock{};
        onRock.Init(target, 1.0);
        onRock.Update(target, rock, silt, none, 0.0, k_WindowYr, 0.0f);

        for (size_t i = 0u; i < k_Count; ++i)
        {
            ASSERT_NEAR(onGround.CellU[i], -static_cast<double>(k_SiltM) / k_WindowYr, 1.0e-9);
            ASSERT_EQ(onRock.CellU[i], 0.0f);
        }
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
