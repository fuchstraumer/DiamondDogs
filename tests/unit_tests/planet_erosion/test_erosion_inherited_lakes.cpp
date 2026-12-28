#include "ErosionInheritedLakes.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace
{
    using namespace planet::erosion;

    constexpr int32_t k_Width = 64;
    constexpr int32_t k_Height = 48;
    constexpr size_t k_Count = static_cast<size_t>(k_Width) * static_cast<size_t>(k_Height);

    [[nodiscard]] size_t CellAt(int32_t x, int32_t y)
    {
        return (static_cast<size_t>(y) * static_cast<size_t>(k_Width)) + static_cast<size_t>(x);
    }

    // Flat land at 100 m with square lakes in it.
    struct Lakes
    {
        std::vector<float> Ground = std::vector<float>(k_Count, 100.0f);
        std::vector<float> Water = std::vector<float>(k_Count, 100.0f);
        std::vector<float> State = std::vector<float>(k_Count, 0.0f);

        void Dig(int32_t x0, int32_t y0, int32_t size, float depth_m, float state)
        {
            for (int32_t y = y0; y < y0 + size; ++y)
            {
                for (int32_t x = x0; x < x0 + size; ++x)
                {
                    const bool shore = (x == x0) || (y == y0) || (x + 1 == x0 + size) || (y + 1 == y0 + size);
                    Ground[CellAt(x, y)] = 100.0f - (shore ? 1.0f : depth_m);
                    State[CellAt(x, y)] = state;
                }
            }
        }

        [[nodiscard]] std::vector<float> Levels(double min_depth_m) const
        {
            return LargeLakeLevels(LakeSurface{ .Width = k_Width, .Height = k_Height, .GroundH = Ground, .Water = Water, .State = State }, min_depth_m);
        }
    };

    // The threshold is on the deepest point, and the whole lake stays, its shallow shore too.
    TEST(ErosionInheritedLakes, ALakeCountsByItsDeepestPoint)
    {
        Lakes lakes{};
        lakes.Dig(4, 4, 10, 30.0f, 1.0f);
        lakes.Dig(30, 4, 10, 4.0f, 1.0f);
        const std::vector<float> levels = lakes.Levels(10.0);
        EXPECT_EQ(levels[CellAt(8, 8)], 100.0f);
        EXPECT_EQ(levels[CellAt(4, 4)], 100.0f);
        EXPECT_EQ(levels[CellAt(34, 8)], k_NoLakeM);
        EXPECT_EQ(levels[CellAt(20, 8)], k_NoLakeM);
        EXPECT_EQ(lakes.Levels(3.0)[CellAt(34, 8)], 100.0f);
    }

    // The solver's surface over a closed lake is the rim of the basin, far above the water.
    TEST(ErosionInheritedLakes, AClosedLakeStandsAtItsHighestWetCell)
    {
        Lakes lakes{};
        lakes.Dig(4, 4, 10, 30.0f, 2.0f);

        for (float& water : lakes.Water)
        {
            water = 180.0f;
        }

        const std::vector<float> levels = lakes.Levels(10.0);
        EXPECT_EQ(levels[CellAt(8, 8)], 99.0f);
        EXPECT_EQ(lakes.Levels(40.0)[CellAt(8, 8)], k_NoLakeM);
    }

    TEST(ErosionInheritedLakes, ALakeOfOneFrameIsNotBlendedWithDryGround)
    {
        EXPECT_FLOAT_EQ(BlendLakeLevel(100.0f, 200.0f, 0.25), 125.0f);
        EXPECT_EQ(BlendLakeLevel(100.0f, k_NoLakeM, 0.25), 100.0f);
        EXPECT_EQ(BlendLakeLevel(100.0f, k_NoLakeM, 0.75), k_NoLakeM);
    }

    // The rock rises by 1 mm/yr on its own, and the parent's basin sinks by 1 mm/yr. The rock must follow the parent, the
    // relief inside a block must stay, and ground away from the lake must not move.
    TEST(ErosionInheritedLakes, TheBedFollowsTheParent)
    {
        constexpr double k_WindowYr = 1.0e5;
        constexpr int32_t k_Zoom = 4;
        constexpr int32_t k_Windows = 10;
        InheritedLakes lakes
        {
            .BlockCells = k_Zoom,
            .BlocksX = k_Width / k_Zoom,
            .BlocksY = k_Height / k_Zoom,
            .FrameYr = { 0.0, k_Windows * k_WindowYr },
            .BedrockM = {},
            .Hold = {},
        };
        const size_t blocks = static_cast<size_t>(lakes.BlocksX) * static_cast<size_t>(lakes.BlocksY);
        lakes.BedrockM = { std::vector<float>(blocks, 1000.0f), std::vector<float>(blocks, 0.0f) };
        std::vector<uint8_t> hold(blocks, 0u);

        for (int32_t y = 2; y < 10; ++y)
        {
            for (int32_t x = 2; x < 8; ++x)
            {
                hold[(static_cast<size_t>(y) * static_cast<size_t>(lakes.BlocksX)) + static_cast<size_t>(x)] = 1u;
            }
        }

        lakes.Hold = { hold, hold };
        std::vector<float> bed(k_Count, 0.0f);

        for (size_t i = 0u; i < k_Count; ++i)
        {
            bed[i] = 1000.0f + ((i % 2u == 0u) ? 5.0f : -5.0f);
        }

        LakeBedController controller{};
        controller.Init(k_Width, k_Height, lakes, 1.0);

        for (int32_t window = 0; window < k_Windows; ++window)
        {
            const double nowYr = static_cast<double>(window) * k_WindowYr;
            controller.Update(lakes, bed, {}, nowYr, nowYr + k_WindowYr);

            for (size_t i = 0u; i < k_Count; ++i)
            {
                bed[i] += static_cast<float>((static_cast<double>(controller.Rate[i]) + 1.0e-3) * k_WindowYr);
            }
        }

        EXPECT_FLOAT_EQ(controller.Share[CellAt(20, 24)], 1.0f);
        EXPECT_FLOAT_EQ(controller.Share[CellAt(60, 24)], 0.0f);
        const size_t middle = CellAt(20, 24);
        // Blocks at the edge share their correction with the dry land beside them, so the bed lags by a few metres of 1000.
        EXPECT_NEAR(0.5 * (bed[middle] + bed[middle + 1u]), 0.0, 10.0);
        EXPECT_NEAR(bed[middle] - bed[middle + 1u], 10.0, 0.01);
        EXPECT_NEAR(bed[CellAt(60, 24)] - 1005.0f, 1000.0, 0.1);
    }
}
