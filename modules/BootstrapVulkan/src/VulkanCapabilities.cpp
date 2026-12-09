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
        default:
            return {};
        }
    }
}
