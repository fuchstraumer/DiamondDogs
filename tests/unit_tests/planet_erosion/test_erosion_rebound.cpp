#include "ErosionRebound.hpp"
#include "PlanetConstants.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <vector>

namespace
{
    using namespace planet::erosion;

    constexpr int32_t k_Width = 256;
    constexpr int32_t k_Height = 192;
    constexpr size_t k_Count = static_cast<size_t>(k_Width) * static_cast<size_t>(k_Height);
    constexpr double k_DxM = 5000.0;
    constexpr double k_PlateKm = 40.0;
    const planet::PlanetConstants k_Earth = planet::MakePlanetConstants(planet::PlanetDescriptor{});
    const double k_Ratio = k_Earth.CrustDensityKgPerM3 / k_Earth.MantleDensityKgPerM3;

    [[nodiscard]] size_t CellAt(int32_t x, int32_t y)
    {
        return (static_cast<size_t>(y) * static_cast<size_t>(k_Width)) + static_cast<size_t>(x);
    }

    TEST(ErosionRebound, AWideLoadRisesByTheDensityRatio)
    {
        const std::vector<float> removed(k_Count, 1000.0f);
        std::vector<float> rise(k_Count, 0.0f);
        PlateSolver plate{ k_Width, k_Height, k_DxM, k_PlateKm, k_Earth };
        plate.Solve(removed, rise);
        const auto [low, high] = std::ranges::minmax(rise);
        EXPECT_NEAR(low, 1000.0 * k_Ratio, 0.05);
        EXPECT_NEAR(high, 1000.0 * k_Ratio, 0.05);
    }

    // The thin plate equation has an exact answer for a cosine: ratio / (1 + D k^4 / (mantle density x g)).
    TEST(ErosionRebound, AWaveRisesLikeTheThinPlateEquation)
    {
        const double rigidity = 7.0e10 * std::pow(k_PlateKm * 1000.0, 3.0) / (12.0 * (1.0 - (0.25 * 0.25)));

        for (const int32_t halfWaves : { 2, 5, 10 })
        {
            const double k = std::numbers::pi * static_cast<double>(halfWaves) / (static_cast<double>(k_Width) * k_DxM);
            const double expected = k_Ratio / (1.0 + (rigidity * std::pow(k, 4.0) / (k_Earth.MantleDensityKgPerM3 * k_Earth.GravityMPerS2)));
            std::vector<float> removed(k_Count, 0.0f);
            std::vector<float> rise(k_Count, 0.0f);

            for (int32_t y = 0; y < k_Height; ++y)
            {
                for (int32_t x = 0; x < k_Width; ++x)
                {
                    removed[CellAt(x, y)] = static_cast<float>(1000.0 * std::cos(k * (static_cast<double>(x) + 0.5) * k_DxM));
                }
            }

            PlateSolver plate{ k_Width, k_Height, k_DxM, k_PlateKm, k_Earth };
            plate.Solve(removed, rise);
            EXPECT_NEAR(rise[CellAt(0, k_Height / 2)] / removed[CellAt(0, k_Height / 2)], expected, 0.01) << halfWaves << " half waves";
        }
    }

    TEST(ErosionRebound, APlateWithoutStiffnessLiftsEachCellAlone)
    {
        std::vector<float> removed(k_Count, 0.0f);
        std::vector<float> rise(k_Count, 0.0f);
        removed[CellAt(100, 50)] = 1000.0f;
        PlateSolver plate{ k_Width, k_Height, k_DxM, 0.0, k_Earth };
        plate.Solve(removed, rise);
        EXPECT_NEAR(rise[CellAt(100, 50)], 1000.0 * k_Ratio, 0.05);
        EXPECT_EQ(rise[CellAt(101, 50)], 0.0f);
    }

    // Erosion takes the same rock off every cell each year, with tectonic uplift and basin supply under it. The host adds the
    // controller's rate, as the uplift pass does. The rise must be the density ratio times what erosion took, also in the end.
    TEST(ErosionRebound, TheRiseFollowsSteadyErosion)
    {
        constexpr double k_WindowYr = 375000.0;
        constexpr double k_ErosionMYr = 1.0e-3;
        constexpr double k_UpliftScale = 0.5;
        constexpr int32_t k_Windows = 20;
        const std::vector<float> uplift(k_Count, 2.0e-4f);
        const std::vector<float> supply(k_Count, 1.0e-4f);
        const std::vector<float> land(k_Count, 1.0e9f);
        std::vector<float> bed(k_Count, 5000.0f);
        std::vector<float> sediment(k_Count, 10.0f);
        std::vector<float> hostU(k_Count, 0.0f);
        PlateSolver plate{ k_Width, k_Height, k_DxM, k_PlateKm, k_Earth };
        ReboundController rebound{};
        rebound.Init(k_Width, k_Height, ParentRebound{}, k_Earth);

        for (int32_t window = 0; window <= k_Windows; ++window)
        {
            const double nowYr = static_cast<double>(window) * k_WindowYr;
            const ReboundInputs in
            {
                .BedrockH = bed,
                .SedimentH = sediment,
                .UpliftRate = uplift,
                .SedSupply = supply,
                .HostU = hostU,
                .OceanBase = land,
                .SeaLevelM = 0.0f,
                .UpliftScale = k_UpliftScale,
            };
            rebound.Accumulate(in, nowYr);
            rebound.PlanWindow(plate, 1.0, nowYr, nowYr + k_WindowYr);

            if (window == k_Windows)
            {
                break;
            }

            for (size_t i = 0u; i < k_Count; ++i)
            {
                hostU[i] = static_cast<float>(rebound.Rate[i] / k_UpliftScale);
                bed[i] += static_cast<float>(((static_cast<double>(uplift[i] + hostU[i]) * k_UpliftScale) - k_ErosionMYr) * k_WindowYr);
                sediment[i] += static_cast<float>(static_cast<double>(supply[i]) * k_UpliftScale * k_WindowYr);
            }
        }

        const size_t middle = CellAt(k_Width / 2, k_Height / 2);
        const double eroded = k_ErosionMYr * k_WindowYr * static_cast<double>(k_Windows);
        EXPECT_NEAR(rebound.Removed[middle], eroded, eroded * 1.0e-3);
        const double tectonic = (2.0e-4 + 1.0e-4) * k_UpliftScale * k_WindowYr * static_cast<double>(k_Windows);
        const double rise = (static_cast<double>(bed[middle]) + static_cast<double>(sediment[middle])) - 5010.0 - tectonic + eroded;
        EXPECT_NEAR(rise / eroded, k_Ratio, 0.01);
    }

    // Loose sediment weighs less than rock, so a basin sinks less under it. Sediment that turns up without rock that goes away
    // is a load; basin supply from the planet is not.
    TEST(ErosionRebound, SedimentIsLighterThanRock)
    {
        const std::vector<float> zero(k_Count, 0.0f);
        const std::vector<float> land(k_Count, 1.0e9f);
        const std::vector<float> supply(k_Count, 1.0e-4f);
        const std::vector<float> bedBefore(k_Count, 3000.0f);
        const std::vector<float> bedAfter(k_Count, 2900.0f);
        // 700 m came down a river, 100 m from the planet's basin supply.
        const std::vector<float> deposit(k_Count, 800.0f);
        ReboundController rebound{};
        rebound.Init(k_Width, k_Height, ParentRebound{}, k_Earth);
        ReboundInputs in
        {
            .BedrockH = bedBefore,
            .SedimentH = zero,
            .UpliftRate = zero,
            .SedSupply = supply,
            .HostU = zero,
            .OceanBase = land,
            .SeaLevelM = 0.0f,
            .UpliftScale = 1.0,
        };
        rebound.Accumulate(in, 0.0);
        in.BedrockH = bedAfter;
        in.SedimentH = deposit;
        rebound.Accumulate(in, 1.0e6);
        EXPECT_NEAR(rebound.Removed[CellAt(k_Width / 2, k_Height / 2)], 100.0 - (700.0 * 2200.0 / k_Earth.CrustDensityKgPerM3), 0.01);
    }

    // A finer level that wears like its parent ends on its parent's rise. One that wears half as much gets half the rise:
    // with the parent's rise alone, it was lifted for rock that it never lost.
    TEST(ErosionRebound, AFinerLevelRisesForItsOwnErosion)
    {
        constexpr double k_WindowYr = 100000.0;
        constexpr double k_ParentMYr = 1.0e-3;
        constexpr double k_BeforeM = 400.0;
        const std::vector<double> frameYr{ 0.0, 10.0 * k_WindowYr };
        const float removedEnd = static_cast<float>(k_BeforeM + (k_ParentMYr * 10.0 * k_WindowYr));
        const std::vector<std::vector<float>> removed{ std::vector<float>(k_Count, static_cast<float>(k_BeforeM)), std::vector<float>(k_Count, removedEnd) };
        const std::vector<std::vector<float>> rise
        {
            std::vector<float>(k_Count, static_cast<float>(k_Ratio * k_BeforeM)),
            std::vector<float>(k_Count, static_cast<float>(k_Ratio) * removedEnd),
        };
        const std::vector<float> zero(k_Count, 0.0f);
        const std::vector<float> land(k_Count, 1.0e9f);

        for (const double share : { 1.0, 0.5 })
        {
            std::vector<float> bed(k_Count, 3000.0f);
            std::vector<float> hostU(k_Count, 0.0f);
            PlateSolver plate{ k_Width, k_Height, k_DxM, k_PlateKm, k_Earth };
            ReboundController rebound{};
            rebound.Init(k_Width, k_Height, ParentRebound{ .FrameYr = frameYr, .RiseM = rise, .RemovedM = removed }, k_Earth);

            for (int32_t window = 0; window < 10; ++window)
            {
                const double nowYr = static_cast<double>(window) * k_WindowYr;
                const ReboundInputs in
                {
                    .BedrockH = bed,
                    .SedimentH = zero,
                    .UpliftRate = zero,
                    .SedSupply = zero,
                    .HostU = hostU,
                    .OceanBase = land,
                    .SeaLevelM = 0.0f,
                    .UpliftScale = 1.0,
                };
                rebound.Accumulate(in, nowYr);
                rebound.PlanWindow(plate, 1.0, nowYr, nowYr + k_WindowYr);
                hostU = rebound.Rate;

                for (size_t i = 0u; i < k_Count; ++i)
                {
                    bed[i] += static_cast<float>((static_cast<double>(hostU[i]) - (share * k_ParentMYr)) * k_WindowYr);
                }
            }

            const size_t middle = CellAt(k_Width / 2, k_Height / 2);
            const double eroded = share * k_ParentMYr * 10.0 * k_WindowYr;
            const double rose = static_cast<double>(bed[middle]) - 3000.0 + eroded;
            EXPECT_NEAR(rose, k_Ratio * eroded, 0.02 * eroded) << "erodes " << share << " of its parent";
        }
    }

    // A wide load comes back by the density ratio, whatever the gravity. A narrow one depends on the plate, and the plate is
    // stiffer against a weaker pull.
    TEST(ErosionReboundTests, TheReboundFollowsThePlanet)
    {
        planet::PlanetConstants light = k_Earth;
        light.GravityMPerS2 = 0.4 * k_Earth.GravityMPerS2;
        planet::PlanetConstants dense = k_Earth;
        dense.CrustDensityKgPerM3 = 3000.0;
        const std::vector<float> wide(k_Count, 100.0f);
        std::vector<float> narrow(k_Count, 0.0f);
        const size_t middle = (static_cast<size_t>(k_Height / 2) * k_Width) + (k_Width / 2);
        narrow[middle] = 1000.0f;
        const auto riseAtMiddle = [&](const planet::PlanetConstants& world, const std::vector<float>& removed)
        {
            PlateSolver plate{ k_Width, k_Height, k_DxM, k_PlateKm, world };
            std::vector<float> rise(k_Count, 0.0f);
            plate.Solve(removed, rise);

            return static_cast<double>(rise[middle]);
        };

        EXPECT_NEAR(riseAtMiddle(k_Earth, wide), 100.0 * k_Ratio, 0.05);
        EXPECT_NEAR(riseAtMiddle(light, wide), 100.0 * k_Ratio, 0.05);
        EXPECT_NEAR(riseAtMiddle(dense, wide), 100.0 * dense.CrustDensityKgPerM3 / dense.MantleDensityKgPerM3, 0.05);
        EXPECT_LT(riseAtMiddle(light, narrow), 0.9 * riseAtMiddle(k_Earth, narrow));
    }
}
