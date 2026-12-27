#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_GPU_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_GPU_HPP

#include "SphereConstants.hpp"
#include "SphereTypes.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>

class ResourceContext;

namespace capture
{
    class FrameCapture;
}

namespace loom
{
    class Graph;
}

namespace rhi
{
    class Device;
}

namespace continuum::sphere
{
    bool WaitAndDestroy(ResourceContext& resources, GraphicsResource handle);
    bool CreateAndSupplyBufferBytes(ResourceContext& resources,
                                    loom::Graph& graph,
                                    loom::ResourceKey<loom::Buffer> key,
                                    std::span<const std::byte> initial_bytes,
                                    std::string_view name,
                                    GraphicsResource& out_handle);
    bool CreateAndSupplyHostWriteBufferBytes(ResourceContext& resources,
                                             loom::Graph& graph,
                                             loom::ResourceKey<loom::Buffer> key,
                                             std::span<const std::byte> initial_bytes,
                                             std::string_view name,
                                             GraphicsResource& out_handle);
    // Without initial data: the first pass writes it
    bool CreateAndSupplyEmptyBuffer(ResourceContext& resources,
                                    loom::Graph& graph,
                                    loom::ResourceKey<loom::Buffer> key,
                                    uint64_t byte_size,
                                    std::string_view name,
                                    GraphicsResource& out_handle);
    bool UploadHostFloats(ResourceContext& resources,
                          GraphicsResource dst,
                          std::span<const float> src);
    bool CreateAndSupplyUniformBuffer(ResourceContext& resources,
                                      loom::Graph& graph,
                                      loom::ResourceKey<loom::Buffer> key,
                                      const UniformsHost& initial,
                                      GraphicsResource& out_handle);
    bool CreateReadbackBuffer(ResourceContext& resources,
                              uint64_t byte_size,
                              std::string_view name,
                              GraphicsResource& out_handle);
    // GPU time per runner category. Loom's LatestTimings() is the latest *collected* frame, which is an earlier
    // group's frame, so each block is credited by the passes it holds (timer hash = pass key name), once per submission.
    enum class GpuTimeSlot : int32_t
    {
        Prep = 0,
        Solve = 1,
        Vel = 2,
        Transport = 3,
        Markers = 4,
        Render = 5,
        Count = 6,
    };

    struct GpuTimeBook
    {
        std::unordered_map<uint64_t, GpuTimeSlot> SlotOfHash;
        std::array<double, static_cast<size_t>(GpuTimeSlot::Count)> Ms;
        uint64_t LastSubmission;
        int64_t BlocksSeen;
        int64_t Submits;
    };

    struct GpuTimeGroup
    {
        loom::PassGroupKey Group;
        GpuTimeSlot Slot;
    };

    // Maps every pass of each group to its slot. False when a group names no trigger set.
    bool BuildGpuTimeBook(const loom::Graph& graph, std::span<const GpuTimeGroup> groups, GpuTimeBook& out_book);

    // Fires `group`, ticks until it is submitted, and credits any newly collected timer block to `book`.
    bool TickGroup(loom::Graph& graph,
                   ResourceContext& resources,
                   loom::PassGroupKey group,
                   GpuTimeBook& book);
    bool ReadbackBytes(ResourceContext& resources,
                       const loom::Graph& graph,
                       GraphicsResource src,
                       GraphicsResource staging,
                       std::span<std::byte> dst);
    bool ReadbackFloats(ResourceContext& resources,
                        const loom::Graph& graph,
                        GraphicsResource src,
                        GraphicsResource staging,
                        std::span<float> dst);
    bool CaptureSheetPng(const rhi::Device& device,
                         capture::FrameCapture& frame_capture,
                         GraphicsResource sheet_image,
                         uint32_t width,
                         uint32_t height,
                         const std::string& name);
    bool WriteBinaryFloats(const std::filesystem::path& path, std::span<const float> values);
    bool DumpSolveState(ResourceContext& resources,
                        const loom::Graph& graph,
                        const SimBuffers& bufs,
                        const SphereMeshData& mesh,
                        const UniformsHost& uniforms,
                        const std::filesystem::path& out_dir,
                        float drive_alpha,
                        int32_t pt_iters,
                        double rel_resid);
}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_GPU_HPP
