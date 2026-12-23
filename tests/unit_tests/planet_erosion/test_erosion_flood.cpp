#include "ErosionFlood.hpp"
#include "ReferenceLakes.hpp"
#include "TestTerrain.hpp"

#include <gtest/gtest.h>

#include <bit>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace
{
    using test_terrain::Terrain;

    void ExpectSameFlood(const Terrain& terrain, float eps)
    {
        std::vector<float> seedH = terrain.GroundH;

        for (float& height : seedH)
        {
            height -= 1.5f;
        }

        std::vector<float> fast(terrain.GroundH.size(), 0.0f);
        std::vector<float> plain(terrain.GroundH.size(), 0.0f);
        planet::erosion::PriorityFlood(terrain.Width, terrain.Height, terrain.GroundH, seedH, terrain.IsSeed, eps, fast);
        reference::PriorityFlood(terrain.Width, terrain.Height, terrain.GroundH, seedH, terrain.IsSeed, eps, plain);

        for (size_t i = 0u; i < fast.size(); ++i)
        {
            ASSERT_EQ(std::bit_cast<uint32_t>(fast[i]), std::bit_cast<uint32_t>(plain[i])) << "cell " << i << " eps " << eps;
        }
    }

    TEST(ErosionFlood, MatchesThePlainPriorityFlood)
    {
        for (uint32_t seed = 0u; seed < 60u; ++seed)
        {
            const Terrain terrain = test_terrain::MakeTerrain(seed);
            ExpectSameFlood(terrain, 0.0f);
            ExpectSameFlood(terrain, 1.0e-3f);
            ExpectSameFlood(terrain, 0.5f);
        }
    }

    TEST(ErosionFlood, SeedsOnlyInTheOcean)
    {
        for (uint32_t seed = 0u; seed < 60u; ++seed)
        {
            Terrain terrain = test_terrain::MakeTerrain(seed);

            for (size_t i = 0u; i < terrain.IsSeed.size(); ++i)
            {
                terrain.IsSeed[i] = (terrain.GroundH[i] < 0.0f) ? 1u : 0u;
            }

            ExpectSameFlood(terrain, 0.0f);
            ExpectSameFlood(terrain, 1.0e-3f);
        }
    }

    TEST(ErosionFlood, AGridWithNoSeedKeepsItsGround)
    {
        Terrain terrain = test_terrain::MakeTerrain(3u);
        std::vector<float> filled(terrain.GroundH.size(), 0.0f);
        terrain.IsSeed.assign(terrain.IsSeed.size(), 0u);
        planet::erosion::PriorityFlood(terrain.Width, terrain.Height, terrain.GroundH, terrain.GroundH, terrain.IsSeed, 0.0f, filled);
        EXPECT_EQ(filled, terrain.GroundH);
    }
}
