#include "ImageViewChecks.hpp"
#include "ImageDataFormats.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiResourceFlags.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <span>

namespace
{
    // NV12: plane 0 is the luma, one byte for each texel, and plane 1 is the chroma, two bytes for each texel
    constexpr std::array<rhi::PlaneFormat, 2> k_Nv12Planes
    {
        rhi::PlaneFormat{ ImageAspectFlags::Plane0, CommonFormats::R8_UNorm },
        rhi::PlaneFormat{ ImageAspectFlags::Plane1, CommonFormats::RG8_UNorm },
    };

    /** @brief The aspects that a single-plane format has. */
    [[nodiscard]] ImageAspectFlags AspectsOfFormat(const ImageFormat& format) noexcept
    {
        ImageAspectFlags aspects = ImageAspectFlags::None;

        if (IsDepthFormat(format))
        {
            aspects |= ImageAspectFlags::Depth;
        }

        if (IsStencilFormat(format))
        {
            aspects |= ImageAspectFlags::Stencil;
        }

        return aspects == ImageAspectFlags::None ? ImageAspectFlags::Color : aspects;
    }

    [[nodiscard]] bool RangeIsInside(uint32_t base, uint32_t count, uint32_t total) noexcept
    {
        return count != 0u && (uint64_t{ base } + uint64_t{ count }) <= uint64_t{ total };
    }

    /** @brief Returns the view type of a view that names none: the image's dimension, as an array when the view has more
     *  than one layer. */
    [[nodiscard]] ImageViewType DefaultViewType(ImageType image_type, uint32_t layer_count) noexcept
    {
        const bool isArray = layer_count > 1u;

        switch (image_type)
        {
        case ImageType::Type1D:
            return isArray ? ImageViewType::Type1DArray : ImageViewType::Type1D;
        case ImageType::Type3D:
            return ImageViewType::Type3D;
        default:
            return isArray ? ImageViewType::Type2DArray : ImageViewType::Type2D;
        }
    }

    /** @brief Returns true when an image of this type can have a view of this view type with this many layers. */
    [[nodiscard]] bool ViewTypeFitsImage(const ImageCreateInfo& image, ImageViewType view_type, uint32_t layer_count) noexcept
    {
        // the cube-compatible flag comes from a cube view on the image's own ViewInfo
        const bool imageIsCubeCompatible = image.ViewInfo.has_value() && image.ViewInfo->ViewType == ImageViewType::Cube;

        switch (view_type)
        {
        case ImageViewType::Type1D:
            return image.Type == ImageType::Type1D && layer_count == 1u;
        case ImageViewType::Type1DArray:
            return image.Type == ImageType::Type1D;
        case ImageViewType::Type2D:
            return image.Type == ImageType::Type2D && layer_count == 1u;
        case ImageViewType::Type2DArray:
            return image.Type == ImageType::Type2D;
        case ImageViewType::Type3D:
            return image.Type == ImageType::Type3D && layer_count == 1u;
        case ImageViewType::Cube:
            return image.Type == ImageType::Type2D && imageIsCubeCompatible && layer_count == 6u;
        case ImageViewType::CubeArray:
            return image.Type == ImageType::Type2D && imageIsCubeCompatible && (layer_count % 6u) == 0u;
        default:
            return false;
        }
    }
}

namespace rhi
{
    std::span<const PlaneFormat> PlaneFormatsOf(const ImageFormat& format) noexcept
    {
        if (format.ComponentFormat == ImageComponentFormats::G8_B8R8_2Plane420)
        {
            return k_Nv12Planes;
        }

        return {};
    }

    std::expected<ImageViewPlan, ResourceError> PlanImageView(const ImageCreateInfo& image, const ImageViewCreateInfo& view) noexcept
    {
        const ImageRange& range = view.Range;
        const uint32_t imageMips = std::max(image.MipLevels, 1u);
        // a 3D image has one layer for a view: its depth is not an array
        const uint32_t imageLayers = image.Type == ImageType::Type3D ? 1u : std::max(image.ArrayLayers, 1u);

        if (!RangeIsInside(range.BaseMipLevel, range.LevelCount, imageMips) ||
            !RangeIsInside(range.BaseArrayLayer, range.LayerCount, imageLayers))
        {
            return std::unexpected(ResourceError::InvalidCreateInfo);
        }

        ImageViewPlan plan{};
        const ImageFormat requestedFormat = view.FormatOverride.value_or(image.Format);
        const bool wholeImageAspect = range.AspectMask == ImageAspectFlags::None || range.AspectMask == ImageAspectFlags::Color;

        if (IsMultiPlanarFormat(image.Format) && wholeImageAspect)
        {
            // a whole-image view is for Vulkan Video only: no storage support, and sampling needs a YCbCr conversion
            const bool fullRange = range.BaseMipLevel == 0u && range.LevelCount == imageMips &&
                                   range.BaseArrayLayer == 0u && range.LayerCount == imageLayers;
            const ImageUsageBits wholeImageUsage = view.Usage.value_or(ImageUsageBits::Invalid);
            const ImageUsageBits videoUsages = ImageUsageBits::VideoEncodeSource | ImageUsageBits::VideoEncodeDpb;

            if (!fullRange || requestedFormat != image.Format || wholeImageUsage == ImageUsageBits::Invalid ||
                (wholeImageUsage & ~videoUsages) != ImageUsageBits::Invalid)
            {
                return std::unexpected(ResourceError::InvalidCreateInfo);
            }

            plan.Aspect = ImageAspectFlags::Color;
        }
        else if (IsMultiPlanarFormat(image.Format))
        {
            // one plane for each view, in the format of that plane
            const PlaneFormat* matchingPlane = nullptr;
            for (const PlaneFormat& plane : PlaneFormatsOf(image.Format))
            {
                if (plane.Aspect == range.AspectMask)
                {
                    matchingPlane = &plane;
                }
            }

            if (matchingPlane == nullptr || requestedFormat != matchingPlane->Format)
            {
                return std::unexpected(ResourceError::InvalidCreateInfo);
            }

            plan.Aspect = matchingPlane->Aspect;
        }
        else
        {
            const ImageAspectFlags formatAspects = AspectsOfFormat(image.Format);
            const ImageAspectFlags requestedAspect = range.AspectMask == ImageAspectFlags::None ? formatAspects : range.AspectMask;

            // no public create path makes a single-plane image with the mutable-format flag, so the format is the image's
            if (requestedFormat != image.Format || (requestedAspect & ~formatAspects) != ImageAspectFlags::None)
            {
                return std::unexpected(ResourceError::InvalidCreateInfo);
            }

            plan.Aspect = requestedAspect;
        }

        plan.Format = requestedFormat;
        plan.Usage = view.Usage.value_or(image.Usage);

        if (plan.Usage == ImageUsageBits::Invalid || (plan.Usage & image.Usage) != plan.Usage)
        {
            return std::unexpected(ResourceError::InvalidCreateInfo);
        }

        plan.ViewType = view.ViewType == ImageViewType::Invalid ? DefaultViewType(image.Type, range.LayerCount) : view.ViewType;

        if (plan.ViewType == ImageViewType::CubeArray)
        {
            return std::unexpected(ResourceError::UnsupportedUsage);
        }

        if (!ViewTypeFitsImage(image, plan.ViewType, range.LayerCount))
        {
            return std::unexpected(ResourceError::InvalidCreateInfo);
        }

        return plan;
    }
}
