#pragma once
#ifndef DIAMOND_DOGS_LOOM_DRAW_PASSES_TEST_HPP
#define DIAMOND_DOGS_LOOM_DRAW_PASSES_TEST_HPP
#include "LoomKeys.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include <array>
#include <cstdint>

class ResourceContext;

namespace loom
{
    class GraphBuilder;
}

// The draw graph of LoomDrawTest (headless), LoomTriangleTest (a swapchain) and WebGpuLoomDrawTest (a
// browser). It uses no backend type. Four passes into the frame target
// k_Screen: Cull (compute) writes one indirect draw and a count; Prepass draws depth; GBuffer draws two colors with
// depth Equal; Light draws a fullscreen triangle from both and LoomFrame. Prepass and GBuffer cull back faces, and the
// triangle is counterclockwise in Y-up NDC. Prepass is a path list that produces the depth image: CountPath draws
// through DrawIndirectCount, and SinglePath, the fallback, through DrawIndirect. Both paths name the pass k_Prepass, so
// the pass indices below hold for either path.
namespace loom_draw
{
    inline constexpr loom::ResourceKey<loom::Buffer> k_Positions{ "LoomDraw.Positions" };
    inline constexpr loom::FrameTargetKey k_Screen{ "LoomDraw.Screen" };
    inline constexpr loom::PassKey k_Light{ "LoomDraw.Light" };
    inline constexpr loom::PathListKey k_DepthList{ "LoomDraw.DepthList" };
    inline constexpr loom::PathKey k_CountPath{ "LoomDraw.CountPath" };
    inline constexpr loom::PathKey k_SinglePath{ "LoomDraw.SinglePath" };
    inline constexpr std::array<float, 4u> k_FallbackColor{ 0.1f, 0.2f, 0.3f, 1.0f };

    // The passes in declaration order, which is their pass index
    enum PassIndex : int32_t
    {
        Cull = 0,
        Prepass = 1,
        GBuffer = 2,
        Light = 3,
        PassCount = 4
    };

    // Clip-space xyz and w = 1
    inline constexpr std::array<std::array<float, 4u>, 3u> k_Triangle
    {
        std::array<float, 4u>{ -0.8f, -0.8f, 0.5f, 1.0f },
        std::array<float, 4u>{ 0.8f, -0.8f, 0.5f, 1.0f },
        std::array<float, 4u>{ 0.0f, 0.8f, 0.5f, 1.0f },
    };

    // Declares the resources and adds the four passes
    void BuildDrawGraph(loom::GraphBuilder& graph);

    // The six positions: vertices 3 to 5 repeat 0 to 2, because the indirect draw starts at vertex 3
    [[nodiscard]] rhi::ResourceFuture<GraphicsResource> CreatePositions(ResourceContext& resources);
}

#endif // !DIAMOND_DOGS_LOOM_DRAW_PASSES_TEST_HPP
