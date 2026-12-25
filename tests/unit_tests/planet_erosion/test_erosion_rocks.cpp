#include "ErosionRocks.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>

namespace
{
    using namespace planet::erosion;

    TEST(ErosionRocks, TheMiddleRockKeepsItsStrengthAtEveryContrast)
    {
        EXPECT_DOUBLE_EQ(ContrastedStrength(0.5, 0.0), 0.5);
        EXPECT_DOUBLE_EQ(ContrastedStrength(0.5, 1.8), 0.5);
        EXPECT_DOUBLE_EQ(ContrastedStrength(1.4, 1.0), 1.4);
    }

    TEST(ErosionRocks, HardRockStandsSteeperWithTheDialAndShaleDoesNot)
    {
        EXPECT_DOUBLE_EQ(CliffAngleDeg(geo::RockFamily::Granitic, 45.0, 0.0), 45.0);
        EXPECT_DOUBLE_EQ(CliffAngleDeg(geo::RockFamily::Granitic, 45.0, 1.0), 50.0);
        EXPECT_DOUBLE_EQ(CliffAngleDeg(geo::RockFamily::Limestone, 45.0, 1.0), 55.0);
        EXPECT_DOUBLE_EQ(CliffAngleDeg(geo::RockFamily::ShaleSlate, 30.0, 2.0), 30.0);
    }

    TEST(ErosionRocks, EachGradeIsHarderThanTheOneAboveIt)
    {
        const std::array<std::array<float, 4>, k_GradedRockCount> rocks = GradedRockProps(1.8);

        for (const size_t first : { size_t{ 0u }, size_t{ 3u } })
        {
            EXPECT_GT(rocks[first][0], rocks[first + 1u][0]);
            EXPECT_GT(rocks[first + 1u][0], rocks[first + 2u][0]);
        }

        // rock that began as mud stays the weaker one, so the bands along the folds stay
        for (size_t grade = 0u; grade < 3u; ++grade)
        {
            EXPECT_GT(rocks[3u + grade][0], rocks[grade][0]);
        }

        const std::array<float, 4> granite = RockProps(RockStrength{ 0.25, 0.75, 45.0, 35.0 }, 1.8);
        EXPECT_GT(rocks[2][0], granite[0]);
    }
}
