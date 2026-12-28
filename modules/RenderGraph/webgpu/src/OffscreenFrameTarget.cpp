#include "FrameTarget.hpp"
#include "ResourceContextWebGpu.hpp"
#include <cstdint>
#include <optional>

namespace loom
{

    OffscreenFrameTarget::OffscreenFrameTarget(GraphicsResource image, lodestone::TextureFormat format, Extent2D extent,
                                               [[maybe_unused]] rhi::ImageLayout final_layout) noexcept :
        image{ image },
        format{ format },
        extent{ extent }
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

    lodestone::TextureFormat OffscreenFrameTarget::Format() const
    {
        return format;
    }

    std::optional<AcquiredTarget> OffscreenFrameTarget::TryAcquire()
    {
        if (extent.IsEmpty())
        {
            return std::nullopt;
        }

        return AcquiredTarget
        {
            .Texture = rhi::UnwrapWebGpuTexture(image),
            .View = rhi::UnwrapWebGpuTextureView(image),
            .Extent = extent,
        };
    }

    void OffscreenFrameTarget::Present()
    {
        ++presentCount;
    }

    void OffscreenFrameTarget::Release()
    {
    }

    uint32_t OffscreenFrameTarget::PresentCount() const noexcept
    {
        return presentCount;
    }

}
