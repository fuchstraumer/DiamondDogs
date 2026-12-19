#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_EROSION_GPU_HPP
#define DIAMOND_DOGS_PLANET_GEN_EROSION_GPU_HPP
#include "LoomKeys.hpp"
#include "ResourceTypes.hpp"
#include "RhiResourceFlags.hpp"
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>

struct HeadlessBoot;
class ResourceContext;

namespace loom
{
    class Graph;
    class GraphBuilder;
}

namespace planet::erosion
{
    constexpr BufferUsageBits k_GpuUav = BufferUsageBits::ComputeShaderUAV | BufferUsageBits::TransferSource;

    // Compiles and realizes the graph. Prints the Loom diagnostics and returns null on failure. label names the graph in
    // the error text.
    [[nodiscard]] std::unique_ptr<loom::Graph> CompileAndRealize(HeadlessBoot& boot,
                                                                 loom::GraphBuilder& builder,
                                                                 std::string_view label);

    // Ticks the graph until it is ready, or the timeout expires.
    [[nodiscard]] bool WaitGraphReady(loom::Graph& graph, ResourceContext& resources);

    [[nodiscard]] bool CreateAndSupplyBufferBytes(ResourceContext& resources,
                                                  loom::Graph& graph,
                                                  loom::ResourceKey<loom::Buffer> key,
                                                  std::span<const std::byte> initial_bytes,
                                                  BufferUsageBits usage,
                                                  ResourceDomain domain,
                                                  std::string_view name,
                                                  GraphicsResource& out_handle);

    [[nodiscard]] bool CreateReadbackBuffer(ResourceContext& resources,
                                            uint64_t byte_size,
                                            std::string_view name,
                                            GraphicsResource& out_handle);

    // Triggers one pass group and ticks until it submits. Fails if fewer passes ran than the group holds.
    [[nodiscard]] bool TickPassGroup(loom::Graph& graph,
                                     ResourceContext& resources,
                                     loom::PassGroupKey group_key);

    // Copies src to the staging buffer after the graph's last submit, then into dst.
    [[nodiscard]] bool ReadbackBytes(ResourceContext& resources,
                                     const loom::Graph& graph,
                                     GraphicsResource src,
                                     GraphicsResource staging,
                                     std::span<std::byte> dst);

    // Destroys each handle that is not null, and waits for each destroy.
    void DestroyHandles(ResourceContext& resources, std::span<const GraphicsResource> handles);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_GPU_HPP
