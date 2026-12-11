#pragma once
#ifndef OCEAN_FFT_LOOM_FOAM_STEPPER_HPP
#define OCEAN_FFT_LOOM_FOAM_STEPPER_HPP
#include "OceanClock.hpp"
#include "OceanFft.host.hpp"
#include "OceanFrameData.hpp"
#include "OceanTypes.hpp"
#include "math/MathStorage.hpp"
#include <array>
#include <cstdint>

namespace ocean
{
    using HostFoamStepParameters =
        ocean_fft_shaders::OceanRender::OceanFoamStepCS::Params<ocean_fft_shaders::CookProfile::Spirv>;

    struct FoamStepResult
    {
        HostFoamStepParameters Step{};
        FoamViewTerms View{};
        bool RunStep{ false };
    };

    /** @brief Returns the wind drift velocity in world meters per second. */
    [[nodiscard]] math::Float2 ComputeFoamDriftVelocity(float wind_direction_radians,
                                                        float wind_speed,
                                                        float wind_drift) noexcept;

    /** @brief Tracks the persistent foam's drift and clipmap window origins across frames. Call Step once per frame. */
    class FoamStepper
    {
    public:
        [[nodiscard]] FoamStepResult Step(const ClockTick& tick,
                                          const FoamSettingsLoom& settings,
                                          math::Float2 window_center_xz,
                                          math::Float2 drift_velocity) noexcept;

        /** @brief Marks the clipmap history invalid so that the next enabled step resets every texel. */
        void Invalidate() noexcept;

        [[nodiscard]] std::array<double, 2> Drift() const noexcept;
        [[nodiscard]] std::array<int32_t, 4> WindowOrigins() const noexcept;

    private:
        // double so that a long run does not lose the drift offset
        std::array<double, 2> drift{};
        std::array<int32_t, 4> origins{};
        std::array<int32_t, 4> previousOrigins{};
        bool hasHistory{ false };
    };
}

#endif // !OCEAN_FFT_LOOM_FOAM_STEPPER_HPP
