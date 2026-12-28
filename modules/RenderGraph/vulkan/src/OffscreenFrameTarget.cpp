#include "FrameTarget.hpp"
#include <optional>

namespace loom
{

    OffscreenFrameTarget::OffscreenFrameTarget(GraphicsResource image, lodestone::TextureFormat format,
                                               Extent2D extent, rhi::ImageLayout final_layout) noexcept :
        image{ image },
        format{ format },
        extent{ extent },
        finalLayout{ final_layout }
    {
    }

    Extent2D OffscreenFrameTarget::CurrentExtent() const
    {
        return extent;
    }

    bool OffscreenFrameTarget::ResizeFinished() const
    {
        return true;
    }

    std::optional<AcquiredTarget> OffscreenFrameTarget::TryAcquire([[maybe_unused]] const rhi::GpuWait& last_submit)
    {
        if (extent.IsEmpty())
        {
            return std::nullopt;
        }

        return AcquiredTarget
        {
            .Image = rhi::ImageHandle{ image.VkHandle },
            .View = rhi::ImageViewHandle{ image.VkViewHandle },
            .Format = format,
            .Extent = extent,
            .Acquired = rhi::BinarySemaphoreHandle{},
            .RenderDone = rhi::BinarySemaphoreHandle{},
        };
    }

    void OffscreenFrameTarget::Present()
    {
        ++presentCount;
    }

    bool OffscreenFrameTarget::Release()
    {
        return true;
    }

    rhi::ImageLayout OffscreenFrameTarget::FinalLayout() const
    {
        return finalLayout;
    }

    bool OffscreenFrameTarget::WaitForPresents([[maybe_unused]] uint64_t timeout_ns)
    {
        return true;
    }

    uint32_t OffscreenFrameTarget::PresentCount() const noexcept
    {
        return presentCount;
    }

}
