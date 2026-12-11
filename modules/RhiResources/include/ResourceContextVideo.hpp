#pragma once
#ifndef DIAMOND_DOGS_RESOURCE_CONTEXT_VIDEO_HPP
#define DIAMOND_DOGS_RESOURCE_CONTEXT_VIDEO_HPP
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"

class ResourceContext;
struct VkVideoProfileListInfoKHR;

/**
 * @file ResourceContextVideo.hpp
 * @brief Buffers and images for video encode. These calls are for the Vulkan backend only: WebGPU has no video encode, and
 * its backend fails them with UnsupportedUsage. The calls that both backends share stay in ResourceContext.hpp.
 *
 * Vulkan needs the video profile list in the pNext chain of a resource that has a video usage
 * (`ImageUsageBits::VideoEncodeSource`, `ImageUsageBits::VideoEncodeDpb`, `BufferUsageBits::VideoEncodeDestination`), so
 * `ResourceContext::CreateImage` and `CreateBuffer` fail with InvalidCreateInfo for those usages. The calls here take the
 * profile list. A video resource is also shared with the video encode queue family. No other resource is.
 *
 * A multi-planar image (NV12) has no default view, so `ImageCreateInfo::ViewInfo` fails with InvalidCreateInfo. The
 * plane views come from `ResourceContext::CreateImageView`, one for each plane aspect. Destroying the image retires its
 * views too.
 */

namespace rhi::video
{
    /** @brief As ResourceContext::CreateImage with no initial data, and the image is made with `profiles` in its pNext chain
     *  and with the video encode queue family in its sharing list. `create_info.ViewInfo` of a multi-planar image fails
     *  with InvalidCreateInfo. `profiles` must stay alive until the future is final. The context does not copy the chain.
     *  Fails with UnsupportedUsage when the device has no video encode queue, and then makes nothing. */
    [[nodiscard]] ResourceFuture<GraphicsResource> CreateVideoImage(ResourceContext& context, const ImageCreateInfo& create_info, const VkVideoProfileListInfoKHR& profiles);

    /** @brief As CreateVideoImage, for a buffer, with no initial data. The bitstream buffer is host-visible with
     *  `BufferUsageBits::VideoEncodeDestination`. */
    [[nodiscard]] ResourceFuture<GraphicsResource> CreateVideoBuffer(ResourceContext& context, const BufferCreateInfo& create_info, const VkVideoProfileListInfoKHR& profiles);
}

#endif //!DIAMOND_DOGS_RESOURCE_CONTEXT_VIDEO_HPP
