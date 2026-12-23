#include "ErosionInheritedLakes.hpp"
#include "ErosionVolcanoes.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <vector>

namespace
{
    using namespace planet::erosion;

    constexpr int32_t k_Size = 160;
    constexpr size_t k_Count = static_cast<size_t>(k_Size) * static_cast<size_t>(k_Size);
    constexpr double k_WindowYr = 100000.0;
    constexpr float k_Land = 1.0e30f;

    [[nodiscard]] size_t CellAt(int32_t x, int32_t y)
    {
        return (static_cast<size_t>(y) * static_cast<size_t>(k_Size)) + static_cast<size_t>(x);
    }

    [[nodiscard]] VolcanoGrid GridOf(double dx_m)
    {
        const double origin = -0.5 * static_cast<double>(k_Size) * dx_m;
        return VolcanoGrid{ .Width = k_Size, .Height = k_Size, .DxM = dx_m, .OriginXM = origin, .OriginYM = origin };
    }

    [[nodiscard]] Eruption ConeAt(double x_m, double y_m, double volume_km3)
    {
        return Eruption
        {
            .Kind = EruptionKind::Stratovolcano,
            .XM = x_m,
            .YM = y_m,
            .StartYr = 0.0,
            .EndYr = k_WindowYr,
            .VolumeM3 = volume_km3 * 1.0e9,
            .SinkM = 0.0,
            .SinkRadiusM = 0.0,
        };
    }

    // The lava of one window in metres on each cell.
    [[nodiscard]] std::vector<float> Pour(const VolcanoGrid& grid, const Eruption& eruption, std::span<const float> bed, std::span<const float> ocean_base)
    {
        const std::vector<float> none(bed.size(), 0.0f);
        VolcanoController volcanoes{};
        volcanoes.Init(grid, std::span{ &eruption, 1u }, 1.0);
        volcanoes.PlanWindow(VolcanoGround{ .BedrockH = bed, .SedimentH = none, .OceanBase = ocean_base, .SeaLevelM = 0.0f }, 0.0, k_WindowYr, k_WindowYr);
        std::vector<float> depth(bed.size(), 0.0f);

        for (size_t i = 0u; i < depth.size(); ++i)
        {
            depth[i] = volcanoes.Flux[i].RateMYr * static_cast<float>(k_WindowYr);
        }

        return depth;
    }

    [[nodiscard]] double VolumeKm3(std::span<const float> depth, double dx_m)
    {
        return std::accumulate(depth.begin(), depth.end(), 0.0) * dx_m * dx_m * 1.0e-9;
    }

    TEST(ErosionVolcanoes, AConeHasItsVolumeAtEveryCellSize)
    {
        const std::vector<float> land(k_Count, k_Land);
        const std::vector<float> flat(k_Count, 500.0f);

        for (const double dxM : { 312.5, 625.0, 1250.0 })
        {
            const VolcanoGrid grid = GridOf(dxM);
            const std::vector<float> depth = Pour(grid, ConeAt(0.0, 0.0, 200.0), flat, land);
            const float summit = *std::ranges::max_element(depth);
            EXPECT_NEAR(VolumeKm3(depth, dxM), 200.0, 0.02);
            // a cone of this volume stands 2 to 4 km high, on every grid
            EXPECT_NEAR(summit, 2900.0f, 350.0f) << "cells of " << dxM << " m";
        }
    }

    TEST(ErosionVolcanoes, LavaFillsAValleyBesideTheVentFirst)
    {
        const double dxM = 625.0;
        const std::vector<float> land(k_Count, k_Land);
        std::vector<float> ground(k_Count, 1000.0f);

        for (int32_t y = 0; y < k_Size; ++y)
        {
            for (int32_t x = 88; x < 92; ++x)
            {
                ground[CellAt(x, y)] = 600.0f;
            }
        }

        const std::vector<float> depth = Pour(GridOf(dxM), ConeAt(0.0, 0.0, 150.0), ground, land);
        const float inValley = ground[CellAt(90, 80)] + depth[CellAt(90, 80)];
        const float onTheOtherSide = ground[CellAt(70, 80)] + depth[CellAt(70, 80)];
        EXPECT_GT(depth[CellAt(90, 80)], depth[CellAt(70, 80)] + 350.0f);
        EXPECT_NEAR(inValley, onTheOtherSide, 1.0f);
    }

    TEST(ErosionVolcanoes, ARidgeKeepsLavaOutOfTheNextValley)
    {
        const std::vector<float> land(k_Count, k_Land);
        std::vector<float> ground(k_Count, 0.0f);

        for (int32_t y = 0; y < k_Size; ++y)
        {
            ground[CellAt(90, y)] = 6000.0f;
        }

        const std::vector<float> depth = Pour(GridOf(625.0), ConeAt(0.0, 0.0, 150.0), ground, land);
        EXPECT_GT(depth[CellAt(88, 80)], 100.0f);
        EXPECT_EQ(depth[CellAt(92, 80)], 0.0f);
    }

    TEST(ErosionVolcanoes, TheSeaTakesItsPartOfTheLava)
    {
        const double dxM = 625.0;
        std::vector<float> ground(k_Count, 100.0f);
        std::vector<float> oceanBase(k_Count, k_Land);

        for (int32_t y = 0; y < k_Size; ++y)
        {
            for (int32_t x = 0; x < k_Size / 2; ++x)
            {
                ground[CellAt(x, y)] = -3000.0f;
                oceanBase[CellAt(x, y)] = -1.0e30f;
            }
        }

        const std::vector<float> depth = Pour(GridOf(dxM), ConeAt(300.0, 0.0, 200.0), ground, oceanBase);
        EXPECT_EQ(depth[CellAt(70, 80)], 0.0f);
        EXPECT_NEAR(VolumeKm3(depth, dxM), 95.0, 20.0);
    }

    TEST(ErosionVolcanoes, TheWindowsOfAnEruptionAddUpToItsVolume)
    {
        const std::vector<float> land(k_Count, k_Land);
        const std::vector<float> flat(k_Count, 500.0f);
        const std::vector<float> none(k_Count, 0.0f);
        Eruption eruption = ConeAt(0.0, 0.0, 200.0);
        eruption.StartYr = 30000.0;
        eruption.EndYr = 710000.0;
        VolcanoController volcanoes{};
        volcanoes.Init(GridOf(625.0), std::span{ &eruption, 1u }, 0.5);

        for (int32_t window = 0; window < 10; ++window)
        {
            const double from = k_WindowYr * window;
            volcanoes.PlanWindow(VolcanoGround{ .BedrockH = flat, .SedimentH = none, .OceanBase = land, .SeaLevelM = 0.0f }, from, from + k_WindowYr, k_WindowYr);
        }

        EXPECT_NEAR(volcanoes.VolumeM3 * 1.0e-9, 100.0, 0.02);
        EXPECT_EQ(volcanoes.Eruptions, 1);
    }

    TEST(ErosionVolcanoes, ACalderaSinksInsideItsRing)
    {
        const std::vector<float> land(k_Count, k_Land);
        const std::vector<float> flat(k_Count, 500.0f);
        const std::vector<float> none(k_Count, 0.0f);
        Eruption eruption = ConeAt(0.0, 0.0, 800.0);
        eruption.Kind = EruptionKind::AshFlow;
        eruption.SinkM = 900.0;
        eruption.SinkRadiusM = 20000.0;
        VolcanoController volcanoes{};
        volcanoes.Init(GridOf(1250.0), std::span{ &eruption, 1u }, 1.0);
        volcanoes.PlanWindow(VolcanoGround{ .BedrockH = flat, .SedimentH = none, .OceanBase = land, .SeaLevelM = 0.0f }, 0.0, k_WindowYr, k_WindowYr);
        EXPECT_NEAR(volcanoes.SinkRate[CellAt(80, 80)] * k_WindowYr, 900.0, 0.1);
        EXPECT_EQ(volcanoes.SinkRate[CellAt(100, 80)], 0.0f);
        EXPECT_GT(volcanoes.Flux[CellAt(100, 80)].RateMYr, 0.0f);
    }

    TEST(ErosionVolcanoes, ContrastTurnsAroundTheMiddleRock)
    {
        for (const double contrast : { 0.0, 1.0, 1.6, 2.4 })
        {
            EXPECT_NEAR(ContrastedStrength(0.5, contrast), 0.5, 1.0e-12);
        }

        EXPECT_NEAR(ContrastedStrength(0.25, 1.0), 0.25, 1.0e-12);
        EXPECT_NEAR(ContrastedStrength(0.25, 2.0), 0.125, 1.0e-12);
        EXPECT_NEAR(ContrastedStrength(1.0, 2.0), 2.0, 1.0e-12);
    }

    TEST(ErosionVolcanoes, WearTakesTheLavaFirst)
    {
        std::vector<LavaCell> lava{ LavaCell{ 100.0f, 40.0f, 5.0f, 1.0f }, LavaCell{ 100.0f, 40.0f, 5.0f, 1.0f } };
        const std::vector<float> wear{ 70.0f, 400.0f };
        SettleLava(wear, lava);
        EXPECT_FLOAT_EQ(lava[0].LeftM, 70.0f);
        EXPECT_FLOAT_EQ(lava[0].WornM, 35.0f);
        EXPECT_FLOAT_EQ(lava[1].LeftM, 0.0f);
        EXPECT_FLOAT_EQ(lava[1].WornM, 105.0f);
    }

    // The floor of a lake falls by 900 m in one window, here and on the parent. The controller must leave it alone.
    TEST(ErosionVolcanoes, TheLakeBedControllerLetsACalderaSink)
    {
        constexpr int32_t k_Blocks = 8;
        constexpr int32_t k_Cells = 32;
        const size_t blocks = static_cast<size_t>(k_Blocks) * static_cast<size_t>(k_Blocks);
        const size_t cells = static_cast<size_t>(k_Cells) * static_cast<size_t>(k_Cells);
        const InheritedLakes lakes
        {
            .BlockCells = 4,
            .BlocksX = k_Blocks,
            .BlocksY = k_Blocks,
            .FrameYr = { 0.0, k_WindowYr, 2.0 * k_WindowYr, 3.0 * k_WindowYr },
            .BedrockM = { std::vector<float>(blocks, 1000.0f), std::vector<float>(blocks, 100.0f), std::vector<float>(blocks, 100.0f), std::vector<float>(blocks, 100.0f) },
            .Hold = { std::vector<uint8_t>(blocks, 1u), std::vector<uint8_t>(blocks, 1u), std::vector<uint8_t>(blocks, 1u), std::vector<uint8_t>(blocks, 1u) },
        };
        LakeBedController controller{};
        controller.Init(k_Cells, k_Cells, lakes, 1.0);
        const std::vector<float> before(cells, 1000.0f);
        const std::vector<float> after(cells, 100.0f);
        const std::vector<float> sinks(cells, -900.0f);
        const std::vector<float> rests(cells, 0.0f);
        controller.Update(lakes, before, sinks, 0.0, k_WindowYr);
        EXPECT_NEAR(controller.Rate[0], 0.0f, 1.0e-6f);
        controller.Update(lakes, after, rests, k_WindowYr, 2.0 * k_WindowYr);
        EXPECT_NEAR(controller.Rate[0], 0.0f, 1.0e-6f);
    }
}
