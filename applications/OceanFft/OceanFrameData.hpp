#pragma once
#ifndef OCEAN_FFT_LOOM_OCEAN_FRAME_DATA_HPP
#define OCEAN_FFT_LOOM_OCEAN_FRAME_DATA_HPP
#include "OceanFft.host.hpp"
#include "OceanSettings.hpp"
#include "math/MathStorage.hpp"
#include <array>
#include <cstdint>

// Pure functions from the settings, the camera and the subsystems' per-frame terms to the shader structs. They store
// nothing: the caller keeps the ViewHistory that BuildViewFrame returns and passes it back next frame.
namespace ocean
{
    using HostViewParameters =
        ocean_fft_shaders::OceanViewParameters<ocean_fft_shaders::CookProfile::Spirv, lodestone::LayoutRule::Std140>;
    using HostFrameConstants =
        ocean_fft_shaders::FrameConstants<ocean_fft_shaders::CookProfile::Spirv, lodestone::LayoutRule::Std140>;

    struct CameraFrame
    {
        // a column-vector matrix stored by rows, with no jitter
        math::Float4x4 ViewProjection;
        math::Float3 Position;
        // pixels
        math::Float2 Extent;
    };

    // what the previous frame used, for the motion vectors. Valid is false on the first frame and after a cut
    struct ViewHistory
    {
        math::Float4x4 ViewProjection;
        math::Float2 JitterNdc;
        bool Valid{ false };
    };

    struct ViewFrame
    {
        math::Float4x4 JitteredViewProjection;
        math::Float2 JitterNdc;
        // the previous frame's values, or this frame's when there is no history
        ViewHistory Previous;
        // what the caller passes to the next frame
        ViewHistory Next;
    };

    struct CascadeTerms
    {
        std::array<float, k_SurfaceCascadeCount> LengthScales{};
        // texels per edge of mip 0
        int32_t Size{ 0 };
    };

    // written by the foam step of the simulation each frame
    struct FoamViewTerms
    {
        math::Float4 PersistentFoamParameters;
        math::Float4 FoamDrift;
        math::Float4 FoamResidualParameters;
        // the foam material's albedo tint, from the packer
        math::Float3 MaterialTint{ 1.0f, 1.0f, 1.0f };
    };

    // the environment's (or Bruneton's) lighting for this frame
    struct LightingTerms
    {
        std::array<math::Float4, 9> SkyShCoeffs{};
        math::Float3 SunRadianceAp1{ 1.0f, 1.0f, 1.0f };
        math::Float3 SunDirection{ 0.0f, 1.0f, 0.0f };
    };

    /** @brief Returns the jittered view-projection for this frame and the history for the next. The jitter is an
     *  8-sample Halton sequence, and is zero when TAA is off or frames must be repeatable. */
    [[nodiscard]] ViewFrame BuildViewFrame(const CameraFrame& camera,
                                           const TemporalSettings& temporal,
                                           uint64_t frame_number,
                                           const ViewHistory& previous) noexcept;

    /** @brief Returns the direction towards the sun from its elevation and azimuth, in radians. */
    [[nodiscard]] math::Float3 SunDirectionFromAngles(float elevation, float azimuth) noexcept;

    [[nodiscard]] HostViewParameters BuildViewParameters(const ViewFrame& view,
                                                         const CameraFrame& camera,
                                                         double simulation_time,
                                                         const OceanSettings& settings,
                                                         const CascadeTerms& cascades,
                                                         const FoamViewTerms& foam,
                                                         const LightingTerms& lighting) noexcept;

    [[nodiscard]] HostFrameConstants BuildFrameConstants(const ViewFrame& view,
                                                         const OceanSettings& settings,
                                                         const LightingTerms& lighting) noexcept;
}

#endif // !OCEAN_FFT_LOOM_OCEAN_FRAME_DATA_HPP
