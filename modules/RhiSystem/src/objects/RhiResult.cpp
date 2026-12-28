#include "RhiResult.hpp"

#ifdef RHI_SYSTEM_USE_VULKAN
    #include <vulkan/vulkan_core.h>
#endif

namespace rhi
{

    bool Result::IsSuccess() const noexcept
    {
#ifdef RHI_SYSTEM_USE_VULKAN
        // Vulkan has many non-negative "success" codes, but those usually still indicate something isn't quite right.
        // We will treat anything that isn't VK_SUCCESS as a failure, since in most cases the caller will want to know
        // about these other conditions and handle them explicitly if needed, rather than accidentally treating them
        // as success.
        return nativeResult == VK_SUCCESS;
#else
        return nativeResult >= 0;
#endif
    }

    bool Result::IsFailure() const noexcept
    {
        return !IsSuccess();
    }

    bool Result::IsError() const noexcept
    {
        return IsFailure();
    }

    bool Result::IsDeviceLost() const noexcept
    {
#ifdef RHI_SYSTEM_USE_VULKAN
        return static_cast<VkResult>(nativeResult) == VK_ERROR_DEVICE_LOST;
#else
        return static_cast<Code>(nativeResult) == Code::Timeout;
#endif
    }

    Result::Code Result::GetCode() const noexcept
    {
#ifdef RHI_SYSTEM_USE_VULKAN
        // Direct mapping for most Vulkan results
        return static_cast<Code>(nativeResult);
#else
        return Code::UnknownError;
#endif
    }

    Result::operator bool() const noexcept
    {
        return IsSuccess();
    }

    std::string_view Result::GetMessage() const noexcept
    {
#ifdef RHI_SYSTEM_USE_VULKAN
        switch (static_cast<VkResult>(nativeResult))
        {
            case VK_SUCCESS: return "Success";
            case VK_NOT_READY: return "Not ready";
            case VK_TIMEOUT: return "Timeout";
            case VK_EVENT_SET: return "Event set";
            case VK_EVENT_RESET: return "Event reset";
            case VK_INCOMPLETE: return "Incomplete";
            case VK_ERROR_OUT_OF_HOST_MEMORY: return "Out of host memory";
            case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "Out of device memory";
            case VK_ERROR_INITIALIZATION_FAILED: return "Initialization failed";
            case VK_ERROR_DEVICE_LOST: return "Device lost";
            case VK_ERROR_MEMORY_MAP_FAILED: return "Memory map failed";
            case VK_ERROR_LAYER_NOT_PRESENT: return "Layer not present";
            case VK_ERROR_EXTENSION_NOT_PRESENT: return "Extension not present";
            case VK_ERROR_FEATURE_NOT_PRESENT: return "Feature not present";
            case VK_ERROR_INCOMPATIBLE_DRIVER: return "Incompatible driver";
            case VK_ERROR_TOO_MANY_OBJECTS: return "Too many objects";
            case VK_ERROR_FORMAT_NOT_SUPPORTED: return "Format not supported";
            case VK_ERROR_SURFACE_LOST_KHR: return "Surface lost";
            case VK_ERROR_OUT_OF_DATE_KHR: return "Out of date";
            case VK_SUBOPTIMAL_KHR: return "Suboptimal";
            case VK_ERROR_INCOMPATIBLE_DISPLAY_KHR: return "Incompatible display";
            case VK_ERROR_VALIDATION_FAILED_EXT: return "Validation failed";
            case VK_ERROR_INVALID_SHADER_NV: return "Invalid shader";
            default: return "Unknown Vulkan error";
        }
#else
        return "Unknown error (no graphics API selected)";
#endif
    }

    Result FromVulkan(int32_t vk_result) noexcept
    {
        return Result(vk_result);
    }

}