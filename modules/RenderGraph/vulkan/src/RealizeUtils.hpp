#pragma once
#ifndef DIAMOND_DOGS_LOOM_VULKAN_REALIZE_UTILS_HPP
#define DIAMOND_DOGS_LOOM_VULKAN_REALIZE_UTILS_HPP
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include <cstdint>
#include <string>
#include <string_view>

namespace rhi
{
    class Device;
    class ShaderBinaryCache;
}

// The steps of Realize.cpp, one row, pass or pipeline at a time.
namespace loom
{

struct BindingSlot;
struct BoundPass;
struct CompiledData;
struct CompiledPipeline;
struct GraphImpl;
struct ImageExtent;
struct PipelineJob;
struct PipelineRuntime;
enum class RealizeError : uint8_t;

// A Handle or Pointer slot is a value in a buffer, so it has no descriptor
[[nodiscard]] bool HasDescriptor(const BindingSlot& slot);

[[nodiscard]] bool SlotIsSupported(const BindingSlot& slot);

// An image at `extent`: Size's extent, or for an OfTarget image the one its target's allocation gives
[[nodiscard]] ImageCreateInfo ImageInfoOf(const GraphImpl& graph, int32_t row, std::string_view name,
                                          const ImageExtent& extent);

[[nodiscard]] rhi::ResourceFuture<GraphicsResource> CreateImage(GraphImpl& graph,
                                                                int32_t row,
                                                                std::string_view name,
                                                                const ImageExtent& extent);

[[nodiscard]] bool IsTargetSized(const CompiledData& data, int32_t row);

// The name of a copy: the key, and #n for a history ring's other copies
[[nodiscard]] std::string CopyName(const CompiledData& data, int32_t row, int32_t copy);

// The resources this backend can create: buffers, images (an OfTarget image when its target first reports
// an extent), samplers. A declared cube waits for a request (an imported cube is fine); a format with no
// ImageFormat cannot be created.
[[nodiscard]] RealizeError CheckResource(const CompiledData& data, int32_t row);

// The ring phases a pass's sets cycle through: the least common multiple of the copy counts of the rows it
// binds.
[[nodiscard]] int32_t PhasesOf(const CompiledData& data, const BoundPass& bound);

// The layouts of one pipeline, made now, and its job for the compile thread
[[nodiscard]] RealizeError CreatePipeline(GraphImpl& graph,
                                          int32_t pipeline_index,
                                          const CompiledPipeline& compiled,
                                          PipelineRuntime& pipeline);

// The compile thread's work for one pipeline. It writes only pipeline.Program and the job's failure fields.
[[nodiscard]] bool MakeShaderObjects(const rhi::Device& device,
                                     rhi::ShaderBinaryCache* cache,
                                     const CompiledPipeline& compiled,
                                     PipelineJob& job,
                                     PipelineRuntime& pipeline);

// A buffer row's create info: every GPU use, and the copies its CpuAccess needs
[[nodiscard]] BufferCreateInfo RowBufferInfo(const GraphImpl& graph, int32_t row);

// A placed buffer's create info. The poison fill is a transfer write, so a poisoned layout adds that usage;
// the requirement query and the create must use the same info.
[[nodiscard]] BufferCreateInfo PlacedBufferInfo(const GraphImpl& graph, int32_t row);

// Asks the device what each candidate needs, with the create info its row is made from, packs them, and asks
// for the heaps. The requirement queries run here, on the calling thread; the heaps come later, as futures.
void PlanAliasing(GraphImpl& graph, bool poison);

// Each host-written row's objects, one per frame slot, in persistently mapped memory. PollRows asks for the
// mapping.
void CreateHostCopies(GraphImpl& graph);

// The copies of each history ring after its first, made like the first (same create info, a numbered name).
void CreateHistoryCopies(GraphImpl& graph);

// LoomFrame's uniform buffer, when a pass reads it
void CreateLoomFrameBuffer(GraphImpl& graph);

}

#endif // !DIAMOND_DOGS_LOOM_VULKAN_REALIZE_UTILS_HPP
