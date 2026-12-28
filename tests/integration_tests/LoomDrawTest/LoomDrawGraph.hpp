#pragma once
#ifndef DIAMOND_DOGS_LOOM_DRAW_GRAPH_TEST_HPP
#define DIAMOND_DOGS_LOOM_DRAW_GRAPH_TEST_HPP
#include "Compile.hpp"
#include "FrameTarget.hpp"
#include "LoomDrawPasses.hpp"
#include "LoomGraph.hpp"
#include "DeviceRequirements.hpp"
#include <memory>
#include <span>

class ResourceContext;

namespace bootstrap
{
    struct DeviceFilter;
}

namespace rhi
{
    class ShaderBundle;
    class Device;
}

namespace loom
{
    class CollectingSink;
    class GraphBuilder;
}

// LoomDrawPasses' graph on loom_vulkan, for LoomDrawTest (headless) and LoomTriangleTest (a swapchain)
namespace loom_draw
{
    // Shader objects give the dynamic state (Required). DrawIndirectCount is Wanted: without it, CountPath is passed over
    [[nodiscard]] std::span<const bootstrap::Need> DeviceNeeds() noexcept;

    struct RealizeArguments
    {
        const rhi::ShaderBundle& Bundle;
        const bootstrap::DeviceFilter& Filter;
        ResourceContext& Resources;
        const rhi::Device& Device;
        int32_t FrameSlots;
        loom::CollectingSink& Sink;
        std::span<const loom::FrameTargetBinding> Targets;
        double TargetSettleSeconds;
        // Empty: the device chooses the depth path
        std::span<const loom::ForcedPath> ForcedPaths;
    };

    // Compiles and realizes LoomDrawPasses' graph. Prints the failure to stderr and returns null when a stage fails.
    [[nodiscard]] std::unique_ptr<loom::Graph> BuildAndRealize(const RealizeArguments& arguments);
    // The same for the graph that `build` declares
    [[nodiscard]] std::unique_ptr<loom::Graph> BuildAndRealize(const RealizeArguments& arguments,
                                                               void (*build)(loom::GraphBuilder&));

    void PrintDiagnostics(const loom::CollectingSink& sink);
}

#endif // !DIAMOND_DOGS_LOOM_DRAW_GRAPH_TEST_HPP
