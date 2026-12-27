#pragma once
#ifndef DIAMOND_DOGS_LOOM_WEBGPU_CANVAS_FRAME_TARGET_HPP
#define DIAMOND_DOGS_LOOM_WEBGPU_CANVAS_FRAME_TARGET_HPP
#include "FrameTarget.hpp"
#include "ResourceFlags.hpp"
#include "TargetExtents.hpp"
#include <webgpu/webgpu_cpp.h>
#include <optional>
#include <string>
#include <string_view>

namespace loom
{

    // A canvas as a frame target. Its extent is the canvas's CSS size times devicePixelRatio, and TryAcquire configures
    // the surface again when that changes. The page must give the canvas a CSS size: without one, the drawing size sets
    // the CSS size, and the canvas grows every frame.
    class CanvasFrameTarget final : public FrameTarget
    {
    public:
        // The surface and its format come from bootstrap::WebGpuDeviceStage. `canvas_selector` is the same CSS selector.
        CanvasFrameTarget(const wgpu::Device& device, const wgpu::Surface& surface, wgpu::TextureFormat surface_format,
                          std::string_view canvas_selector);

        [[nodiscard]] Extent2D CurrentExtent() const override;
        [[nodiscard]] bool ResizeFinished() const override;
        // No format for a surface format that Loom does not know: Realize then refuses the graph
        [[nodiscard]] lodestone::TextureFormat Format() const override;
        [[nodiscard]] std::optional<AcquiredTarget> TryAcquire() override;
        void Present() override;
        void Release() override;

    private:
        void configure(Extent2D extent);

        wgpu::Device device;
        wgpu::Surface surface;
        wgpu::TextureFormat surfaceFormat;
        std::string canvasSelector;
        Extent2D configured;
        int32_t maxDimension{ 0 };
    };

}

#endif // !DIAMOND_DOGS_LOOM_WEBGPU_CANVAS_FRAME_TARGET_HPP
