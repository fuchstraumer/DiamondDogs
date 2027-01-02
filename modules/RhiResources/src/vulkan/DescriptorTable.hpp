#pragma once
#ifndef RESOURCE_CONTEXT_DESCRIPTOR_TABLE_HPP
#define RESOURCE_CONTEXT_DESCRIPTOR_TABLE_HPP
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>
#include <vulkan/vulkan_core.h>

/** @brief The shape of the texture that a freed slot shows. A shader that reads a stale handle expects the shape that the
 *  slot had. */
enum class MissingShape : uint8_t
{
    Invalid = 0,
    Flat = 1,
    Array = 2,
    Cube = 3,
    Volume = 4,
};

inline constexpr size_t k_MissingShapeCount = 5u;

/** @brief The objects that fill the table when it opens. `Missing` is indexed by MissingShape. */
struct DescriptorFillers
{
    std::array<VkImageView, k_MissingShapeCount> Missing{};
    VkImageView Pending{ VK_NULL_HANDLE };
    VkSampler Sampler{ VK_NULL_HANDLE };
};

/** @brief Hands out slots in the order that they were freed, so that a freed slot stays free for as long as possible. Slot 0
 *  means "no slot". Used by one thread. */
class DescriptorSlotQueue
{
public:
    /** @brief The slots [first_free, capacity) are free after this. */
    void Reset(uint32_t first_free, uint32_t capacity);
    /** @brief Returns 0 when no slot is free. */
    [[nodiscard]] uint32_t Take() noexcept;
    void Return(uint32_t slot) noexcept;

private:
    std::vector<uint32_t> ring;
    size_t head{ 0u };
    size_t freeCount{ 0u };
};

/**
 * @brief One descriptor set that holds every image view and sampler of the context, and the free slots. The worker thread
 * alone calls it after Create. The handles of the layout and the set never change, so any thread can read those.
 */
class DescriptorTable
{
public:
    /** @brief Makes the layout, the pool and the set. Returns false when Vulkan refuses one, and frees the rest. */
    [[nodiscard]] bool Create(VkDevice vk_device, uint32_t view_slots, uint32_t sampler_slots, bool null_descriptors);
    void Destroy() noexcept;

    /** @brief Writes a filler into every slot. From here on, new views and samplers get slots. */
    void Open(const DescriptorFillers& table_fillers);
    /** @brief From here on, no call writes a descriptor. The fillers can then be destroyed. */
    void Close() noexcept;
    [[nodiscard]] bool IsOpen() const noexcept;

    /** @brief Writes the view into a free slot, for each way that a shader can read it. Returns 0 when the table is full. */
    [[nodiscard]] uint32_t AddView(VkImageView view, bool is_sampled, bool is_storage) noexcept;
    /** @brief Writes the fillers into the slot and frees it. The GPU must be done with the view. */
    void RemoveView(uint32_t slot, MissingShape shape) noexcept;
    [[nodiscard]] uint32_t AddSampler(VkSampler sampler) noexcept;
    void RemoveSampler(uint32_t slot) noexcept;

    [[nodiscard]] VkDescriptorSetLayout Layout() const noexcept;
    [[nodiscard]] VkDescriptorSet Set() const noexcept;
    /** @brief The index of the storage descriptor of a slot is this plus the slot. */
    [[nodiscard]] uint32_t ViewSlots() const noexcept;
    [[nodiscard]] int64_t ViewsInUse() const noexcept;
    [[nodiscard]] int64_t SamplersInUse() const noexcept;

private:
    void writeSampled(uint32_t slot, VkImageView view) const noexcept;
    void writeStorage(uint32_t slot, VkImageView view) const noexcept;
    void writeSampler(uint32_t slot, VkSampler sampler) const noexcept;

    VkDevice device{ VK_NULL_HANDLE };
    VkDescriptorSetLayout layout{ VK_NULL_HANDLE };
    VkDescriptorPool pool{ VK_NULL_HANDLE };
    VkDescriptorSet set{ VK_NULL_HANDLE };
    DescriptorSlotQueue freeViews;
    DescriptorSlotQueue freeSamplers;
    DescriptorFillers fillers;
    uint32_t viewSlots{ 0u };
    uint32_t samplerSlots{ 0u };
    bool hasNullDescriptors{ false };
    bool isOpen{ false };
    // written by the worker, read by Counters()
    std::atomic<int64_t> viewsInUse{ 0 };
    std::atomic<int64_t> samplersInUse{ 0 };
};

#endif //!RESOURCE_CONTEXT_DESCRIPTOR_TABLE_HPP
