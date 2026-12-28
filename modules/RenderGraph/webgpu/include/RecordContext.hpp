#pragma once
#ifndef DIAMOND_DOGS_LOOM_WEBGPU_RECORD_CONTEXT_HPP
#define DIAMOND_DOGS_LOOM_WEBGPU_RECORD_CONTEXT_HPP
#include "FrameTarget.hpp"
#include "LoomKeys.hpp"
#include "ResourceTypes.hpp"
#include "TargetExtents.hpp"
#include <webgpu/webgpu_cpp.h>
#include <cstdint>
#include <optional>

// What a Record pass's callback receives, with the names of loom_vulkan's class. It returns the objects of the keys that
// the pass declared in Uses statements. Any other key returns a null resource, because Loom ordered nothing for it.
//
// A pass that declared a ColorTarget or DepthTarget use records into RenderPass(). Loom began it on those targets (Read and
// ReadWrite load the contents; Write clears to 0, because WebGPU has no "don't care" load), set the viewport and scissor
// to RenderExtent(), and ends it after the callback. Any other pass records into CommandEncoder(), and the callback ends
// each pass that it begins there. WebGPU locks the encoder while a pass is open, so the callback gets one of the two.
namespace loom
{
    struct GraphImpl;

    class RecordContext
    {
    public:
        RecordContext(const GraphImpl& graph, const wgpu::CommandEncoder& command_encoder,
                      const wgpu::RenderPassEncoder& render_pass, int32_t pass, Extent2D render_extent) noexcept;

        // Null when the pass declared a target
        [[nodiscard]] const wgpu::CommandEncoder& CommandEncoder() const noexcept;
        // Null when the pass declared no target
        [[nodiscard]] const wgpu::RenderPassEncoder& RenderPass() const noexcept;
        [[nodiscard]] GraphicsResource BufferOf(ResourceKey<Buffer> resource) const noexcept;
        [[nodiscard]] GraphicsResource ImageOf(ResourceKey<Image> resource) const noexcept;
        // The facts of the object that ImageOf returns (format, extent, mips, layers, usage). An empty description
        // (Type Invalid) when ImageOf returns a null resource
        [[nodiscard]] ResourceDescription ImageInfoOf(ResourceKey<Image> resource) const noexcept;
        // The acquired image of a frame target that the pass declared, or nothing
        [[nodiscard]] std::optional<AcquiredTarget> TargetOf(FrameTargetKey target) const noexcept;
        // The extent that RenderPass() draws into; empty when the pass declared no target
        [[nodiscard]] Extent2D RenderExtent() const noexcept;

    private:
        const GraphImpl& graph;
        const wgpu::CommandEncoder& commandEncoder;
        const wgpu::RenderPassEncoder& renderPass;
        int32_t pass;
        Extent2D renderExtent;
    };

}

#endif // !DIAMOND_DOGS_LOOM_WEBGPU_RECORD_CONTEXT_HPP
