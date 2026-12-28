#pragma once
#ifndef DIAMOND_DOGS_RHI_DEVICE_ADDRESS_LOG_HPP
#define DIAMOND_DOGS_RHI_DEVICE_ADDRESS_LOG_HPP
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include <vulkan/vulkan_core.h>

namespace rhi
{

/** @brief A fixed-size history of which Vulkan object each GPU address range belonged to, for reports after a device
 *  loss. Any thread can record, with no lock. A new event overwrites the oldest one when the history is full. */
class DeviceAddressLog
{
public:
    /** @brief `capacity` is the number of events that the history keeps. */
    explicit DeviceAddressLog(int32_t capacity);
    ~DeviceAddressLog();
    DeviceAddressLog(const DeviceAddressLog&) = delete;
    DeviceAddressLog& operator=(const DeviceAddressLog&) = delete;

    /** @brief `name` can be empty. The log keeps its first 63 characters. */
    void RecordBind(VkObjectType object_type, uint64_t object_handle, uint64_t base_address, uint64_t size, std::string_view name) noexcept;
    /** @brief A name here replaces the name from the bind, because an object can get its name after the bind. */
    void RecordUnbind(VkObjectType object_type, uint64_t object_handle, uint64_t base_address, uint64_t size, std::string_view name) noexcept;

    /** @brief Returns one line for each object whose range overlaps [first_address, last_address], live objects first,
     *  then freed ones from newest to oldest. When nothing overlaps, returns the nearest live range on each side.
     *  Replays the whole history, so call it only for a report. */
    [[nodiscard]] std::string Describe(uint64_t first_address, uint64_t last_address) const;

private:

    enum class EventKind : uint32_t
    {
        Invalid = 0,
        Bind,
        Unbind,
    };

    static constexpr size_t k_NameCapacity = 64u;

    struct Event
    {
        uint64_t Handle{ 0u };
        uint64_t BaseAddress{ 0u };
        uint64_t Size{ 0u };
        VkObjectType ObjectType{ VK_OBJECT_TYPE_UNKNOWN };
        EventKind Kind{ EventKind::Invalid };
        std::array<char, k_NameCapacity> Name{};
    };

    using EventWords = std::array<uint64_t, sizeof(Event) / sizeof(uint64_t)>;

    // the words are atomic because a writer can lap a reader. Sequence is the event's number plus one, and 0 during a write
    struct Slot
    {
        std::atomic<uint64_t> Sequence{ 0u };
        std::array<std::atomic<uint64_t>, std::tuple_size_v<EventWords>> Words{};
    };

    void record(Event event, std::string_view name) noexcept;
    /** @brief Returns the complete events, oldest first. */
    [[nodiscard]] std::vector<Event> history() const;

    uint64_t capacity;
    std::unique_ptr<Slot[]> slots;
    std::atomic<uint64_t> nextEvent{ 0u };
};

}

#endif // !DIAMOND_DOGS_RHI_DEVICE_ADDRESS_LOG_HPP
