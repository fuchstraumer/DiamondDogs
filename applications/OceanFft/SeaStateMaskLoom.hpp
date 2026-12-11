#pragma once
#ifndef OCEAN_FFT_LOOM_SEA_STATE_MASK_LOOM_HPP
#define OCEAN_FFT_LOOM_SEA_STATE_MASK_LOOM_HPP
#include "LoomKeys.hpp"
#include "OceanFft.host.hpp"
#include "math/Math.hpp"

namespace loom
{
    class Graph;
    class GraphBuilder;
}

namespace pyramid
{
    class LoomMipChain;
}

namespace ocean
{
    struct SeaStateMaskSettings;

    using HostSeaStateMaskParams =
        ocean_fft_shaders::SeaStateMask::SeaStateMaskCS::Params<ocean_fft_shaders::CookProfile::Spirv>;

    // The sea-state mask: the wind sea's energy scale over a world-space tile, which the surface and the G-buffer read
    // (SeaStateMask in OceanRenderCommon.slang). This class declares the image and the noise pass that writes it, which
    // runs only when its params change. A weather simulation can supply the same image key instead of this pass.
    class OceanSeaStateMaskGraph
    {
    public:
        static void Declare(loom::GraphBuilder& graph, pyramid::LoomMipChain* mip_chain);

        // the noise params; Loom compares the bytes, so setting the same values every frame does not rerun the pass
        static void SetParams(loom::Graph& graph,
                              const SeaStateMaskSettings& settings,
                              float wind_direction_radians);

        // the drift along the wind at a simulation time, wrapped to the tile: the FrameConstants offset. A function of
        // the time alone, so a held time always shows the same mask
        [[nodiscard]] static math::Float2 DriftOffset(const SeaStateMaskSettings& settings,
                                                      float wind_direction_radians,
                                                      double simulation_time) noexcept;

        [[nodiscard]] static loom::ResourceKey<loom::Image> MaskKey() noexcept;
        [[nodiscard]] static loom::PassKey MaskPassKey() noexcept;
        [[nodiscard]] static loom::AnchorKey GetAnchor() noexcept;
    };
}

#endif // !OCEAN_FFT_LOOM_SEA_STATE_MASK_LOOM_HPP
