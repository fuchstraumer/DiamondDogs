#pragma once
#ifndef DIAMOND_DOGS_RESOURCE_DESCRIPTOR_TABLE_HPP
#define DIAMOND_DOGS_RESOURCE_DESCRIPTOR_TABLE_HPP
#include "RhiHandle.hpp"
#include <array>
#include <string_view>

class ResourceContext;

namespace rhi
{
    class Device;
}

/**
 * @file ResourceDescriptorTable.hpp
 * @brief The Vulkan objects of the descriptor table, for the code that binds it. This is for the Vulkan backend only. The
 * handles that a shader reads come from ResourceContext, on both backends.
 */

namespace rhi::bindless
{
    /** @brief The device features that the table needs, as `Struct.member`. A device without one of them has no table. */
    inline constexpr std::array<std::string_view, 10> k_RequiredFeatures
    {
        "VkPhysicalDeviceFeatures.shaderSampledImageArrayDynamicIndexing",
        "VkPhysicalDeviceFeatures.shaderStorageImageArrayDynamicIndexing",
        "VkPhysicalDeviceVulkan12Features.runtimeDescriptorArray",
        "VkPhysicalDeviceVulkan12Features.descriptorBindingPartiallyBound",
        "VkPhysicalDeviceVulkan12Features.descriptorBindingSampledImageUpdateAfterBind",
        "VkPhysicalDeviceVulkan12Features.descriptorBindingStorageImageUpdateAfterBind",
        "VkPhysicalDeviceVulkan12Features.descriptorBindingUpdateUnusedWhilePending",
        "VkPhysicalDeviceVulkan12Features.shaderSampledImageArrayNonUniformIndexing",
        "VkPhysicalDeviceVulkan12Features.shaderStorageImageArrayNonUniformIndexing",
        "VkPhysicalDeviceMutableDescriptorTypeFeaturesEXT.mutableDescriptorType",
    };

    /** @brief With this feature, a write through a storage handle that names no image does nothing. Without it, such a
     *  write is undefined behavior. */
    inline constexpr std::string_view k_NullDescriptorFeature{ "VkPhysicalDeviceRobustness2FeaturesKHR.nullDescriptor" };

    /** @brief The set of the table, and its layout. Both live as long as the context, and never change. Shaders that
     *  Lodestone cooks for a modern profile read it at `Profile::DescriptorHeapSet`. */
    struct DescriptorTable
    {
        DescriptorSetLayoutHandle Layout;
        DescriptorSetHandle Set;
    };

    /** @brief Returns true when the device enabled every feature in k_RequiredFeatures. */
    [[nodiscard]] bool IsSupported(const Device& device) noexcept;

    /** @brief Returns the table of the context, or null handles when the context has none. Safe from any thread. */
    [[nodiscard]] DescriptorTable GetDescriptorTable(const ResourceContext& context) noexcept;
}

#endif //!DIAMOND_DOGS_RESOURCE_DESCRIPTOR_TABLE_HPP
