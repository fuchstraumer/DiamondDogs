#pragma once
#ifndef RESOURCE_CONTEXT_IMAGE_VIEW_CHECKS_HPP
#define RESOURCE_CONTEXT_IMAGE_VIEW_CHECKS_HPP
#include "ImageDataFormats.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiResourceFlags.hpp"
#include <expected>
#include <span>

/**
 * @file ImageViewChecks.hpp
 * @brief The checks of `ResourceContext::CreateImageView` that need no device. Both backends call them, so that a view
 * that one backend refuses, the other refuses for the same reason.
 */

namespace rhi
{
    /** @brief One plane of a multi-planar format: its aspect, and the format that a view of that plane must have. */
    struct PlaneFormat
    {
        ImageAspectFlags Aspect{ ImageAspectFlags::None };
        ImageFormat Format;
    };

    /** @brief Returns the planes of a multi-planar format, in plane order. A format that is not multi-planar has none.
     *  A later multi-planar format adds one table here. */
    [[nodiscard]] std::span<const PlaneFormat> PlaneFormatsOf(const ImageFormat& format) noexcept;

    /** @brief What a view that passed the checks is made of. Every field is resolved: none is empty or `Invalid`. */
    struct ImageViewPlan
    {
        ImageFormat Format;
        ImageAspectFlags Aspect{ ImageAspectFlags::None };
        ImageUsageBits Usage{ ImageUsageBits::Invalid };
        ImageViewType ViewType{ ImageViewType::Invalid };
    };

    /** @brief Checks a view of an image, and resolves the empty fields. Fails with InvalidCreateInfo for a range that is
     *  empty or outside the image, an aspect that the format has not, a plane view in the wrong format, an override of
     *  the format of a single-plane image, a view type that the image cannot have, and a usage that is empty or not a
     *  subset of the usage of the image. Fails with UnsupportedUsage for a cube array view, which needs a device feature
     *  that the context does not check. */
    [[nodiscard]] std::expected<ImageViewPlan, ResourceError> PlanImageView(const ImageCreateInfo& image, const ImageViewCreateInfo& view) noexcept;
}

#endif //!RESOURCE_CONTEXT_IMAGE_VIEW_CHECKS_HPP
