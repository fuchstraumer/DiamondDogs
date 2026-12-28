#include "ErosionGpu.hpp"
#include "ErosionTypes.hpp"
#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "Device.hpp"
#include "DeviceFilter.hpp"
#include "FramePlan.hpp"
#include "GraphBuilder.hpp"
#include "HeadlessBoot.hpp"
#include "LoadedBundle.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "ResourceContext.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiResourceFlags.hpp"
#include "RhiSystem.hpp"
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <thread>
#include <utility>

namespace
{
    constexpr int32_t k_FrameSlots = 2;

    void PrintDiagnostics(const loom::CollectingSink& sink);
    // Creates a buffer with the PersistentlyMapped flag. out_buffer.Bytes stays null when that fails.
    [[nodiscard]] rhi::ResourceFuture<GraphicsResource> CreateMapped(ResourceContext& resources,
                                                                     const BufferCreateInfo& info,
                                                                     planet::erosion::MappedBuffer& out_buffer);
}

namespace planet::erosion
{
    std::unique_ptr<loom::Graph> CompileAndRealize(HeadlessBoot& boot,
                                                   loom::GraphBuilder& builder,
                                                   std::string_view label)
    {
        loom::CollectingSink sink{};
        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        const bootstrap::DeviceFilter filter = boot.Device.Filter();
        const loom::CompileInputs compileInputs
        {
            .Bundle = boot.Content.Bundles().front().Bundle,
            .Supports = filter.Supports,
            .SupportsUser = filter.User,
            .ShaderLimits = loom::ShaderLimitsOf(device),
            .Limits = loom::LayoutLimitsOf(device),
        };

        std::optional<loom::CompiledGraph> compiled = loom::Compile(builder, compileInputs, sink);

        if (!compiled.has_value())
        {
            std::cerr << std::format("PlanetErosionPatch: {} loom::Compile failed\n", label);
            PrintDiagnostics(sink);
            return nullptr;
        }

        ResourceContext& resources = boot.Gpu.Resources();
        const loom::RealizeInputs realizeInputs
        {
            .Resources = resources,
            .Device = device,
            .FrameSlots = k_FrameSlots,
            .Timestamps = loom::PassTimestamps::Off,
            .Aliasing = loom::MemoryAliasing::On,
            .Sink = sink,
            .FrameTargets = {},
            .TargetSettleSeconds = 0.0,
            .Debug = loom::LoomDebugModes{},
        };

        loom::RealizeResult realized = loom::Graph::Realize(std::move(*compiled), realizeInputs);

        if (!realized.has_value())
        {
            std::cerr << std::format("PlanetErosionPatch: {} loom::Graph::Realize failed\n", label);
            PrintDiagnostics(sink);
            return nullptr;
        }

        return std::move(*realized);
    }

    bool WaitGraphReady(loom::Graph& graph, ResourceContext& resources)
    {
        const auto readyDeadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);

        while (!graph.Ready() && std::chrono::steady_clock::now() < readyDeadline)
        {
            const ConsumerTimelineValue pending{ graph.Timeline(), graph.PendingValue() };
            resources.Tick(std::span{ &pending, 1u });
            (void)graph.Tick(std::chrono::duration<double>{ 1.0 / 60.0 });
            std::this_thread::yield();
        }

        if (!graph.Ready())
        {
            std::cerr << "PlanetErosionPatch: graph did not become ready\n";
            return false;
        }

        return true;
    }

    bool CreateAndSupplyBufferBytes(ResourceContext& resources,
                                    loom::Graph& graph,
                                    loom::ResourceKey<loom::Buffer> key,
                                    std::span<const std::byte> initial_bytes,
                                    BufferUsageBits usage,
                                    ResourceDomain domain,
                                    std::string_view name,
                                    GraphicsResource& out_handle)
    {
        const RhiBufferResourceData init{ initial_bytes, 0u };
        BufferCreateInfo info{};
        info.Domain = domain;
        info.Usage = usage;
        info.Size = initial_bytes.size();
        info.Name = name;

        rhi::ResourceFuture<GraphicsResource> reply = resources.CreateBuffer(info, std::span{ &init, 1u });

        if (resources.Wait(reply, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            return false;
        }

        out_handle = reply.Get();
        graph.Supply(key, std::move(reply));
        return true;
    }

    bool CreateReadbackBuffer(ResourceContext& resources,
                              uint64_t byte_size,
                              std::string_view name,
                              GraphicsResource& out_handle)
    {
        BufferCreateInfo info{};
        info.Domain = ResourceDomain::GPUToCPU;
        info.Usage = BufferUsageBits::TransferDestination;
        info.Size = byte_size;
        info.Name = name;

        rhi::ResourceFuture<GraphicsResource> reply = resources.CreateBuffer(info, {});

        if (resources.Wait(reply, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            return false;
        }

        out_handle = reply.Get();
        return true;
    }

    bool CreateAndSupplyMappedBuffer(ResourceContext& resources,
                                     loom::Graph& graph,
                                     loom::ResourceKey<loom::Buffer> key,
                                     std::span<const std::byte> initial_bytes,
                                     std::string_view name,
                                     MappedBuffer& out_buffer)
    {
        const BufferCreateInfo info
        {
            .Domain = ResourceDomain::CPUToGPU,
            .Flags = ResourceCreationFlags::PersistentlyMapped,
            .Usage = k_GpuUav,
            .Size = initial_bytes.size(),
            .Name = name,
        };
        rhi::ResourceFuture<GraphicsResource> reply = CreateMapped(resources, info, out_buffer);

        if (out_buffer.Bytes == nullptr)
        {
            return false;
        }

        std::memcpy(out_buffer.Bytes, initial_bytes.data(), initial_bytes.size());
        graph.Supply(key, std::move(reply));
        return true;
    }

    void WriteMapped(const MappedBuffer& dst, std::span<const std::byte> src)
    {
        std::memcpy(dst.Bytes, src.data(), src.size_bytes());
    }

    bool CreateMappedReadback(ResourceContext& resources, size_t byte_size, std::string_view name, MappedBuffer& out_buffer)
    {
        // HostWritesRandom gives cached memory. Without it, a buffer that stays mapped is for writes, and slow to read.
        const BufferCreateInfo info
        {
            .Domain = ResourceDomain::GPUToCPU,
            .Flags = ResourceCreationFlags::PersistentlyMapped | ResourceCreationFlags::HostWritesRandom,
            .Usage = BufferUsageBits::TransferDestination,
            .Size = byte_size,
            .Name = name,
        };
        (void)CreateMapped(resources, info, out_buffer);
        return out_buffer.Bytes != nullptr;
    }

    rhi::OperationFuture StartReadback(ResourceContext& resources,
                                       const loom::Graph& graph,
                                       GraphicsResource src,
                                       const MappedBuffer& dst)
    {
        const rhi::GpuWait last = graph.LastSubmit();
        const rhi::TransferWait afterGraph{ last.Semaphore, last.Value };
        const BufferCopyRegion region{ .SourceOffset = 0u, .DestinationOffset = 0u, .Size = dst.ByteSize };
        return resources.CopyBufferRegions(src, dst.Handle, std::span{ &region, 1u }, std::span{ &afterGraph, 1u });
    }

    bool TickPassGroup(loom::Graph& graph,
                       ResourceContext& resources,
                       loom::PassGroupKey group_key)
    {
        const std::optional<std::span<const int32_t>> triggerSet = graph.Compiled().TriggerSetOf(group_key.ToRef());
        const int32_t expectedRan = triggerSet.has_value() ? static_cast<int32_t>(triggerSet->size()) : 0;

        if (!graph.Trigger(group_key))
        {
            std::cerr << "PlanetErosionPatch: Trigger(group) failed\n";
            return false;
        }

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);

        while (std::chrono::steady_clock::now() < deadline)
        {
            const ConsumerTimelineValue pending{ graph.Timeline(), graph.PendingValue() };
            resources.Tick(std::span{ &pending, 1u });

            const loom::TickResult result = graph.Tick(std::chrono::duration<double>{ 1.0 / 60.0 });

            switch (result.Status)
            {
            case loom::TickStatus::Submitted:
                if (result.Ran != expectedRan)
                {
                    std::cerr << std::format("PlanetErosionPatch: expected {} passes, ran {}\n{}\n",
                                             expectedRan,
                                             result.Ran,
                                             graph.ExplainLastTick());
                    return false;
                }

                return true;
            case loom::TickStatus::NoFrameSlot:
                if (!graph.WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs)))
                {
                    std::cerr << "PlanetErosionPatch: frame slot timeout\n";
                    return false;
                }

                break;
            case loom::TickStatus::NothingToRun:
                std::this_thread::yield();
                break;
            case loom::TickStatus::Invalid:
                [[fallthrough]];
            case loom::TickStatus::TargetNotReady:
                [[fallthrough]];
            case loom::TickStatus::Failed:
                std::cerr << "PlanetErosionPatch: Tick failed\n";
                return false;
            }
        }

        std::cerr << "PlanetErosionPatch: Tick timed out\n";
        return false;
    }

    bool ReadbackBytes(ResourceContext& resources,
                       const loom::Graph& graph,
                       GraphicsResource src,
                       GraphicsResource staging,
                       std::span<std::byte> dst)
    {
        const rhi::GpuWait last = graph.LastSubmit();
        const rhi::TransferWait afterGraph{ last.Semaphore, last.Value };
        rhi::OperationFuture copyReply = resources.CopyBufferContents(src, staging, std::span{ &afterGraph, 1u });
        rhi::ResourceFuture<void*> mapReply = resources.MapBuffer(staging, dst.size_bytes(), 0u);

        if (resources.Wait(copyReply, k_TimeoutNs) != rhi::FutureState::Complete ||
            resources.Wait(mapReply, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            return false;
        }

        std::memcpy(dst.data(), mapReply.Get(), dst.size_bytes());
        rhi::OperationFuture unmapReply = resources.UnmapBuffer(staging, dst.size_bytes(), 0u);
        return resources.Wait(unmapReply, k_TimeoutNs) == rhi::FutureState::Complete;
    }

    void DestroyHandles(ResourceContext& resources, std::span<const GraphicsResource> handles)
    {
        for (const GraphicsResource h : handles)
        {
            if (h)
            {
                rhi::OperationFuture reply = resources.DestroyResource(h);
                (void)resources.Wait(reply, k_TimeoutNs);
            }
        }
    }
}

namespace
{
    rhi::ResourceFuture<GraphicsResource> CreateMapped(ResourceContext& resources,
                                                       const BufferCreateInfo& info,
                                                       planet::erosion::MappedBuffer& out_buffer)
    {
        rhi::ResourceFuture<GraphicsResource> reply = resources.CreateBuffer(info, {});

        if (resources.Wait(reply, planet::erosion::k_TimeoutNs) == rhi::FutureState::Complete)
        {
            out_buffer.Handle = reply.Get();
            rhi::ResourceFuture<void*> mapReply = resources.MapBuffer(out_buffer.Handle, info.Size, 0u);

            if (resources.Wait(mapReply, planet::erosion::k_TimeoutNs) == rhi::FutureState::Complete)
            {
                out_buffer.Bytes = static_cast<std::byte*>(mapReply.Get());
                out_buffer.ByteSize = info.Size;
            }
        }

        return reply;
    }

    void PrintDiagnostics(const loom::CollectingSink& sink)
    {
        for (const loom::Diagnostic& diagnostic : sink.Diagnostics())
        {
            std::cerr << std::format("  {} {}: {} (pass '{}', resource '{}')\n",
                                     loom::ToString(diagnostic.Code),
                                     loom::ToString(diagnostic.Severity),
                                     loom::SummaryOf(diagnostic.Code),
                                     diagnostic.Pass.Name,
                                     diagnostic.Resource.Name);
        }
    }
}
