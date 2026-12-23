#include "VulkanCapabilities.hpp"
#include "DeviceCapability.hpp"
#include "DeviceRequirements.hpp"
#include <span>

namespace
{
    using bootstrap::NeedKind;
    using bootstrap::VulkanEnable;

    constexpr VulkanEnable k_DrawIndirectCount[]
    {
        VulkanEnable{ .Kind = NeedKind::DeviceFeature, .Name = "VkPhysicalDeviceVulkan12Features.drawIndirectCount" },
    };

    constexpr VulkanEnable k_ConditionalRendering[]
    {
        VulkanEnable{ .Kind = NeedKind::DeviceExtension, .Name = "VK_EXT_conditional_rendering" },
        VulkanEnable{ .Kind = NeedKind::DeviceFeature, .Name = "VkPhysicalDeviceConditionalRenderingFeaturesEXT.conditionalRendering" },
    };

    // task and mesh together: every desktop device with mesh shaders has task shaders too
    constexpr VulkanEnable k_MeshShader[]
    {
        VulkanEnable{ .Kind = NeedKind::DeviceExtension, .Name = "VK_EXT_mesh_shader" },
        VulkanEnable{ .Kind = NeedKind::DeviceFeature, .Name = "VkPhysicalDeviceMeshShaderFeaturesEXT.meshShader" },
        VulkanEnable{ .Kind = NeedKind::DeviceFeature, .Name = "VkPhysicalDeviceMeshShaderFeaturesEXT.taskShader" },
    };

    constexpr VulkanEnable k_SamplerFilterMinmax[]
    {
        VulkanEnable{ .Kind = NeedKind::DeviceFeature, .Name = "VkPhysicalDeviceVulkan12Features.samplerFilterMinmax" },
    };

}

namespace bootstrap
{
    std::span<const VulkanEnable> VulkanEnablesOf(DeviceCapability capability) noexcept
    {
        switch (capability)
        {
        case DeviceCapability::DrawIndirectCount:
            return k_DrawIndirectCount;
        case DeviceCapability::ConditionalRendering:
            return k_ConditionalRendering;
        case DeviceCapability::MeshShader:
            return k_MeshShader;
        case DeviceCapability::SamplerFilterMinmax:
            return k_SamplerFilterMinmax;
        default:
            return {};
        }
    }
}
