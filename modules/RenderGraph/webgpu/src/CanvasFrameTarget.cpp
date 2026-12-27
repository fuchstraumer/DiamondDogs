#include "CanvasFrameTarget.hpp"
#include "FrameTarget.hpp"
#include "LoomFormats.hpp"
#include "ResourceFlags.hpp"
#include "TargetExtents.hpp"
#include <emscripten/html5.h>
#include <webgpu/webgpu_cpp.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string_view>

namespace loom
{

    CanvasFrameTarget::CanvasFrameTarget(const wgpu::Device& device, const wgpu::Surface& surface,
                                         wgpu::TextureFormat surface_format, std::string_view canvas_selector) :
        device{ device },
        surface{ surface },
        surfaceFormat{ surface_format },
        canvasSelector{ canvas_selector }
    {
        wgpu::Limits limits{};

        if (device.GetLimits(&limits) == wgpu::Status::Success)
        {
            maxDimension = static_cast<int32_t>(limits.maxTextureDimension2D);
        }
    }

    Extent2D CanvasFrameTarget::CurrentExtent() const
    {
        double cssWidth = 0.0;
        double cssHeight = 0.0;

        if (emscripten_get_element_css_size(canvasSelector.c_str(), &cssWidth, &cssHeight) != EMSCRIPTEN_RESULT_SUCCESS)
        {
            return Extent2D{};
        }

        const double pixelRatio = emscripten_get_device_pixel_ratio();
        const int32_t width = static_cast<int32_t>(std::lround(cssWidth * pixelRatio));
        const int32_t height = static_cast<int32_t>(std::lround(cssHeight * pixelRatio));
        return Extent2D{ .Width = std::min(width, maxDimension), .Height = std::min(height, maxDimension) };
    }

    bool CanvasFrameTarget::ResizeFinished() const
    {
        return false;
    }

    lodestone::TextureFormat CanvasFrameTarget::Format() const
    {
        switch (surfaceFormat)
        {
        case wgpu::TextureFormat::BGRA8Unorm:
            return lodestone::TextureFormat::BGRA8Unorm;
        case wgpu::TextureFormat::RGBA8Unorm:
            return lodestone::TextureFormat::RGBA8Unorm;
        case wgpu::TextureFormat::RGBA16Float:
            return lodestone::TextureFormat::RGBA16Float;
        default:
            break;
        }

        return k_NoTextureFormat;
    }

    std::optional<AcquiredTarget> CanvasFrameTarget::TryAcquire()
    {
        const Extent2D extent = CurrentExtent();

        if (extent.IsEmpty())
        {
            return std::nullopt;
        }

        if (extent != configured)
        {
            configure(extent);
        }

        wgpu::SurfaceTexture current{};
        surface.GetCurrentTexture(&current);

        const bool usable = current.status == wgpu::SurfaceGetCurrentTextureStatus::SuccessOptimal ||
                            current.status == wgpu::SurfaceGetCurrentTextureStatus::SuccessSuboptimal;

        if (!usable || !current.texture)
        {
            return std::nullopt;
        }

        return AcquiredTarget{ .Texture = current.texture, .View = current.texture.CreateView(), .Extent = extent };
    }

    void CanvasFrameTarget::Present()
    {
    }

    void CanvasFrameTarget::Release()
    {
    }

    // The settings of WebGpuDeviceStage's own Configure, at another extent, and with the copy that a capture needs
    void CanvasFrameTarget::configure(Extent2D extent)
    {
        wgpu::SurfaceColorManagement colorManagement{};
        colorManagement.colorSpace = wgpu::PredefinedColorSpace::SRGB;
        colorManagement.toneMappingMode = wgpu::ToneMappingMode::Standard;

        wgpu::SurfaceConfiguration configuration{};
        configuration.nextInChain = &colorManagement;
        configuration.device = device;
        configuration.format = surfaceFormat;
        configuration.usage = wgpu::TextureUsage::RenderAttachment | wgpu::TextureUsage::CopySrc;
        configuration.width = static_cast<uint32_t>(extent.Width);
        configuration.height = static_cast<uint32_t>(extent.Height);
        configuration.alphaMode = wgpu::CompositeAlphaMode::Auto;
        configuration.presentMode = wgpu::PresentMode::Fifo;
        surface.Configure(&configuration);
        configured = extent;
    }

}
