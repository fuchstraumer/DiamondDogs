#include "OceanSimulation.hpp"
#include "OceanFftCascades.hpp"
#include "Device.hpp"
#include "RhiHandle.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <vulkan/vulkan_core.h>

namespace ocean
{
    namespace
    {
        [[nodiscard]] bool WaveOpFeaturesEnabled(const rhi::Device& device) noexcept;
    }

    uint32_t PickWaveSize(const rhi::Device& device) noexcept
    {
        const VkPhysicalDevice physicalDevice = device.GetPhysicalDevice().As<VkPhysicalDevice>();
        VkPhysicalDeviceVulkan13Properties properties13{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES };
        VkPhysicalDeviceSubgroupProperties subgroupProperties{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES, &properties13 };
        VkPhysicalDeviceProperties2 properties{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &subgroupProperties };
        vkGetPhysicalDeviceProperties2(physicalDevice, &properties);

        // WaveReadLaneAt with a lane that is not uniform is a shuffle
        constexpr VkSubgroupFeatureFlags k_RequiredOperations = VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_SHUFFLE_BIT;
        const uint32_t waveSize = subgroupProperties.subgroupSize;
        const bool sizeIsAnAxisValue = waveSize == 16u || waveSize == 32u || waveSize == 64u || waveSize == 128u;
        const bool supported =
            sizeIsAnAxisValue &&
            (subgroupProperties.supportedStages & VK_SHADER_STAGE_COMPUTE_BIT) != 0u &&
            (subgroupProperties.supportedOperations & k_RequiredOperations) == k_RequiredOperations &&
            WaveOpFeaturesEnabled(device) &&
            (properties13.requiredSubgroupSizeStages & VK_SHADER_STAGE_COMPUTE_BIT) != 0u &&
            properties13.minSubgroupSize <= waveSize && waveSize <= properties13.maxSubgroupSize;
        return supported ? waveSize : 0u;
    }

    CascadeParameters MakeCascadeParameters(uint32_t size) noexcept
    {
        const auto it = std::ranges::find_if(k_GeneratedCascadeTables, [size](const GeneratedCascadeTable& entry)
        {
            return entry.Resolution == size;
        });
        const GeneratedCascadeTable& table = (it != k_GeneratedCascadeTables.end()) ? *it : k_GeneratedCascadeTables.back();

        CascadeParameters parameters{};
        std::copy_n(table.LengthScales.begin(), k_CascadeCount, parameters.LengthScales.begin());
        std::copy_n(table.CutoffsLow.begin(), k_CascadeCount, parameters.CutoffsLow.begin());
        std::copy_n(table.CutoffsHigh.begin(), k_CascadeCount, parameters.CutoffsHigh.begin());
        parameters.Dimensions = { size, size };
        return parameters;
    }

    namespace
    {
        bool WaveOpFeaturesEnabled(const rhi::Device& device) noexcept
        {
            return device.IsFeatureEnabled("VkPhysicalDeviceVulkan13Features.subgroupSizeControl") &&
                   device.IsFeatureEnabled("VkPhysicalDeviceVulkan13Features.computeFullSubgroups") &&
                   device.IsFeatureEnabled("VkPhysicalDeviceVulkan12Features.shaderSubgroupExtendedTypes");
        }
    }
}
