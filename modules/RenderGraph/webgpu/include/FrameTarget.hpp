#pragma once
#ifndef DIAMOND_DOGS_LOOM_WEBGPU_FRAME_TARGET_HPP
#define DIAMOND_DOGS_LOOM_WEBGPU_FRAME_TARGET_HPP
#include "LoomKeys.hpp"
#include "ResourceFlags.hpp"
#include "ResourceTypes.hpp"
#include "RhiFlags.hpp"
#include "TargetExtents.hpp"
#include <webgpu/webgpu_cpp.h>
#include <cstdint>
#include <optional>

// A frame target: what Loom draws the frame into and hands back. A canvas and an offscreen image implement it. Loom
// holds a reference; it never owns the target. No call blocks. It has the names of loom_vulkan's class, without the
// calls that only a swapchain needs (semaphores, a final layout, a wait for presents).
namespace loom
{

    // One acquired image. A canvas's texture is valid only until the browser's frame ends.
    struct AcquiredTarget
    {
        wgpu::Texture Texture;
        wgpu::TextureView View;
        Extent2D Extent;
    };

    class FrameTarget
    {
    public:
        virtual ~FrameTarget() = default;

        // The extent the target has now. Loom feeds it to the settle rule each Tick, before it decides.
        [[nodiscard]] virtual Extent2D CurrentExtent() const = 0;

        // An optional hint: the user finished a resize, so the allocation may follow at once.
        [[nodiscard]] virtual bool ResizeFinished() const = 0;

        // The format of every image that TryAcquire returns. It must not change while a graph uses the target, because
        // Realize bakes it into the render pipelines.
        [[nodiscard]] virtual lodestone::TextureFormat Format() const = 0;

        // An image to draw into, at CurrentExtent, or nothing this Tick (a hidden canvas).
        [[nodiscard]] virtual std::optional<AcquiredTarget> TryAcquire() = 0;

        // Hands the acquired image back, after Loom's submit. A canvas shows it when control returns to the browser.
        virtual void Present() = 0;

        // Gives back an acquired image that this Tick did not use.
        virtual void Release() = 0;
    };

    // Which object implements each imported FrameTargetKey (RealizeInputs::FrameTargets)
    struct FrameTargetBinding
    {
        FrameTargetKey Key;
        FrameTarget& Target;
    };

    // An offscreen frame target over one image that the caller created, for headless runs and tests.
    class OffscreenFrameTarget final : public FrameTarget
    {
    public:
        // `final_layout` is accepted for parity with loom_vulkan: WebGPU has no image layouts.
        OffscreenFrameTarget(GraphicsResource image, lodestone::TextureFormat format, Extent2D extent,
                             rhi::ImageLayout final_layout) noexcept;

        [[nodiscard]] Extent2D CurrentExtent() const override;
        [[nodiscard]] bool ResizeFinished() const override;
        [[nodiscard]] lodestone::TextureFormat Format() const override;
        [[nodiscard]] std::optional<AcquiredTarget> TryAcquire() override;
        void Present() override;
        void Release() override;

        // The count of Present calls: the frames that were handed back
        [[nodiscard]] uint32_t PresentCount() const noexcept;

    private:
        GraphicsResource image;
        lodestone::TextureFormat format;
        Extent2D extent;
        uint32_t presentCount{ 0u };
    };

}

#endif // !DIAMOND_DOGS_LOOM_WEBGPU_FRAME_TARGET_HPP
