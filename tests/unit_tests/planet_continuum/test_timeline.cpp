#include <gtest/gtest.h>

#include "Timeline.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <vector>

namespace
{
    using continuum::sphere::Timeline;
    using continuum::sphere::TimelineListener;

    constexpr double k_StepMy = 0.101637;
    constexpr double k_SpanMy = 445.0;

    std::vector<int32_t> SlowSteps(double saved_every_my)
    {
        Timeline time{ k_SpanMy, k_StepMy };
        time.Listen(TimelineListener::SlowProcesses, 1.0);
        time.Listen(TimelineListener::SavedFrame, saved_every_my);
        const std::span<const int32_t> due = time.DueSteps(TimelineListener::SlowProcesses);
        return std::vector<int32_t>(due.begin(), due.end());
    }
}

TEST(Timeline, WatcherAddsNoSlowStep)
{
    const std::vector<int32_t> reference = SlowSteps(5.0);
    EXPECT_EQ(reference, SlowSteps(0.7));
    EXPECT_EQ(reference, SlowSteps(2.5));
}

TEST(Timeline, DueStepIsNearestToItsTime)
{
    Timeline time{ k_SpanMy, k_StepMy };
    time.Listen(TimelineListener::SavedFrame, 0.7);
    const std::span<const int32_t> due = time.DueSteps(TimelineListener::SavedFrame);
    ASSERT_GT(due.size(), 600u);

    for (size_t i = 0u; i + 1u < due.size(); ++i)
    {
        const double dueMy = static_cast<double>(due[i]) * k_StepMy;
        EXPECT_LE(std::abs(dueMy - (0.7 * static_cast<double>(i))), 0.5 * k_StepMy + 1.0e-9);
    }
}

TEST(Timeline, StartAndEndAreAlwaysDue)
{
    Timeline time{ 10.0, k_StepMy };
    time.Listen(TimelineListener::SavedFrame, 1000.0);
    time.Listen(TimelineListener::SlowProcesses, 3.0);
    int32_t frames = 0;

    for (;; time.Advance())
    {
        frames += time.IsDue(TimelineListener::SavedFrame) ? 1 : 0;

        if (time.Step() == 0 || time.AtEnd())
        {
            EXPECT_TRUE(time.IsDue(TimelineListener::SavedFrame));
            EXPECT_TRUE(time.IsDue(TimelineListener::SlowProcesses));
        }

        if (time.AtEnd())
        {
            break;
        }
    }

    EXPECT_EQ(frames, 2);
    EXPECT_EQ(time.Step(), time.StepCount());
    EXPECT_NEAR(time.NowMy(), 10.0, 0.5 * k_StepMy);
}

TEST(Timeline, ListenerWithoutScheduleIsNeverDue)
{
    const Timeline time{ 10.0, k_StepMy };
    EXPECT_FALSE(time.IsDue(TimelineListener::SavedFrame));
}
