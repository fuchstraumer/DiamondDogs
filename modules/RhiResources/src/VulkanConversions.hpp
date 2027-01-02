#pragma once
#ifndef RESOURCE_CONTEXT_VULKAN_CONVERSIONS_HPP
#define RESOURCE_CONTEXT_VULKAN_CONVERSIONS_HPP
#include "RhiResourceFlags.hpp"
#include "ResourceTypes.hpp"
#include <cstdint>
#include <span>
#include <vulkan/vulkan_core.h>
#include <vk_mem_alloc.h>

/*
    Replaces CreateInfoWrappers. Those copied Vulkan create infos (and their pNext chains) into the message queue,
    back when the public API took Vulkan structs. The public API now takes our own create infos, so the only Vulkan
    work left is translating those into Vulkan values at the point of creation.
*/

/** @brief Returns false for the usages that need a device feature that the context does not enable: acceleration
 *  structures, micromaps, shader binding tables, transform feedback and generated commands. Returns false for
 *  DeviceAddress when the context was created without device addresses: VMA asserts on that buffer. */
[[nodiscard]] bool BufferUsageIsSupported(BufferUsageBits usage, bool device_addresses_enabled) noexcept;

/** @brief Returns the usage with DeviceAddress added when it has a shader storage bit and the context has device addresses.
 *  The create path and the memory requirements query both call this, so that a placed buffer gets the memory it was sized for. */
[[nodiscard]] BufferUsageBits WithStorageDeviceAddress(BufferUsageBits usage, bool device_addresses_enabled) noexcept;

/** @brief Returns the alignment that a buffer of this usage needs for its memory offset: `driver_alignment`, and at least
 *  k_DeviceAddressAlignment when the usage has DeviceAddress. The placement query and both create paths use it. */
[[nodiscard]] uint64_t BufferMemoryAlignment(BufferUsageBits usage, uint64_t driver_alignment) noexcept;

/** @brief Returns false for the image usages that need a device extension that the context does not enable
 *  (FragmentDensityMapRead). */
[[nodiscard]] bool ImageUsageIsSupported(ImageUsageBits usage) noexcept;

/** @brief Returns true when the usage has a video bit. Vulkan then needs a VkVideoProfileListInfoKHR in the pNext chain of
 *  the create info. */
[[nodiscard]] bool BufferUsageNeedsVideoProfile(BufferUsageBits usage) noexcept;
/** @brief As BufferUsageNeedsVideoProfile, for an image. */
[[nodiscard]] bool ImageUsageNeedsVideoProfile(ImageUsageBits usage) noexcept;

/** @brief Returns the Vulkan usage flags for the usage bits. Transfer usage comes only from TransferSource and
 *  TransferDestination: the flags have a cost on some hardware, so they are not added to every buffer. */
[[nodiscard]] VkBufferUsageFlags ToVkBufferUsage(BufferUsageBits usage, bool has_texel_view) noexcept;
/** @brief Returns the Vulkan usage flags for the usage bits. Transfer usage comes only from TransferSource and
 *  TransferDestination. */
[[nodiscard]] VkImageUsageFlags ToVkImageUsage(ImageUsageBits usage) noexcept;

/** @brief Returns the Vulkan create info for the buffer. The create path and the memory requirements query both call
 *  this, so that a query answers for the buffer that the create makes. The result points into `queue_family_indices`,
 *  which must outlive it. */
[[nodiscard]] VkBufferCreateInfo ToVkBufferCreateInfo(const BufferCreateInfo& create_info, std::span<const uint32_t> queue_family_indices) noexcept;
/** @brief As ToVkBufferCreateInfo, for an image. Adds the cube-compatible flag for a cube view, the mutable-format and
 *  extended-usage flags for a multi-planar format, concurrent sharing across the queue families, optimal tiling and the
 *  sample count. The pNext chain is empty: a video create sets it after the call. */
[[nodiscard]] VkImageCreateInfo ToVkImageCreateInfo(const ImageCreateInfo& create_info, std::span<const uint32_t> queue_family_indices) noexcept;

[[nodiscard]] VkImageType ToVkImageType(ImageType type) noexcept;
[[nodiscard]] VkImageViewType ToVkImageViewType(ImageViewType type) noexcept;
/** @brief Returns the default view type for an image of this type with this many array layers. */
[[nodiscard]] VkImageViewType DefaultVkImageViewType(ImageType type, uint32_t array_layers) noexcept;
[[nodiscard]] VkImageAspectFlags ToVkImageAspect(ImageAspectFlags aspect) noexcept;
/** @brief Returns Depth, Stencil, or both for depth and stencil formats, and Color for every other format. */
[[nodiscard]] ImageAspectFlags AspectFromVkFormat(VkFormat format) noexcept;
[[nodiscard]] VkComponentMapping ToVkComponentMapping(const ImageComponentMapping& mapping) noexcept;

[[nodiscard]] VkFilter ToVkFilter(ImageFilteringMode mode) noexcept;
[[nodiscard]] VkSamplerMipmapMode ToVkMipmapMode(ImageFilteringMode mode) noexcept;
[[nodiscard]] VkSamplerAddressMode ToVkAddressMode(SamplerCreateInfo::AddressMode mode) noexcept;
[[nodiscard]] VkBorderColor ToVkBorderColor(SamplerCreateInfo::ImageBorderColor color) noexcept;
[[nodiscard]] VkCompareOp ToVkCompareOp(ImageCompareOp op) noexcept;
[[nodiscard]] VkSamplerCreateInfo ToVkSamplerCreateInfo(const SamplerCreateInfo& create_info) noexcept;

/** @brief Returns the image layout that the usage bits need, as a cast of `ImageLayoutOfUsage`, so that one table
 *  exists. Used by the context, which derives the layouts of a transfer from the caller's usages. */
[[nodiscard]] VkImageLayout ImageLayoutFromUsageBits(ImageUsageBits bits) noexcept;

[[nodiscard]] VmaMemoryUsage ToVmaMemoryUsage(ResourceDomain domain) noexcept;
/** @brief Returns the allocation flags for the creation flags. Host-visible domains get a host access flag when the
 *  creation flags name none, because VMA_MEMORY_USAGE_AUTO only picks mappable memory when one is set. */
[[nodiscard]] VmaAllocationCreateFlags ToVmaAllocationFlags(ResourceDomain domain, ResourceCreationFlags flags) noexcept;
/** @brief Returns HOST_COHERENT for every buffer that the host can map, and 0 for the others. Every Vulkan device has a
 *  coherent memory type for such a buffer. Maps, unmaps and host writes then need no flush and no invalidate. */
[[nodiscard]] VkMemoryPropertyFlags RequiredBufferMemory(ResourceDomain domain, ResourceCreationFlags flags) noexcept;
/** @brief Returns the value for VK_EXT_memory_priority, from 0 to 1. Normal is 0.5, the value of memory with no priority. */
// todo-ship: This could be evaluated more intelligently with a callback actually providing normalized values,
// instead of being a super coarse stepped approximation. (we only have 3 levels, now)
[[nodiscard]] float ToVmaPriority(MemoryPriority priority) noexcept;
[[nodiscard]] bool DomainIsHostVisible(ResourceDomain domain) noexcept;

#endif // !RESOURCE_CONTEXT_VULKAN_CONVERSIONS_HPP
