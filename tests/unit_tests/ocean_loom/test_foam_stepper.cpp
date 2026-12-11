#include <gtest/gtest.h>

#include "FoamStepper.hpp"
#include "OceanClock.hpp"
#include <cmath>

namespace
{
    using ocean::ClockTick;
    using ocean::ComputeFoamDriftVelocity;
    using ocean::FoamSettingsLoom;
    using ocean::FoamStepper;
    using ocean::FoamStepResult;
    using ocean::OceanClock;

    FoamSettingsLoom EnabledSettings() noexcept
    {
        FoamSettingsLoom settings{};
        settings.Enabled = 1u;
        return settings;
    }

    TEST(FoamStepperTest, DisabledSkipsStepAndClearsHistory)
    {
        FoamStepper stepper;
        FoamSettingsLoom settings{};
        settings.Enabled = 0u;

        const ClockTick tick{ .Time = 1.0, .FoamStep = 0.016, .DriftPinned = false, .TimeJumped = false };
        const FoamStepResult result = stepper.Step(tick, settings, math::Float2{ 0.0f, 0.0f }, math::Float2{ 1.0f, 0.0f });

        EXPECT_FALSE(result.RunStep);
        EXPECT_FLOAT_EQ(result.View.PersistentFoamParameters.x, 0.0f);
        EXPECT_EQ(result.Step.StepParams.Reset, 1u);
        EXPECT_FLOAT_EQ(result.Step.StepParams.DecayFactor, 1.0f);
        EXPECT_FLOAT_EQ(result.Step.StepParams.ProductionStep, 0.0f);
    }

    TEST(FoamStepperTest, FirstEnabledStepResetsAndSubsequentStepsKeepHistory)
    {
        FoamStepper stepper;
        const FoamSettingsLoom settings = EnabledSettings();
        const math::Float2 velocity{ 2.0f, -1.0f };

        const ClockTick firstTick{ .Time = 0.5, .FoamStep = 0.5, .DriftPinned = false, .TimeJumped = false };
        const FoamStepResult first = stepper.Step(firstTick, settings, math::Float2{ 10.0f, 20.0f }, velocity);

        EXPECT_TRUE(first.RunStep);
        EXPECT_EQ(first.Step.StepParams.Reset, 1u);
        EXPECT_NEAR(first.Step.StepParams.DecayFactor, std::exp(-0.5f / settings.DecayTime), 1.0e-5f);
        EXPECT_NEAR(first.Step.StepParams.ProductionStep, (settings.PersistenceGain / settings.DecayTime) * 0.5f, 1.0e-5f);
        EXPECT_FLOAT_EQ(first.View.PersistentFoamParameters.x, 1.0f);

        const ClockTick secondTick{ .Time = 1.0, .FoamStep = 0.5, .DriftPinned = false, .TimeJumped = false };
        const FoamStepResult second = stepper.Step(secondTick, settings, math::Float2{ 12.0f, 20.0f }, velocity);

        EXPECT_TRUE(second.RunStep);
        EXPECT_EQ(second.Step.StepParams.Reset, 0u);
        EXPECT_EQ(second.Step.StepParams.PreviousOrigins.x, first.Step.StepParams.WindowOrigins.x);
        EXPECT_EQ(second.Step.StepParams.PreviousOrigins.y, first.Step.StepParams.WindowOrigins.y);
        EXPECT_EQ(second.Step.StepParams.PreviousOrigins.z, first.Step.StepParams.WindowOrigins.z);
        EXPECT_EQ(second.Step.StepParams.PreviousOrigins.w, first.Step.StepParams.WindowOrigins.w);
    }

    TEST(FoamStepperTest, PausedAfterHistorySkipsStepAndHoldsValues)
    {
        FoamStepper stepper;
        const FoamSettingsLoom settings = EnabledSettings();
        const math::Float2 velocity{ 1.5f, 0.5f };

        const ClockTick runTick{ .Time = 0.5, .FoamStep = 0.5, .DriftPinned = false, .TimeJumped = false };
        (void)stepper.Step(runTick, settings, math::Float2{ 0.0f, 0.0f }, velocity);

        const ClockTick pausedTick{ .Time = 0.5, .FoamStep = 0.0, .DriftPinned = false, .TimeJumped = false };
        const FoamStepResult paused = stepper.Step(pausedTick, settings, math::Float2{ 0.0f, 0.0f }, velocity);

        EXPECT_FALSE(paused.RunStep);
        EXPECT_EQ(paused.Step.StepParams.Reset, 0u);
        EXPECT_FLOAT_EQ(paused.Step.StepParams.DecayFactor, 1.0f);
        EXPECT_FLOAT_EQ(paused.Step.StepParams.ProductionStep, 0.0f);
    }

    // N steps from T and a jump to T + N x step must produce identical drift and window origins
    TEST(FoamStepperTest, SteppedRunMatchesJumpAtTargetTime)
    {
        constexpr double k_Base = 100.0;
        constexpr double k_Step = 0.25;
        constexpr int32_t k_Count = 8;

        const FoamSettingsLoom settings = EnabledSettings();
        const math::Float2 center{ 50.0f, -30.0f };
        const math::Float2 velocity = ComputeFoamDriftVelocity(0.75f, 12.0f, settings.WindDrift);

        OceanClock steppedClock;
        steppedClock.SetTime(k_Base);
        steppedClock.Step(k_Count, k_Step);

        FoamStepper steppedFoam;
        FoamStepResult steppedResult{};

        for (int32_t frame = 0; frame < k_Count; ++frame)
        {
            const ClockTick tick = steppedClock.Advance(0.016, 1.0);
            steppedResult = steppedFoam.Step(tick, settings, center, velocity);
        }

        OceanClock jumpedClock;
        jumpedClock.SetPaused(true);
        jumpedClock.SetTime(k_Base + static_cast<double>(k_Count) * k_Step);
        const ClockTick jumpedTick = jumpedClock.Advance(0.016, 1.0);

        FoamStepper jumpedFoam;
        const FoamStepResult jumpedResult = jumpedFoam.Step(jumpedTick, settings, center, velocity);

        EXPECT_TRUE(jumpedTick.TimeJumped);
        EXPECT_EQ(jumpedResult.Step.StepParams.Reset, 1u);
        EXPECT_DOUBLE_EQ(steppedFoam.Drift()[0], jumpedFoam.Drift()[0]);
        EXPECT_DOUBLE_EQ(steppedFoam.Drift()[1], jumpedFoam.Drift()[1]);
        EXPECT_EQ(steppedFoam.WindowOrigins(), jumpedFoam.WindowOrigins());
        EXPECT_EQ(steppedResult.Step.StepParams.WindowOrigins.x, jumpedResult.Step.StepParams.WindowOrigins.x);
        EXPECT_EQ(steppedResult.Step.StepParams.WindowOrigins.y, jumpedResult.Step.StepParams.WindowOrigins.y);
        EXPECT_EQ(steppedResult.Step.StepParams.WindowOrigins.z, jumpedResult.Step.StepParams.WindowOrigins.z);
        EXPECT_EQ(steppedResult.Step.StepParams.WindowOrigins.w, jumpedResult.Step.StepParams.WindowOrigins.w);
    }
}
