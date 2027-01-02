#include "DescriptorTable.hpp"
#include "ResourceTypes.hpp"
#include "RhiResourceFlags.hpp"
#include "ShaderManifestFormat.hpp"
#include "VulkanConversions.hpp"
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <vector>
#include <vulkan/vulkan_core.h>

namespace
{
    constexpr uint32_t k_SamplerBinding = lodestone::manifest::k_MutableHeapSamplerBinding;
    constexpr uint32_t k_ImageBinding = lodestone::manifest::k_MutableHeapResourceBinding;

    constexpr std::array<VkDescriptorType, 2> k_ImageTypes
    {
        VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
        VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
    };

    [[nodiscard]] VkWriteDescriptorSet MakeWrite(VkDescriptorSet set, uint32_t binding, uint32_t first, uint32_t count,
                                                 VkDescriptorType type, const VkDescriptorImageInfo* infos) noexcept;
    // an uploaded image rests in this layout, and nothing transitions it again. validation does not report a mismatch
    [[nodiscard]] VkImageLayout SampledLayout() noexcept;
}

void DescriptorSlotQueue::Reset(uint32_t first_free, uint32_t capacity)
{
    ring.resize(capacity - first_free);
    std::iota(ring.begin(), ring.end(), first_free);
    head = 0u;
    freeCount = ring.size();
}

uint32_t DescriptorSlotQueue::Take() noexcept
{
    if (freeCount == 0u)
    {
        return 0u;
    }

    const uint32_t slot = ring[head];
    head = (head + 1u) % ring.size();
    --freeCount;
    return slot;
}

void DescriptorSlotQueue::Return(uint32_t slot) noexcept
{
    ring[(head + freeCount) % ring.size()] = slot;
    ++freeCount;
}

bool DescriptorTable::Create(VkDevice vk_device, uint32_t view_slots, uint32_t sampler_slots, bool null_descriptors)
{
    device = vk_device;
    viewSlots = view_slots;
    samplerSlots = sampler_slots;
    hasNullDescriptors = null_descriptors;

    // the first half holds the sampled descriptors, and the second half the storage descriptors
    const uint32_t imageDescriptors = viewSlots * 2u;

    const std::array<VkDescriptorSetLayoutBinding, 2> bindings
    {
        VkDescriptorSetLayoutBinding{ k_SamplerBinding, VK_DESCRIPTOR_TYPE_SAMPLER, samplerSlots, VK_SHADER_STAGE_ALL, nullptr },
        VkDescriptorSetLayoutBinding{ k_ImageBinding, VK_DESCRIPTOR_TYPE_MUTABLE_EXT, imageDescriptors, VK_SHADER_STAGE_ALL, nullptr },
    };

    constexpr VkDescriptorBindingFlags k_TableFlags = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT |
                                                      VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT |
                                                      VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;
    constexpr std::array<VkDescriptorBindingFlags, 2> k_BindingFlags{ k_TableFlags, k_TableFlags };

    // one list for each binding, in the order of the bindings. the sampler binding is not mutable, so its list is empty
    const std::array<VkMutableDescriptorTypeListEXT, 2> typeLists
    {
        VkMutableDescriptorTypeListEXT{ 0u, nullptr },
        VkMutableDescriptorTypeListEXT{ static_cast<uint32_t>(k_ImageTypes.size()), k_ImageTypes.data() },
    };

    const VkMutableDescriptorTypeCreateInfoEXT mutableTypes
    {
        VK_STRUCTURE_TYPE_MUTABLE_DESCRIPTOR_TYPE_CREATE_INFO_EXT,
        nullptr,
        static_cast<uint32_t>(typeLists.size()),
        typeLists.data()
    };

    const VkDescriptorSetLayoutBindingFlagsCreateInfo bindingFlags
    {
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
        &mutableTypes,
        static_cast<uint32_t>(k_BindingFlags.size()),
        k_BindingFlags.data()
    };

    const VkDescriptorSetLayoutCreateInfo layoutInfo
    {
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        &bindingFlags,
        VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT,
        static_cast<uint32_t>(bindings.size()),
        bindings.data()
    };

    if (vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &layout) != VK_SUCCESS)
    {
        Destroy();
        return false;
    }

    const std::array<VkDescriptorPoolSize, 2> poolSizes
    {
        VkDescriptorPoolSize{ VK_DESCRIPTOR_TYPE_SAMPLER, samplerSlots },
        VkDescriptorPoolSize{ VK_DESCRIPTOR_TYPE_MUTABLE_EXT, imageDescriptors },
    };

    const VkDescriptorPoolCreateInfo poolInfo
    {
        VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        &mutableTypes,
        VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT,
        1u,
        static_cast<uint32_t>(poolSizes.size()),
        poolSizes.data()
    };

    if (vkCreateDescriptorPool(device, &poolInfo, nullptr, &pool) != VK_SUCCESS)
    {
        Destroy();
        return false;
    }

    const VkDescriptorSetAllocateInfo setInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, pool, 1u, &layout };

    if (vkAllocateDescriptorSets(device, &setInfo, &set) != VK_SUCCESS)
    {
        Destroy();
        return false;
    }

    return true;
}

void DescriptorTable::Destroy() noexcept
{
    if (device == VK_NULL_HANDLE)
    {
        return;
    }

    isOpen = false;
    vkDestroyDescriptorPool(device, pool, nullptr);
    vkDestroyDescriptorSetLayout(device, layout, nullptr);
    pool = VK_NULL_HANDLE;
    layout = VK_NULL_HANDLE;
    set = VK_NULL_HANDLE;
    device = VK_NULL_HANDLE;
    viewsInUse.store(0, std::memory_order_relaxed);
    samplersInUse.store(0, std::memory_order_relaxed);
}

void DescriptorTable::Open(const DescriptorFillers& table_fillers)
{
    fillers = table_fillers;

    const VkImageView missing = fillers.Missing[static_cast<size_t>(MissingShape::Flat)];
    std::vector<VkDescriptorImageInfo> sampled(viewSlots, VkDescriptorImageInfo{ VK_NULL_HANDLE, missing, SampledLayout() });
    sampled[k_PendingTextureHandle.Index].imageView = fillers.Pending;
    const std::vector<VkDescriptorImageInfo> samplers(samplerSlots, VkDescriptorImageInfo{ fillers.Sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED });
    const std::vector<VkDescriptorImageInfo> storage(viewSlots, VkDescriptorImageInfo{ VK_NULL_HANDLE, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL });

    const std::array<VkWriteDescriptorSet, 3> writes
    {
        MakeWrite(set, k_SamplerBinding, 0u, samplerSlots, VK_DESCRIPTOR_TYPE_SAMPLER, samplers.data()),
        MakeWrite(set, k_ImageBinding, 0u, viewSlots, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, sampled.data()),
        MakeWrite(set, k_ImageBinding, viewSlots, viewSlots, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, storage.data()),
    };

    // the null descriptors are last, because only some devices take them
    const uint32_t writeCount = hasNullDescriptors ? 3u : 2u;
    vkUpdateDescriptorSets(device, writeCount, writes.data(), 0u, nullptr);

    freeViews.Reset(k_PendingTextureHandle.Index + 1u, viewSlots);
    freeSamplers.Reset(1u, samplerSlots);
    isOpen = true;
}

void DescriptorTable::Close() noexcept
{
    isOpen = false;
}

bool DescriptorTable::IsOpen() const noexcept
{
    return isOpen;
}

uint32_t DescriptorTable::AddView(VkImageView view, bool is_sampled, bool is_storage) noexcept
{
    const uint32_t slot = freeViews.Take();

    if (slot == 0u)
    {
        return 0u;
    }

    if (is_sampled)
    {
        writeSampled(slot, view);
    }

    if (is_storage)
    {
        writeStorage(slot, view);
    }

    viewsInUse.fetch_add(1, std::memory_order_relaxed);
    return slot;
}

void DescriptorTable::RemoveView(uint32_t slot, MissingShape shape) noexcept
{
    writeSampled(slot, fillers.Missing[static_cast<size_t>(shape)]);

    if (hasNullDescriptors)
    {
        writeStorage(slot, VK_NULL_HANDLE);
    }

    freeViews.Return(slot);
    viewsInUse.fetch_sub(1, std::memory_order_relaxed);
}

uint32_t DescriptorTable::AddSampler(VkSampler sampler) noexcept
{
    const uint32_t slot = freeSamplers.Take();

    if (slot == 0u)
    {
        return 0u;
    }

    writeSampler(slot, sampler);
    samplersInUse.fetch_add(1, std::memory_order_relaxed);
    return slot;
}

void DescriptorTable::RemoveSampler(uint32_t slot) noexcept
{
    writeSampler(slot, fillers.Sampler);
    freeSamplers.Return(slot);
    samplersInUse.fetch_sub(1, std::memory_order_relaxed);
}

VkDescriptorSetLayout DescriptorTable::Layout() const noexcept
{
    return layout;
}

VkDescriptorSet DescriptorTable::Set() const noexcept
{
    return set;
}

uint32_t DescriptorTable::ViewSlots() const noexcept
{
    return viewSlots;
}

int64_t DescriptorTable::ViewsInUse() const noexcept
{
    return viewsInUse.load(std::memory_order_relaxed);
}

int64_t DescriptorTable::SamplersInUse() const noexcept
{
    return samplersInUse.load(std::memory_order_relaxed);
}

void DescriptorTable::writeSampled(uint32_t slot, VkImageView view) const noexcept
{
    const VkDescriptorImageInfo info{ VK_NULL_HANDLE, view, SampledLayout() };
    const VkWriteDescriptorSet write = MakeWrite(set, k_ImageBinding, slot, 1u, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &info);
    vkUpdateDescriptorSets(device, 1u, &write, 0u, nullptr);
}

void DescriptorTable::writeStorage(uint32_t slot, VkImageView view) const noexcept
{
    const VkDescriptorImageInfo info{ VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL };
    const VkWriteDescriptorSet write = MakeWrite(set, k_ImageBinding, viewSlots + slot, 1u, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &info);
    vkUpdateDescriptorSets(device, 1u, &write, 0u, nullptr);
}

void DescriptorTable::writeSampler(uint32_t slot, VkSampler sampler) const noexcept
{
    const VkDescriptorImageInfo info{ sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED };
    const VkWriteDescriptorSet write = MakeWrite(set, k_SamplerBinding, slot, 1u, VK_DESCRIPTOR_TYPE_SAMPLER, &info);
    vkUpdateDescriptorSets(device, 1u, &write, 0u, nullptr);
}

namespace
{
    VkWriteDescriptorSet MakeWrite(VkDescriptorSet set, uint32_t binding, uint32_t first, uint32_t count,
                                   VkDescriptorType type, const VkDescriptorImageInfo* infos) noexcept
    {
        return VkWriteDescriptorSet
        {
            VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            nullptr,
            set,
            binding,
            first,
            count,
            type,
            infos,
            nullptr,
            nullptr
        };
    }

    VkImageLayout SampledLayout() noexcept
    {
        return ImageLayoutFromUsageBits(ImageUsageBits::SampledImage);
    }
}
