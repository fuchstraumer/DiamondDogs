#include "ErosionPlanet.hpp"
#include "PlanetConstants.hpp"

#include <gtest/gtest.h>

namespace
{
    using namespace planet::erosion;

    // The most sediment that a river can carry goes as K / G, and does not depend on gravity.
    TEST(ErosionPlanet, RiversCutLessAtLowGravityAndCarryTheSameLoad)
    {
        planet::PlanetConstants world = planet::MakePlanetConstants(planet::PlanetDescriptor{});
        world.GravityMPerS2 *= 0.5;
        const double riverK = RiverK(7.0e-6, 1.0, world);
        EXPECT_DOUBLE_EQ(riverK, 3.5e-6);
        EXPECT_DOUBLE_EQ(riverK / RiverDepositionG(1.1, 1.0, world), 7.0e-6 / 1.1);

        // the steepness counts twice with a power of 2, and gravity with it
        const double steepK = RiverK(7.0e-6, 2.0, world);
        EXPECT_DOUBLE_EQ(steepK, 1.75e-6);
        EXPECT_DOUBLE_EQ(steepK / RiverDepositionG(1.1, 2.0, world), 7.0e-6 / 1.1);
    }
}
