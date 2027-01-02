#include "SphereGpu.hpp"
#include "CommandBuffer.hpp"
#include "CommandPool.hpp"
#include "CompiledGraph.hpp"
#include "Device.hpp"
#include "Fence.hpp"
#include "FrameCapture.hpp"
#include "FramePlan.hpp"
#include "GpuTimers.hpp"
#include "ImageDataFormats.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "Queue.hpp"
#include "ResourceContext.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiFlags.hpp"
#include "RhiHandle.hpp"
#include "RhiResourceFlags.hpp"
#include "RhiResult.hpp"
#include "RhiTypes.hpp"
#include "SphereConstants.hpp"
#include "SphereTypes.hpp"
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace continuum::sphere
{
    namespace
    {
        bool MapForLife(ResourceContext& resources, uint64_t byte_size, MappedBuffer& io_buffer);
    }

    bool WaitAndDestroy(ResourceContext& resources, GraphicsResource handle)
    {
        if (!handle)
        {
            return true;
        }

        rhi::OperationFuture reply = resources.DestroyResource(handle);
        return resources.Wait(reply, k_TimeoutNs) == rhi::FutureState::Complete;
    }

    bool CreateAndSupplyBufferBytes(ResourceContext& resources,
                                    loom::Graph& graph,
                                    loom::ResourceKey<loom::Buffer> key,
                                    std::span<const std::byte> initial_bytes,
                                    std::string_view name,
                                    GraphicsResource& out_handle)
    {
        const RhiBufferResourceData init{ initial_bytes, 0u };
        BufferCreateInfo info{};
        info.Domain = ResourceDomain::GPUOnly;
        info.Usage = BufferUsageBits::ComputeShaderUAV | BufferUsageBits::TransferSource;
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

    bool CreateAndSupplyHostWriteBufferBytes(ResourceContext& resources,
                                             loom::Graph& graph,
                                             loom::ResourceKey<loom::Buffer> key,
                                             std::span<const std::byte> initial_bytes,
                                             std::string_view name,
                                             MappedBuffer& out_buffer)
    {
        const RhiBufferResourceData init{ initial_bytes, 0u };
        BufferCreateInfo info{};
        info.Domain = ResourceDomain::CPUToGPU;
        info.Flags = ResourceCreationFlags::PersistentlyMapped;
        info.Usage = BufferUsageBits::ComputeShaderUAV | BufferUsageBits::TransferSource;
        info.Size = initial_bytes.size();
        info.Name = name;

        rhi::ResourceFuture<GraphicsResource> reply = resources.CreateBuffer(info, std::span{ &init, 1u });

        if (resources.Wait(reply, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            return false;
        }

        out_buffer.Handle = reply.Get();
        graph.Supply(key, std::move(reply));
        return MapForLife(resources, info.Size, out_buffer);
    }

    bool CreateAndSupplyEmptyBuffer(ResourceContext& resources,
                                    loom::Graph& graph,
                                    loom::ResourceKey<loom::Buffer> key,
                                    uint64_t byte_size,
                                    std::string_view name,
                                    GraphicsResource& out_handle)
    {
        BufferCreateInfo info{};
        info.Domain = ResourceDomain::GPUOnly;
        info.Usage = BufferUsageBits::ComputeShaderUAV | BufferUsageBits::TransferSource;
        info.Size = byte_size;
        info.Name = name;

        rhi::ResourceFuture<GraphicsResource> reply = resources.CreateBuffer(info, {});

        if (resources.Wait(reply, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            return false;
        }

        out_handle = reply.Get();
        graph.Supply(key, std::move(reply));
        return true;
    }

    void WriteUpload(const MappedBuffer& dst, std::span<const float> src) noexcept
    {
        std::memcpy(dst.Bytes, src.data(), src.size_bytes());
    }

    bool CreateAndSupplyUniformBuffer(ResourceContext& resources,
                                      loom::Graph& graph,
                                      loom::ResourceKey<loom::Buffer> key,
                                      const UniformsHost& initial,
                                      GraphicsResource& out_handle)
    {
        const std::span<const std::byte> bytes{ reinterpret_cast<const std::byte*>(&initial), sizeof(UniformsHost) };
        const RhiBufferResourceData init{ bytes, 0u };
        BufferCreateInfo info{};
        info.Domain = ResourceDomain::CPUToGPU;
        info.Usage = BufferUsageBits::ComputeShaderUBO;
        info.Size = sizeof(UniformsHost);
        info.Name = "Sphere.Params";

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
                              MappedBuffer& out_buffer)
    {
        BufferCreateInfo info{};
        info.Domain = ResourceDomain::GPUToCPU;
        info.Flags = ResourceCreationFlags::PersistentlyMapped;
        info.Usage = BufferUsageBits::TransferDestination;
        info.Size = byte_size;
        info.Name = name;

        rhi::ResourceFuture<GraphicsResource> reply = resources.CreateBuffer(info, {});

        if (resources.Wait(reply, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            return false;
        }

        out_buffer.Handle = reply.Get();
        return MapForLife(resources, byte_size, out_buffer);
    }

    bool BuildGpuTimeBook(const loom::Graph& graph, std::span<const GpuTimeGroup> groups, GpuTimeBook& out_book)
    {
        out_book.SlotOfHash.clear();
        out_book.Ms.fill(0.0);
        out_book.LastSubmission = 0u;
        out_book.BlocksSeen = 0;
        out_book.Submits = 0;

        const loom::CompiledGraph& compiled = graph.Compiled();
        const std::vector<loom::KeyRef> passKeys = compiled.PassKeys();

        for (const GpuTimeGroup& entry : groups)
        {
            const std::optional<std::span<const int32_t>> passes = compiled.TriggerSetOf(entry.Group.ToRef());

            if (!passes.has_value())
            {
                std::println(stderr, "PlanetContinuumSphere: no trigger set for '{}'", entry.Group.Name);
                return false;
            }

            for (const int32_t pass : *passes)
            {
                const uint64_t hash = rhi::HashGpuTimerName(passKeys[static_cast<size_t>(pass)].Name);
                out_book.SlotOfHash.insert_or_assign(hash, entry.Slot);
            }
        }

        return true;
    }

    bool TickGroup(loom::Graph& graph,
                   ResourceContext& resources,
                   loom::PassGroupKey group,
                   GpuTimeBook& book)
    {
        const std::optional<std::span<const int32_t>> triggerSet = graph.Compiled().TriggerSetOf(group.ToRef());
        const int32_t expectedRan = triggerSet.has_value() ? static_cast<int32_t>(triggerSet->size()) : 0;

        if (!graph.Trigger(group))
        {
            std::println(stderr, "PlanetContinuumSphere: Trigger('{}') failed", group.Name);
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
            {
                if (result.Ran != expectedRan)
                {
                    std::println(stderr, "PlanetContinuumSphere: '{}' ran {} of {} pass(es):\n{}",
                                 group.Name, result.Ran, expectedRan, graph.ExplainLastTick());
                    return false;
                }

                ++book.Submits;
                const std::optional<rhi::GpuTimingBlock> timings = graph.LatestTimings();

                // Count each collected block once; credit each scope to the slot of the pass that opened it
                if (timings.has_value() && timings->Submission > book.LastSubmission)
                {
                    book.LastSubmission = timings->Submission;
                    ++book.BlocksSeen;

                    for (const rhi::GpuTiming& timing : timings->Timings)
                    {
                        const auto found = book.SlotOfHash.find(timing.Hash);

                        if (timing.Depth == 0u && found != book.SlotOfHash.end())
                        {
                            book.Ms[static_cast<size_t>(found->second)] += timing.Nanoseconds * 1e-6;
                        }
                    }
                }

                return true;
            }
            case loom::TickStatus::NoFrameSlot:
                if (!graph.WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs)))
                {
                    std::println(stderr, "PlanetContinuumSphere: frame slot timeout");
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
                std::println(stderr, "PlanetContinuumSphere: Tick('{}') failed", group.Name);
                return false;
            }
        }

        std::println(stderr, "PlanetContinuumSphere: Tick('{}') timed out", group.Name);
        return false;
    }

    bool ReadbackFloats(ResourceContext& resources,
                        const loom::Graph& graph,
                        GraphicsResource src,
                        const MappedBuffer& staging,
                        std::span<float> dst)
    {
        return ReadbackBytes(resources, graph, src, staging, std::as_writable_bytes(dst));
    }

    bool ReadbackBytes(ResourceContext& resources,
                       const loom::Graph& graph,
                       GraphicsResource src,
                       const MappedBuffer& staging,
                       std::span<std::byte> dst)
    {
        const rhi::GpuWait last = graph.LastSubmit();
        const rhi::TransferWait afterGraph{ last.Semaphore, last.Value };
        const rhi::OperationFuture copyReply = resources.CopyBufferContents(src,
                                                                            staging.Handle,
                                                                            std::span{ &afterGraph, 1u });

        if (resources.Wait(copyReply, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            std::println(stderr, "PlanetContinuumSphere: readback copy failed");
            return false;
        }

        std::memcpy(dst.data(), staging.Bytes, dst.size_bytes());
        return true;
    }

    bool CaptureSheetPng(const rhi::Device& device,
                         capture::FrameCapture& frame_capture,
                         GraphicsResource sheet_image,
                         uint32_t width,
                         uint32_t height,
                         const std::string& name)
    {
        if (!sheet_image)
        {
            return false;
        }

        rhi::CommandPool pool
        {
            device.Handle(),
            rhi::CommandPool::Type::Compute,
            device.GetQueueFamilyIndices().Graphics,
        };

        if (!pool.AllocateCommandBuffers(1u).IsSuccess())
        {
            return false;
        }

        rhi::CommandBuffer cmd{ pool.GetCommandBuffer(0u) };

        if (!cmd.Begin().IsSuccess())
        {
            return false;
        }

        const capture::CaptureSource source
        {
            .Image = rhi::ImageHandle{ sheet_image.VkHandle },
            .Width = width,
            .Height = height,
            .Format = ImageFormat{ ImageComponentFormats::RGBA8, ImageDataType::UNorm },
            .Encoding = capture::CaptureEncoding::sRGB,
            .CurrentLayout = rhi::ImageLayout::General,
            .SrcStages = rhi::PipelineStage::ComputeShader,
            .SrcAccess = rhi::Access::ShaderStorageWrite,
            .LinearScale = 1.0f,
            .FinalLayout = rhi::ImageLayout::General,
            .DstStages = rhi::PipelineStage::AllCommands,
            .DstAccess = rhi::Access::MemoryRead | rhi::Access::MemoryWrite,
            .Aspect = rhi::ImageAspect::Color,
            .OffsetX = 0,
            .OffsetY = 0,
            .Downsample = 1u,
        };

        if (!frame_capture.RecordCopy(cmd, 0u, source, name) || !cmd.End().IsSuccess())
        {
            return false;
        }

        const rhi::CommandBufferHandle handle = cmd.Handle();
        rhi::Fence fence{ device.Handle() };
        const rhi::Result submitted = rhi::QueueSubmit(
            device.GetGeneralQueue(),
            rhi::SubmitInfo{ {}, std::span{ &handle, 1u }, {} },
            fence.Handle());

        if (!submitted.IsSuccess() || !fence.Wait())
        {
            return false;
        }

        frame_capture.Collect(0u);
        return true;
    }

    bool WriteBinaryFloats(const std::filesystem::path& path, std::span<const float> values)
    {
        std::ofstream out(path, std::ios::binary);

        if (!out)
        {
            return false;
        }

        out.write(reinterpret_cast<const char*>(values.data()),
                  static_cast<std::streamsize>(values.size() * sizeof(float)));
        return out.good();
    }

    bool DumpSolveState(ResourceContext& resources,
                        const loom::Graph& graph,
                        const SimBuffers& bufs,
                        const SphereMeshData& mesh,
                        const UniformsHost& uniforms,
                        const std::filesystem::path& out_dir,
                        float drive_alpha,
                        int32_t pt_iters,
                        double rel_resid)
    {
        const std::filesystem::path dir = out_dir / "solve_dump";
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);

        if (ec)
        {
            return false;
        }

        const size_t cells = static_cast<size_t>(mesh.CellCount);
        std::vector<float> cellScratch(cells, 0.0f);
        std::vector<float> vecScratch(cells * 4u, 0.0f);
        MappedBuffer vecReadback{};

        if (!CreateReadbackBuffer(resources, sizeof(float) * 4u * cells, "Sphere.DumpVecReadback", vecReadback))
        {
            return false;
        }

        const auto writeCells = [&](GraphicsResource src, const char* name)
        {
            return ReadbackFloats(resources, graph, src, bufs.CellReadback, cellScratch)
                && WriteBinaryFloats(dir / name, cellScratch);
        };

        bool ok = writeCells(bufs.Thickness, "thickness.f32")
            && writeCells(bufs.Edot, "edot.f32")
            && writeCells(bufs.Trait, "trait.f32")
            && writeCells(bufs.Damage, "damage.f32")
            && writeCells(bufs.CrustHeat, "crust_heat.f32")
            && writeCells(bufs.Mafic, "mafic.f32")
            && ReadbackFloats(resources, graph, bufs.Vel, vecReadback, vecScratch)
            && WriteBinaryFloats(dir / "vel_pt.f32", vecScratch)
            && ReadbackFloats(resources, graph, bufs.Drive, vecReadback, vecScratch)
            && WriteBinaryFloats(dir / "drive.f32", vecScratch);

        if (!WaitAndDestroy(resources, vecReadback.Handle))
        {
            std::println(stderr, "PlanetContinuumSphere: dump readback buffer was not destroyed");
        }

        ok = ok
            && WriteBinaryFloats(dir / "cell_pos.f32", mesh.CellPos)
            && WriteBinaryFloats(dir / "edge_normal_len.f32", mesh.EdgeNormalLen)
            && WriteBinaryFloats(dir / "edge_mid_dist.f32", mesh.EdgeMidDist);

        std::ofstream edgesOut(dir / "cell_edges.u32", std::ios::binary);
        edgesOut.write(reinterpret_cast<const char*>(mesh.CellEdges.data()),
                       static_cast<std::streamsize>(mesh.CellEdges.size() * sizeof(uint32_t)));
        std::ofstream edgeCellsOut(dir / "edge_cells.u32", std::ios::binary);
        edgeCellsOut.write(reinterpret_cast<const char*>(mesh.EdgeCells.data()),
                           static_cast<std::streamsize>(mesh.EdgeCells.size() * sizeof(uint32_t)));

        std::ofstream meta(dir / "meta.json");
        meta << "{\n";
        meta << std::format("  \"order\": {},\n  \"cells\": {},\n  \"edges\": {},\n  \"dx_km\": {},\n",
                            mesh.Order, mesh.CellCount, mesh.EdgeCount, mesh.DxKm);
        meta << std::format("  \"lc_km\": {},\n  \"lmin_km\": {},\n  \"kg_over_a0\": {},\n  \"t0_km\": {},\n",
                            uniforms.LcKm, uniforms.LminKm, uniforms.KgOverA0, uniforms.T0Km);
        meta << std::format("  \"eps_km\": {},\n  \"rupture_km\": {},\n  \"edot_y\": {},\n  \"a_floor\": {},\n",
                            uniforms.EpsKm, uniforms.RuptureKm, uniforms.EdotYPerMy, uniforms.AFloor);
        meta << std::format("  \"damage_w\": {},\n  \"damage_max\": {},\n",
                            uniforms.DamageW, uniforms.DamageMaxFactor);
        meta << std::format("  \"trait_log2_span\": {},\n  \"drive_alpha\": {},\n  \"pt_iters\": {},\n  \"pt_rel_resid\": {}\n",
                            uniforms.TraitLog2Span, drive_alpha, pt_iters, rel_resid);
        meta << "}\n";
        return ok && edgesOut.good() && edgeCellsOut.good() && meta.good();
    }

    namespace
    {
        bool MapForLife(ResourceContext& resources, uint64_t byte_size, MappedBuffer& io_buffer)
        {
            const rhi::ResourceFuture<void*> reply = resources.MapBuffer(io_buffer.Handle, byte_size, 0u);

            if (resources.Wait(reply, k_TimeoutNs) != rhi::FutureState::Complete)
            {
                std::println(stderr, "PlanetContinuumSphere: host buffer map failed");
                return false;
            }

            io_buffer.Bytes = static_cast<std::byte*>(reply.Get());
            return true;
        }
    }
}
