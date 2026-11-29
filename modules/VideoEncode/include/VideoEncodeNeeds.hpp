#pragma once
#ifndef DIAMOND_DOGS_VIDEO_ENCODE_NEEDS_HPP
#define DIAMOND_DOGS_VIDEO_ENCODE_NEEDS_HPP
#include <span>

namespace bootstrap
{
    struct Need;
}

namespace video
{
    /** @brief Returns the device needs of GPU video encode, all Wanted: VK_KHR_video_queue, VK_KHR_video_encode_queue,
     *  VK_KHR_video_encode_h265, and shaderStorageImageExtendedFormats (the r8 and rg8 storage views of the NV12
     *  planes). A device without them still boots, with no encode queue; Encoder::Create then fails with NoEncodeQueue
     *  or FormatUnsupported. */
    [[nodiscard]] std::span<const bootstrap::Need> VideoEncodeNeeds() noexcept;
}

#endif // !DIAMOND_DOGS_VIDEO_ENCODE_NEEDS_HPP
