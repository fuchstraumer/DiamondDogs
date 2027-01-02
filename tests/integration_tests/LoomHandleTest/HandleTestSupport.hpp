#pragma once
#ifndef DIAMOND_DOGS_LOOM_HANDLE_TEST_SUPPORT_HPP
#define DIAMOND_DOGS_LOOM_HANDLE_TEST_SUPPORT_HPP
#include "LoomDiagnostic.hpp"
#include "LoomGraph.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "math/MathStorage.hpp"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string_view>

class ResourceContext;
struct HeadlessBoot;

namespace loom
{
    class GraphBuilder;
}

// What both scenarios of LoomHandleTest use: compile and realize, one frame, and the comparison with the CPU.
namespace handle_test
{

    constexpr inline int32_t k_FrameSlots = 2;
    constexpr inline uint64_t k_TimeoutNs = 5'000'000'000ull;

    // The bundles in boot order
    constexpr inline size_t k_BoundBundle = 0u;
    constexpr inline size_t k_HandleBundle = 1u;
    constexpr inline size_t k_TileBundle = 2u;

    // Compiles the graph for the bundle and realizes it on `resources`. Prints the reason of a failure.
    [[nodiscard]] loom::RealizeResult BuildGraph(HeadlessBoot& boot, const loom::GraphBuilder& builder, size_t bundle_index,
                                                 ResourceContext& resources, std::span<const loom::FrameTargetBinding> targets,
                                                 loom::CollectingSink& sink);

    // Calls Tick until a frame is submitted in which every pass ran, and returns the count of frames that it submitted. That
    // is more than 1 when the first ones skip a pass, as the first frame of an OfTarget image does. Empty, with the reason
    // printed, on a failure or a timeout. It reports the graph's timeline to `resources`, so that destroys wait for the frame.
    [[nodiscard]] std::optional<int32_t> SubmitFrame(loom::Graph& graph, ResourceContext& resources);

    using TexelFunction = std::function<math::Float4(int32_t, int32_t)>;

    // Uploads a square rgba32f image that compute shaders sample
    [[nodiscard]] rhi::ResourceFuture<GraphicsResource> CreateTexture(ResourceContext& resources, int32_t size,
                                                                      std::string_view name, const TexelFunction& texel);

    // Copies `source`, which has `buffer_texels` float4 values, back behind the graph's last submit, and compares the first
    // `count` with `expected(index)`.
    // Returns the count of failures, 0 or 1, and prints the first values that differ.
    [[nodiscard]] int32_t CheckTexels(ResourceContext& resources, const loom::Graph& graph, GraphicsResource source,
                                      size_t buffer_texels, size_t count, std::string_view name,
                                      const std::function<math::Float4(size_t)>& expected);

    void DestroyImport(ResourceContext& resources, GraphicsResource resource);

    void PrintDiagnostics(const loom::CollectingSink& sink);

}

#endif // !DIAMOND_DOGS_LOOM_HANDLE_TEST_SUPPORT_HPP
