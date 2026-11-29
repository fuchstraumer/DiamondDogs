#include "VideoFunctions.hpp"

namespace video::detail
{
    namespace
    {
        template<typename Function>
        bool LoadInstanceFunction(VkInstance instance, const char* name, Function& function) noexcept
        {
            function = reinterpret_cast<Function>(vkGetInstanceProcAddr(instance, name));
            return function != nullptr;
        }

        template<typename Function>
        bool LoadDeviceFunction(VkDevice device, const char* name, Function& function) noexcept
        {
            function = reinterpret_cast<Function>(vkGetDeviceProcAddr(device, name));
            return function != nullptr;
        }
    }

    bool LoadVideoFunctions(VkInstance instance, VkDevice device, VideoFunctions& functions) noexcept
    {
        bool loaded = LoadInstanceFunction(instance, "vkGetPhysicalDeviceVideoCapabilitiesKHR", functions.GetPhysicalDeviceVideoCapabilities);
        loaded &= LoadInstanceFunction(instance, "vkGetPhysicalDeviceVideoFormatPropertiesKHR", functions.GetPhysicalDeviceVideoFormatProperties);
        loaded &= LoadDeviceFunction(device, "vkCreateVideoSessionKHR", functions.CreateVideoSession);
        loaded &= LoadDeviceFunction(device, "vkDestroyVideoSessionKHR", functions.DestroyVideoSession);
        loaded &= LoadDeviceFunction(device, "vkGetVideoSessionMemoryRequirementsKHR", functions.GetVideoSessionMemoryRequirements);
        loaded &= LoadDeviceFunction(device, "vkBindVideoSessionMemoryKHR", functions.BindVideoSessionMemory);
        loaded &= LoadDeviceFunction(device, "vkCreateVideoSessionParametersKHR", functions.CreateVideoSessionParameters);
        loaded &= LoadDeviceFunction(device, "vkDestroyVideoSessionParametersKHR", functions.DestroyVideoSessionParameters);
        loaded &= LoadDeviceFunction(device, "vkGetEncodedVideoSessionParametersKHR", functions.GetEncodedVideoSessionParameters);
        loaded &= LoadDeviceFunction(device, "vkCmdBeginVideoCodingKHR", functions.CmdBeginVideoCoding);
        loaded &= LoadDeviceFunction(device, "vkCmdEndVideoCodingKHR", functions.CmdEndVideoCoding);
        loaded &= LoadDeviceFunction(device, "vkCmdControlVideoCodingKHR", functions.CmdControlVideoCoding);
        loaded &= LoadDeviceFunction(device, "vkCmdEncodeVideoKHR", functions.CmdEncodeVideo);
        return loaded;
    }
}
