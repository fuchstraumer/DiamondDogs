#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_GPU_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_GPU_HPP

#include "SphereConstants.hpp"
#include "SphereTypes.hpp"
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>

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
    bool TickGroup(loom::Graph& graph,
                   ResourceContext& resources,
                   loom::PassGroupKey group,
                   double& out_gpu_ms);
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
