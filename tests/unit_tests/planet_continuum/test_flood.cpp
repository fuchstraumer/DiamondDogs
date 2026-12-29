#include "SphereConstants.hpp"
#include "SphereFlood.hpp"
#include "SphereMesh.hpp"
#include "SphereSurface.hpp"
#include "SphereTypes.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <random>
#include <vector>

namespace
{
    using continuum::sphere::BasinMap;
    using continuum::sphere::DepressionStats;
    using continuum::sphere::FloodLand;
    using continuum::sphere::FlowWays;
    using continuum::sphere::k_FloodAtSea;
    using continuum::sphere::k_FloodNotReached;
    using continuum::sphere::LandFlood;
    using continuum::sphere::SphereMeshData;

    constexpr double k_SeaLevelKm = -0.7;

    // Random heights in steps of 0.1 km, so that many cells are equal and some land lies under the sea
    struct RoughPlanet
    {
        SphereMeshData Mesh;
        std::vector<float> Thickness;
        std::vector<float> Elevation;
    };

    [[nodiscard]] RoughPlanet MakeRoughPlanet(uint32_t seed);
    // Lowers every level to what its neighbours allow until nothing changes
    [[nodiscard]] std::vector<float> LevelsByRepetition(const RoughPlanet& planet, FlowWays ways);
}

TEST(SeaLevelTest, HoldsTheWater)
{
    const RoughPlanet planet = MakeRoughPlanet(3u);
    const double cellAreaKm2 = planet.Mesh.CellAreaKm2;
    const double lowest = static_cast<double>(std::ranges::min(planet.Elevation));

    // almost dry, half full, and over the highest point
    for (const double meanDepthKm : { 1e-7, 0.3, 2.0, 50.0 })
    {
        const double waterKm3 = meanDepthKm * cellAreaKm2 * static_cast<double>(planet.Elevation.size());
        const double level = continuum::sphere::SolveSeaLevelForWaterVolume(planet.Elevation, cellAreaKm2, waterKm3);
        double heldKm3 = 0.0;

        for (const float elev : planet.Elevation)
        {
            heldKm3 += std::max(level - static_cast<double>(elev), 0.0) * cellAreaKm2;
        }

        EXPECT_GT(level, lowest);
        EXPECT_NEAR(heldKm3 / waterKm3, 1.0, 1e-7) << meanDepthKm;
    }

    EXPECT_NEAR(continuum::sphere::SolveSeaLevelForWaterVolume(planet.Elevation, cellAreaKm2, 0.0), lowest, 1e-9);
}

TEST(SphereFloodTest, LevelsMatchRepetition)
{
    LandFlood flood{};

    for (uint32_t seed = 1u; seed <= 4u; ++seed)
    {
        const RoughPlanet planet = MakeRoughPlanet(seed);
        FloodLand(planet.Mesh, planet.Thickness, planet.Elevation, k_SeaLevelKm, FlowWays::Sides, flood);
        EXPECT_EQ(flood.LevelKm, LevelsByRepetition(planet, FlowWays::Sides));
        FloodLand(planet.Mesh, planet.Thickness, planet.Elevation, k_SeaLevelKm, FlowWays::SidesAndCorners, flood);
        EXPECT_EQ(flood.LevelKm, LevelsByRepetition(planet, FlowWays::SidesAndCorners));
    }
}

TEST(SphereFloodTest, WaterNeverClimbs)
{
    const RoughPlanet planet = MakeRoughPlanet(5u);
    LandFlood flood{};
    FloodLand(planet.Mesh, planet.Thickness, planet.Elevation, k_SeaLevelKm, FlowWays::Sides, flood);
    ASSERT_EQ(flood.DownstreamFirst.size(), planet.Elevation.size());
    std::vector<uint8_t> isDrained(planet.Elevation.size(), 0u);

    for (size_t i = 0u; i < flood.DownstreamFirst.size(); ++i)
    {
        const uint32_t cell = flood.DownstreamFirst[i];
        const uint32_t next = flood.Receiver[cell];
        EXPECT_EQ(isDrained[cell], 0u);
        EXPECT_TRUE(next == cell || isDrained[next] != 0u);
        EXPECT_LE(flood.LevelKm[next], flood.LevelKm[cell]);
        EXPECT_EQ(i < flood.FirstLand, flood.LevelKm[cell] == k_FloodAtSea);
        isDrained[cell] = 1u;
    }
}

TEST(SphereFloodTest, NothingIsReachedWithoutAnOcean)
{
    RoughPlanet planet = MakeRoughPlanet(6u);
    std::ranges::fill(planet.Thickness, 40.0f);
    LandFlood flood{};
    BasinMap basins{};
    FloodLand(planet.Mesh, planet.Thickness, planet.Elevation, k_SeaLevelKm, FlowWays::Sides, flood);
    const DepressionStats stats = SolveDepressions(planet.Mesh, planet.Elevation, k_SeaLevelKm, 0.02, 0.5, flood, basins);
    EXPECT_TRUE(flood.DownstreamFirst.empty());
    EXPECT_EQ(stats.Count, 0);
}

namespace
{
    RoughPlanet MakeRoughPlanet(uint32_t seed)
    {
        RoughPlanet planet{ .Mesh = continuum::sphere::BuildSphereMesh(4u, 6371.0), .Thickness = {}, .Elevation = {} };
        std::mt19937 random(seed);

        for (const math::Double3& dir : planet.Mesh.CellDirs)
        {
            const bool ocean = dir.z < -0.3;
            const float height = 0.1f * static_cast<float>(random() % 40u) - 1.5f;
            planet.Thickness.push_back(ocean ? 7.0f : 40.0f);
            planet.Elevation.push_back(ocean ? -4.0f : height);
        }

        return planet;
    }

    std::vector<float> LevelsByRepetition(const RoughPlanet& planet, FlowWays ways)
    {
        const size_t nCells = planet.Elevation.size();
        std::vector<float> levels(nCells, k_FloodNotReached);

        for (size_t i = 0u; i < nCells; ++i)
        {
            if (planet.Thickness[i] <= 20.0f && static_cast<double>(planet.Elevation[i]) < k_SeaLevelKm)
            {
                levels[i] = k_FloodAtSea;
            }
        }

        bool changed = true;

        while (changed)
        {
            changed = false;

            for (size_t i = 0u; i < nCells; ++i)
            {
                float lowest = k_FloodNotReached;

                for (size_t slot = 0u; slot < 8u; slot += static_cast<size_t>(ways))
                {
                    lowest = std::min(lowest, levels[static_cast<size_t>(planet.Mesh.CellRing[(i * 8u) + slot])]);
                }

                const bool isUnderSea = static_cast<double>(planet.Elevation[i]) <= k_SeaLevelKm;
                const float level = std::max(lowest, isUnderSea ? k_FloodAtSea : planet.Elevation[i]);

                if (level < levels[i])
                {
                    levels[i] = level;
                    changed = true;
                }
            }
        }

        return levels;
    }
}
