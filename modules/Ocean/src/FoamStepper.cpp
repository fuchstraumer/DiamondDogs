#include "FoamStepper.hpp"
#include <algorithm>
#include <cmath>

namespace ocean
{
    namespace
    {
        constexpr int32_t k_ClipmapLevels = 2;
        constexpr double k_MinDecayTime = 1.0e-3;
        constexpr double k_SubsurfaceDecayTime = 20.0;
        constexpr double k_SubsurfaceProductionScale = 0.8;
        constexpr double k_SubsurfaceDiffusionRate = 6.0;

        [[nodiscard]] math::shader_host::Int4 ToInt4(const std::array<int32_t, 4>& values) noexcept;
    }

    math::Float2 ComputeFoamDriftVelocity(float wind_direction_radians, float wind_speed, float wind_drift) noexcept
    {
        const double speed = static_cast<double>(wind_speed) * static_cast<double>(wind_drift);
        const double angle = static_cast<double>(wind_direction_radians);
        return math::Float2{ static_cast<float>(std::cos(angle) * speed),
                             static_cast<float>(std::sin(angle) * speed) };
    }

    FoamStepResult FoamStepper::Step(const ClockTick& tick,
                                     const FoamSettingsLoom& settings,
                                     math::Float2 window_center_xz,
                                     math::Float2 drift_velocity) noexcept
    {
        FoamStepResult result{};

        if (settings.Enabled == 0u)
        {
            hasHistory = false;
            result.RunStep = false;
            result.Step.StepParams.WindowOrigins = ToInt4(origins);
            result.Step.StepParams.PreviousOrigins = ToInt4(origins);
            result.Step.StepParams.DecayFactor = 1.0f;
            result.Step.StepParams.ProductionStep = 0.0f;
            result.Step.StepParams.Reset = 1u;
            result.Step.StepParams.Pad0 = 0u;
            result.Step.StepParams.Drift =
                math::Float4{ static_cast<float>(drift[0]), static_cast<float>(drift[1]), 0.0f, 0.0f };
            result.Step.StepParams.SubsurfaceParameters = math::Float4{ 1.0f, 0.0f, 0.0f, 0.0f };

            result.View.PersistentFoamParameters =
                math::Float4{ 0.0f, settings.ThresholdRaise, settings.TexelSizes.x, settings.TexelSizes.y };
            result.View.FoamDrift = math::Float4{ static_cast<float>(drift[0]), static_cast<float>(drift[1]),
                                                  window_center_xz.x, window_center_xz.y };
            result.View.FoamResidualParameters =
                math::Float4{ settings.ResidualAmount, settings.ResidualSoftness, settings.TextureTileSize, 0.0f };
            return result;
        }

        if (tick.TimeJumped)
        {
            hasHistory = false;
        }

        if (tick.DriftPinned)
        {
            drift[0] = static_cast<double>(drift_velocity.x) * tick.Time;
            drift[1] = static_cast<double>(drift_velocity.y) * tick.Time;
        }
        else
        {
            drift[0] += static_cast<double>(drift_velocity.x) * tick.FoamStep;
            drift[1] += static_cast<double>(drift_velocity.y) * tick.FoamStep;
        }

        const double halfSize = static_cast<double>(settings.Resolution / 2);
        const std::array<double, k_ClipmapLevels> texelSizes
        {
            static_cast<double>(settings.TexelSizes.x),
            static_cast<double>(settings.TexelSizes.y),
        };
        const std::array<double, 2> center
        {
            static_cast<double>(window_center_xz.x),
            static_cast<double>(window_center_xz.y),
        };

        for (int32_t level = 0; level < k_ClipmapLevels; ++level)
        {
            for (int32_t axis = 0; axis < 2; ++axis)
            {
                const double framePosition = center[axis] - drift[axis];
                origins[(2 * level) + axis] =
                    static_cast<int32_t>(std::floor((framePosition / texelSizes[level]) - halfSize));
            }
        }

        const bool advanceStep = tick.FoamStep > 0.0;
        const bool runStep = advanceStep || !hasHistory;
        const double decayTime = std::max(static_cast<double>(settings.DecayTime), k_MinDecayTime);

        result.RunStep = runStep;
        result.Step.StepParams.WindowOrigins = ToInt4(origins);
        result.Step.StepParams.PreviousOrigins = hasHistory ? ToInt4(previousOrigins) : ToInt4(origins);
        result.Step.StepParams.DecayFactor =
            advanceStep ? static_cast<float>(std::exp(-tick.FoamStep / decayTime)) : 1.0f;
        result.Step.StepParams.ProductionStep =
            advanceStep ? static_cast<float>((static_cast<double>(settings.PersistenceGain) / decayTime) * tick.FoamStep)
                        : 0.0f;
        result.Step.StepParams.Reset = hasHistory ? 0u : 1u;
        result.Step.StepParams.Pad0 = 0u;
        const float subsurfaceDecay =
            advanceStep ? static_cast<float>(std::exp(-tick.FoamStep / k_SubsurfaceDecayTime)) : 1.0f;
        const float subsurfaceProduction =
            advanceStep ? static_cast<float>(k_SubsurfaceProductionScale * result.Step.StepParams.ProductionStep)
                        : 0.0f;
        const float subsurfaceDiffusion =
            advanceStep ? static_cast<float>(1.0 - std::exp(-k_SubsurfaceDiffusionRate * tick.FoamStep)) : 0.0f;
        result.Step.StepParams.Drift =
            math::Float4{ static_cast<float>(drift[0]), static_cast<float>(drift[1]), 0.0f, 0.0f };
        result.Step.StepParams.SubsurfaceParameters =
            math::Float4{ subsurfaceDecay, subsurfaceProduction, subsurfaceDiffusion, 0.0f };

        if (runStep)
        {
            previousOrigins = origins;
            hasHistory = true;
        }

        result.View.PersistentFoamParameters =
            math::Float4{ 1.0f, settings.ThresholdRaise, settings.TexelSizes.x, settings.TexelSizes.y };
        result.View.FoamDrift = math::Float4{ static_cast<float>(drift[0]), static_cast<float>(drift[1]),
                                              window_center_xz.x, window_center_xz.y };
        result.View.FoamResidualParameters =
            math::Float4{ settings.ResidualAmount, settings.ResidualSoftness, settings.TextureTileSize, 0.0f };

        return result;
    }

    void FoamStepper::Invalidate() noexcept
    {
        hasHistory = false;
    }

    std::array<double, 2> FoamStepper::Drift() const noexcept
    {
        return drift;
    }

    std::array<int32_t, 4> FoamStepper::WindowOrigins() const noexcept
    {
        return origins;
    }

    namespace
    {
        math::shader_host::Int4 ToInt4(const std::array<int32_t, 4>& values) noexcept
        {
            return math::shader_host::Int4{ values[0], values[1], values[2], values[3] };
        }
    }
}
