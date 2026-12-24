#include "UiTickPolicy.hpp"
#include <gtest/gtest.h>

namespace
{
    constexpr int64_t k_Ms = 1'000'000;

    constexpr UiTickSignals k_Quiet{ .Forced = false, .Input = false, .Animating = false };
    constexpr UiTickSignals k_Input{ .Forced = false, .Input = true, .Animating = false };
    constexpr UiTickSignals k_Animating{ .Forced = false, .Input = false, .Animating = true };
    constexpr UiTickSignals k_Forced{ .Forced = true, .Input = false, .Animating = false };

    // Ticks the policy as a frame loop would, and returns the reason
    UiTickReason Step(UiTickPolicy& policy, const UiTickSignals& signals, int64_t now_ns)
    {
        const UiTickReason reason = policy.Decide(signals, now_ns);
        policy.MarkFrame(reason, now_ns);
        return reason;
    }
}

TEST(UiTickPolicy, FirstFrameTicks)
{
    UiTickPolicy policy{ UiTickPolicy::k_DefaultIntervals };
    EXPECT_EQ(Step(policy, k_Quiet, 0), UiTickReason::Idle);
}

TEST(UiTickPolicy, IdleTicksAtFourHertz)
{
    UiTickPolicy policy{ UiTickPolicy::k_DefaultIntervals };
    (void)Step(policy, k_Quiet, 0);

    // one second of frames at 1 ms: ticks at 250, 500, 750 and 1000 ms
    int32_t ticks = 0;

    for (int64_t ms = 1; ms <= 1000; ++ms)
    {
        ticks += Step(policy, k_Quiet, ms * k_Ms) != UiTickReason::None ? 1 : 0;
    }

    EXPECT_EQ(ticks, 4);
    EXPECT_EQ(policy.Counts().Idle, 5);
    EXPECT_EQ(policy.Counts().Frames, 1001);
}

TEST(UiTickPolicy, AnimatingTicksAtSixtyHertz)
{
    UiTickPolicy policy{ UiTickPolicy::k_DefaultIntervals };
    (void)Step(policy, k_Quiet, 0);
    int32_t ticks = 0;

    for (int64_t ms = 1; ms <= 1000; ++ms)
    {
        ticks += Step(policy, k_Animating, ms * k_Ms) == UiTickReason::Animating ? 1 : 0;
    }

    // a tick at the first whole millisecond after each 16.67 ms: every 17 ms
    EXPECT_EQ(ticks, 58);
}

TEST(UiTickPolicy, InputAndForcedTickAtOnce)
{
    UiTickPolicy policy{ UiTickPolicy::k_DefaultIntervals };
    (void)Step(policy, k_Quiet, 0);
    EXPECT_EQ(Step(policy, k_Input, 1 * k_Ms), UiTickReason::Input);
    EXPECT_EQ(Step(policy, k_Input, 2 * k_Ms), UiTickReason::Input);
    EXPECT_EQ(Step(policy, k_Forced, 3 * k_Ms), UiTickReason::Forced);
    EXPECT_EQ(Step(policy, k_Quiet, 4 * k_Ms), UiTickReason::None);
}

TEST(UiTickPolicy, IdleCountsFromTheLastTick)
{
    UiTickPolicy policy{ UiTickPolicy::k_DefaultIntervals };
    (void)Step(policy, k_Quiet, 0);
    (void)Step(policy, k_Input, 200 * k_Ms);

    // 250 ms after the input tick, not after the first tick
    EXPECT_EQ(Step(policy, k_Quiet, 300 * k_Ms), UiTickReason::None);
    EXPECT_EQ(Step(policy, k_Quiet, 449 * k_Ms), UiTickReason::None);
    EXPECT_EQ(Step(policy, k_Quiet, 450 * k_Ms), UiTickReason::Idle);
}

TEST(UiTickPolicy, DecideChangesNothing)
{
    UiTickPolicy policy{ UiTickPolicy::k_DefaultIntervals };
    (void)Step(policy, k_Quiet, 0);

    // a frame whose tick did not run (the renderer was busy) asks again with the same answer
    EXPECT_EQ(policy.Decide(k_Quiet, 300 * k_Ms), UiTickReason::Idle);
    EXPECT_EQ(policy.Decide(k_Quiet, 300 * k_Ms), UiTickReason::Idle);
    EXPECT_EQ(policy.Counts().Frames, 1);
}
