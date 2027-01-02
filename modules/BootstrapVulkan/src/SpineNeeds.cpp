#include "SpineNeeds.hpp"
#include "QueryPool.hpp"
#include "ResourceDescriptorTable.hpp"
#include "ShaderProgram.hpp"
#include "WindowStage.hpp"
#include <span>
#include <string_view>
#include <vector>

namespace
{
    using bootstrap::Need;
    using bootstrap::NeedKind;
    using bootstrap::NeedLevel;

    // ResourceContext: the transfer timeline, vkQueueSubmit2 and vkCmdPipelineBarrier2, VMA's budget data and memory
    // priorities. A device loss prints the driver's fault report through either fault extension
    constexpr Need k_GpuSpineNeeds[]
    {
        Need
        {
            .Name = "VkPhysicalDeviceVulkan12Features.timelineSemaphore",
            .Kind = NeedKind::DeviceFeature,
            .Level = NeedLevel::Required,
        },
        Need
        {
            .Name = "VkPhysicalDeviceVulkan13Features.synchronization2",
            .Kind = NeedKind::DeviceFeature,
            .Level = NeedLevel::Required,
        },
        Need
        {
            .Name = "VK_EXT_memory_budget",
            .Kind = NeedKind::DeviceExtension,
            .Level = NeedLevel::Wanted,
        },
        Need
        {
            .Name = "VK_EXT_memory_priority",
            .Kind = NeedKind::DeviceExtension,
            .Level = NeedLevel::Wanted,
        },
        Need
        {
            .Name = "VK_EXT_pageable_device_local_memory",
            .Kind = NeedKind::DeviceExtension,
            .Level = NeedLevel::Wanted,
        },
        Need
        {
            .Name = "VK_KHR_device_fault",
            .Kind = NeedKind::DeviceExtension,
            .Level = NeedLevel::Wanted,
        },
        Need
        {
            .Name = "VK_EXT_device_fault",
            .Kind = NeedKind::DeviceExtension,
            .Level = NeedLevel::Wanted,
        },
    };

    constexpr Need k_ShaderObjectNeeds[]
    {
        Need
        {
            .Name = rhi::k_ShaderObjectFeature,
            .Kind = NeedKind::DeviceFeature,
            .Level = NeedLevel::Required,
        },
    };

    constexpr Need k_QueryPoolNeeds[]
    {
        Need
        {
            .Name = rhi::k_QueryPoolFeature,
            .Kind = NeedKind::DeviceFeature,
            .Level = NeedLevel::Required,
        },
    };
}

namespace bootstrap
{
    std::span<const Need> GpuSpineNeeds() noexcept
    {
        return k_GpuSpineNeeds;
    }

    std::vector<Need> SpineNeeds(const WindowStage& window)
    {
        std::vector<Need> needs = HeadlessSpineNeeds();

        needs.append_range(window.Needs());
        return needs;
    }

    std::vector<Need> HeadlessSpineNeeds()
    {
        const std::span<const Need> gpuNeeds = GpuSpineNeeds();
        std::vector<Need> needs(gpuNeeds.begin(), gpuNeeds.end());

        // ResourceContext's descriptor table. Vulkan 1.3 requires none of these features
        for (const std::string_view feature : rhi::bindless::k_RequiredFeatures)
        {
            needs.push_back(Need{ .Name = feature, .Kind = NeedKind::DeviceFeature, .Level = NeedLevel::Wanted });
        }

        needs.push_back(Need{ .Name = rhi::bindless::k_NullDescriptorFeature, .Kind = NeedKind::DeviceFeature, .Level = NeedLevel::Wanted });
        return needs;
    }

    std::span<const Need> ShaderObjectNeeds() noexcept
    {
        return k_ShaderObjectNeeds;
    }

    std::span<const Need> QueryPoolNeeds() noexcept
    {
        return k_QueryPoolNeeds;
    }
}
