#include "ErosionPlanet.hpp"
#include "PlanetConstants.hpp"

#include <gtest/gtest.h>

namespace
{
    using namespace planet::erosion;

    TEST(ErosionPlanet, EarthKeepsTheRiverNumbersToTheLastBit)
    {
        const planet::PlanetConstants earth = planet::MakePlanetConstants(planet::PlanetDescriptor{});
        EXPECT_EQ(GravityInEarths(earth), 1.0);
        EXPECT_EQ(RiverK(7.0e-6, earth), 7.0e-6);
        EXPECT_EQ(RiverDepositionG(1.1, earth), 1.1);
    }

    // The most sediment that a river can carry goes as K / G, and does not depend on gravity.
    TEST(ErosionPlanet, RiversCutLessAtLowGravityAndCarryTheSameLoad)
    {
        planet::PlanetConstants world = planet::MakePlanetConstants(planet::PlanetDescriptor{});
        world.GravityMPerS2 *= 0.5;
        const double riverK = RiverK(7.0e-6, world);
        EXPECT_DOUBLE_EQ(riverK, 3.5e-6);
        EXPECT_DOUBLE_EQ(riverK / RiverDepositionG(1.1, world), 7.0e-6 / 1.1);
    }
}
