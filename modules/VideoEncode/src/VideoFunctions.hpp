#pragma once
#ifndef DIAMOND_DOGS_VIDEO_ENCODE_VIDEO_FUNCTIONS_HPP
#define DIAMOND_DOGS_VIDEO_ENCODE_VIDEO_FUNCTIONS_HPP
#include <vulkan/vulkan_core.h>

namespace video::detail
{
    /** @brief The Vulkan Video entry points. The loader exports only core and WSI functions, so these come from
     *  vkGetInstanceProcAddr (the physical device queries) and vkGetDeviceProcAddr (the rest). */
    struct VideoFunctions
    {
        PFN_vkGetPhysicalDeviceVideoCapabilitiesKHR GetPhysicalDeviceVideoCapabilities{ nullptr };
        PFN_vkGetPhysicalDeviceVideoFormatPropertiesKHR GetPhysicalDeviceVideoFormatProperties{ nullptr };
        PFN_vkCreateVideoSessionKHR CreateVideoSession{ nullptr };
        PFN_vkDestroyVideoSessionKHR DestroyVideoSession{ nullptr };
        PFN_vkGetVideoSessionMemoryRequirementsKHR GetVideoSessionMemoryRequirements{ nullptr };
        PFN_vkBindVideoSessionMemoryKHR BindVideoSessionMemory{ nullptr };
        PFN_vkCreateVideoSessionParametersKHR CreateVideoSessionParameters{ nullptr };
        PFN_vkDestroyVideoSessionParametersKHR DestroyVideoSessionParameters{ nullptr };
        PFN_vkGetEncodedVideoSessionParametersKHR GetEncodedVideoSessionParameters{ nullptr };
        PFN_vkCmdBeginVideoCodingKHR CmdBeginVideoCoding{ nullptr };
        PFN_vkCmdEndVideoCodingKHR CmdEndVideoCoding{ nullptr };
        PFN_vkCmdControlVideoCodingKHR CmdControlVideoCoding{ nullptr };
        PFN_vkCmdEncodeVideoKHR CmdEncodeVideo{ nullptr };
    };

    /** @brief Loads every entry point. Returns false when one is missing: the device did not enable the extensions. */
    [[nodiscard]] bool LoadVideoFunctions(VkInstance instance, VkDevice device, VideoFunctions& functions) noexcept;
}

#endif // !DIAMOND_DOGS_VIDEO_ENCODE_VIDEO_FUNCTIONS_HPP
