#include "ErosionRocks.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>

namespace
{
    using namespace planet::erosion;

    // The dial is an exponent around the middle rock: 1 is the rock table, 0 makes all rock alike, 2 squares the differences.
    TEST(ErosionRocks, ContrastTurnsAroundTheMiddleRock)
    {
        for (const double contrast : { 0.0, 1.0, 1.6, 2.4 })
        {
            EXPECT_NEAR(ContrastedStrength(0.5, contrast), 0.5, 1.0e-12);
        }

        EXPECT_NEAR(ContrastedStrength(1.4, 0.0), 0.5, 1.0e-12);
        EXPECT_NEAR(ContrastedStrength(1.4, 1.0), 1.4, 1.0e-12);
        EXPECT_NEAR(ContrastedStrength(0.25, 2.0), 0.125, 1.0e-12);
        EXPECT_NEAR(ContrastedStrength(1.0, 2.0), 2.0, 1.0e-12);
    }

    TEST(ErosionRocks, HardRockStandsSteeperWithTheDialAndShaleDoesNot)
    {
        constexpr double k_PatchDeg = 40.0;

        for (const geo::RockFamily hard : { geo::RockFamily::Granitic, geo::RockFamily::Limestone })
        {
            EXPECT_DOUBLE_EQ(CliffAngleDeg(hard, k_PatchDeg, 0.0), k_PatchDeg);
            EXPECT_GT(CliffAngleDeg(hard, k_PatchDeg, 0.5), k_PatchDeg);
            EXPECT_GT(CliffAngleDeg(hard, k_PatchDeg, 1.0), CliffAngleDeg(hard, k_PatchDeg, 0.5));
            EXPECT_LT(CliffAngleDeg(hard, k_PatchDeg, 2.0), 90.0);
        }

        const double shaleDeg = CliffAngleDeg(geo::RockFamily::ShaleSlate, k_PatchDeg, 1.0);
        EXPECT_LE(shaleDeg, k_PatchDeg);
        EXPECT_LT(shaleDeg, CliffAngleDeg(geo::RockFamily::Granitic, k_PatchDeg, 1.0));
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
