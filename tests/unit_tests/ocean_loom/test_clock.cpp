#include <gtest/gtest.h>

#include "OceanClock.hpp"

namespace
{
    using ocean::ClockTick;
    using ocean::OceanClock;

    TEST(OceanClockTest, RunningAdvancesByScaledFrameTime)
    {
        OceanClock clock;
        const ClockTick tick = clock.Advance(0.5, 2.0);

        EXPECT_DOUBLE_EQ(tick.Time, 1.0);
        EXPECT_DOUBLE_EQ(tick.FoamStep, 1.0);
        EXPECT_FALSE(tick.DriftPinned);
        EXPECT_FALSE(tick.TimeJumped);
    }

    TEST(OceanClockTest, PausedHoldsTimeAndFoam)
    {
        OceanClock clock;
        (void)clock.Advance(1.0, 1.0);
        clock.SetPaused(true);
        const ClockTick tick = clock.Advance(1.0, 1.0);

        EXPECT_DOUBLE_EQ(tick.Time, 1.0);
        EXPECT_DOUBLE_EQ(tick.FoamStep, 0.0);
    }

    TEST(OceanClockTest, SetTimeJumpsAndPinsTheDriftForOneFrame)
    {
        OceanClock clock;
        clock.SetPaused(true);
        clock.SetTime(42.0);
        const ClockTick first = clock.Advance(0.016, 1.0);
        const ClockTick second = clock.Advance(0.016, 1.0);

        EXPECT_DOUBLE_EQ(first.Time, 42.0);
        EXPECT_TRUE(first.DriftPinned);
        EXPECT_TRUE(first.TimeJumped);
        EXPECT_FALSE(second.DriftPinned);
        EXPECT_FALSE(second.TimeJumped);
    }

    // N steps from T must land exactly on T + N x step, as a jump to that time does
    TEST(OceanClockTest, StepsLandExactlyOnBasePlusCountTimesStep)
    {
        constexpr double k_Base = 1234.5;
        constexpr double k_Step = 0.1;
        constexpr int32_t k_Count = 7;

        OceanClock clock;
        clock.SetTime(k_Base);
        clock.Step(k_Count, k_Step);
        ClockTick tick{};

        for (int32_t frame = 0; frame < k_Count; ++frame)
        {
            tick = clock.Advance(0.5, 3.0);
            EXPECT_TRUE(tick.DriftPinned);
            EXPECT_DOUBLE_EQ(tick.FoamStep, k_Step);
        }

        EXPECT_EQ(tick.Time, k_Base + static_cast<double>(k_Count) * k_Step);
        EXPECT_FALSE(clock.Stepping());
        EXPECT_TRUE(clock.Paused());

        const ClockTick after = clock.Advance(0.5, 3.0);
        EXPECT_EQ(after.Time, tick.Time);
    }

    TEST(OceanClockTest, SetTimeCancelsAStepInProgress)
    {
        OceanClock clock;
        clock.Step(10, 1.0);
        (void)clock.Advance(0.016, 1.0);
        clock.SetTime(5.0);
        (void)clock.Advance(0.016, 1.0);
        const ClockTick tick = clock.Advance(0.016, 1.0);

        EXPECT_DOUBLE_EQ(tick.Time, 5.0);
        EXPECT_FALSE(clock.Stepping());
    }
}
