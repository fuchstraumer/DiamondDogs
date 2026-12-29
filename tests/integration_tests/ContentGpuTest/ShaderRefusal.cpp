#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "ShaderRefusal.hpp"
#include <vulkan/vulkan_core.h>
#include <atomic>
#include <cstdint>
#include <string_view>

namespace
{
    // Loom makes shaders on a thread of its own
    std::atomic<bool> isRefusing{ false };
    std::atomic<PFN_vkCreateShadersEXT> realCreateShaders{ nullptr };

    [[nodiscard]] PFN_vkGetDeviceProcAddr RealGetDeviceProcAddr() noexcept;
    VKAPI_ATTR VkResult VKAPI_CALL CreateShadersOrRefuse(VkDevice device, uint32_t count,
                                                         const VkShaderCreateInfoEXT* infos,
                                                         const VkAllocationCallbacks* allocator, VkShaderEXT* shaders);
}

ShaderRefusal::ShaderRefusal() noexcept
{
    isRefusing.store(true);
}

ShaderRefusal::~ShaderRefusal()
{
    isRefusing.store(false);
}

extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice device, const char* name)
{
    static const PFN_vkGetDeviceProcAddr real = RealGetDeviceProcAddr();
    const PFN_vkVoidFunction function = real(device, name);

    if (function == nullptr || std::string_view{ name } != "vkCreateShadersEXT")
    {
        return function;
    }

    realCreateShaders.store(reinterpret_cast<PFN_vkCreateShadersEXT>(function));

    return reinterpret_cast<PFN_vkVoidFunction>(&CreateShadersOrRefuse);
}

namespace
{
    PFN_vkGetDeviceProcAddr RealGetDeviceProcAddr() noexcept
    {
        const FARPROC function = GetProcAddress(GetModuleHandleW(L"vulkan-1.dll"), "vkGetDeviceProcAddr");

        return reinterpret_cast<PFN_vkGetDeviceProcAddr>(function);
    }

    VKAPI_ATTR VkResult VKAPI_CALL CreateShadersOrRefuse(VkDevice device, uint32_t count,
                                                         const VkShaderCreateInfoEXT* infos,
                                                         const VkAllocationCallbacks* allocator, VkShaderEXT* shaders)
    {
        if (isRefusing.load() && std::string_view{ infos[0].pName } == "ScaleBiasCS")
        {
            for (uint32_t index = 0; index < count; ++index)
            {
                shaders[index] = VK_NULL_HANDLE;
            }

            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }

        return realCreateShaders.load()(device, count, infos, allocator, shaders);
    }
}
