#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_EROSION_GPU_HPP
#define DIAMOND_DOGS_PLANET_GEN_EROSION_GPU_HPP
#include "LoomKeys.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiResourceFlags.hpp"
#include <cstddef>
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

    // Compiles and realizes builder, logging Loom diagnostics under label on failure.
    [[nodiscard]] std::unique_ptr<loom::Graph> CompileAndRealize(HeadlessBoot& boot,
                                                                 loom::GraphBuilder& builder,
                                                                 std::string_view label);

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

    // Persistently mapped host-visible buffer.
    struct MappedBuffer
    {
        GraphicsResource Handle;
        std::byte* Bytes{ nullptr };
        size_t ByteSize{ 0u };

        template <typename T>
        [[nodiscard]] std::span<const T> As() const noexcept
        {
            return std::span{ reinterpret_cast<const T*>(Bytes), ByteSize / sizeof(T) };
        }
    };

    // Host-written, shader-read mapped buffer; write only when no in-flight submit reads it.
    [[nodiscard]] bool CreateAndSupplyMappedBuffer(ResourceContext& resources,
                                                   loom::Graph& graph,
                                                   loom::ResourceKey<loom::Buffer> key,
                                                   std::span<const std::byte> initial_bytes,
                                                   std::string_view name,
                                                   MappedBuffer& out_buffer);

    void WriteMapped(const MappedBuffer& dst, std::span<const std::byte> src);

    // Allocates a cached host-memory readback buffer for direct CPU reads.
    [[nodiscard]] bool CreateMappedReadback(ResourceContext& resources, size_t byte_size, std::string_view name, MappedBuffer& out_buffer);

    // Enqueues an async copy from src into dst after graph's last submit.
    [[nodiscard]] rhi::OperationFuture StartReadback(ResourceContext& resources,
                                                     const loom::Graph& graph,
                                                     GraphicsResource src,
                                                     const MappedBuffer& dst);

    // Triggers group_key and ticks until submitted; returns false if any pass in the group was skipped.
    [[nodiscard]] bool TickPassGroup(loom::Graph& graph,
                                     ResourceContext& resources,
                                     loom::PassGroupKey group_key);

    [[nodiscard]] bool ReadbackBytes(ResourceContext& resources,
                                     const loom::Graph& graph,
                                     GraphicsResource src,
                                     GraphicsResource staging,
                                     std::span<std::byte> dst);

    // Destroys all non-null handles and blocks until completion.
    void DestroyHandles(ResourceContext& resources, std::span<const GraphicsResource> handles);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_GPU_HPP
