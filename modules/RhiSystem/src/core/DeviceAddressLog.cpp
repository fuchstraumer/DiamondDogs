#include "DeviceAddressLog.hpp"
#include "vulkan/vulkan_core.h"
#include <algorithm>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <vector>
#include <vulkan/vk_enum_string_helper.h>

namespace
{
    constexpr int32_t k_MaxDescribedRanges = 12;

    // the object's type and handle, and the base address: an object can have more than one range
    using RangeKey = std::tuple<VkObjectType, uint64_t, uint64_t>;

    struct AddressRange
    {
        VkObjectType ObjectType{ VK_OBJECT_TYPE_UNKNOWN };
        uint64_t Handle{ 0u };
        uint64_t BaseAddress{ 0u };
        uint64_t Size{ 0u };
        std::string Name;
        bool Live{ true };
    };

    [[nodiscard]] uint64_t LastAddress(const AddressRange& range) noexcept;
    [[nodiscard]] std::string DescribeRange(const AddressRange& range);
    [[nodiscard]] std::string DescribeNearest(const std::vector<AddressRange>& ranges, uint64_t first_address, uint64_t last_address);
}

namespace rhi
{

DeviceAddressLog::DeviceAddressLog(int32_t event_capacity) :
    capacity{ static_cast<uint64_t>(event_capacity) },
    slots{ std::make_unique<Slot[]>(static_cast<size_t>(event_capacity)) }
{
}

DeviceAddressLog::~DeviceAddressLog() = default;

void DeviceAddressLog::RecordBind(VkObjectType object_type,
                                  uint64_t object_handle,
                                  uint64_t base_address,
                                  uint64_t size,
                                  std::string_view name) noexcept
{
    record(Event{ .Handle = object_handle, .BaseAddress = base_address, .Size = size, .ObjectType = object_type, .Kind = EventKind::Bind }, name);
}

void DeviceAddressLog::RecordUnbind(VkObjectType object_type,
                                    uint64_t object_handle,
                                    uint64_t base_address,
                                    uint64_t size,
                                    std::string_view name) noexcept
{
    record(Event{ .Handle = object_handle, .BaseAddress = base_address, .Size = size, .ObjectType = object_type, .Kind = EventKind::Unbind }, name);
}

std::string DeviceAddressLog::Describe(uint64_t first_address, uint64_t last_address) const
{
    std::vector<AddressRange> ranges;
    // the index in `ranges` of each live range
    std::map<RangeKey, size_t> live;

    for (const Event& event : history())
    {
        const RangeKey key{ event.ObjectType, event.Handle, event.BaseAddress };
        const std::string_view name{ event.Name.data() };
        const auto found = live.find(key);

        // a driver can report one bind twice
        if (event.Kind == EventKind::Bind && found == live.end())
        {
            live.emplace(key, ranges.size());
            ranges.push_back(AddressRange
            {
                .ObjectType = event.ObjectType,
                .Handle = event.Handle,
                .BaseAddress = event.BaseAddress,
                .Size = event.Size,
                .Name = std::string{ name },
            });
        }
        else if (event.Kind == EventKind::Unbind && found != live.end())
        {
            AddressRange& range = ranges[found->second];

            range.Live = false;

            if (!name.empty())
            {
                range.Name = name;
            }

            live.erase(found);
        }
    }

    std::vector<const AddressRange*> overlapping;

    for (const AddressRange& range : ranges | std::views::reverse)
    {
        if (range.BaseAddress <= last_address && LastAddress(range) >= first_address)
        {
            overlapping.push_back(&range);
        }
    }

    const auto isLive = [](const AddressRange* range)
    {
        return range->Live;
    };

    std::ranges::stable_partition(overlapping, isLive);

    std::string text;

    for (const AddressRange* range : overlapping | std::views::take(k_MaxDescribedRanges))
    {
        text += DescribeRange(*range);
    }

    if (std::ssize(overlapping) > k_MaxDescribedRanges)
    {
        text += std::format("    and {} more\n", std::ssize(overlapping) - k_MaxDescribedRanges);
    }

    if (overlapping.empty())
    {
        text += DescribeNearest(ranges, first_address, last_address);
    }

    const uint64_t recorded = nextEvent.load(std::memory_order_acquire);

    if (recorded > capacity)
    {
        text += std::format("    (the oldest {} address events were overwritten, so an old resource can be missing here)\n", recorded - capacity);
    }

    return text;
}

void DeviceAddressLog::record(Event event, std::string_view name) noexcept
{
    static_assert(std::has_unique_object_representations_v<Event>, "padding would make the words indeterminate");

    // the last char stays 0
    std::ranges::copy(name.substr(0u, k_NameCapacity - 1u), event.Name.begin());

    const uint64_t number = nextEvent.fetch_add(1u, std::memory_order_acq_rel);
    Slot& slot = slots[number % capacity];
    const EventWords words = std::bit_cast<EventWords>(event);

    slot.Sequence.store(0u, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);

    for (size_t i = 0u; i < words.size(); ++i)
    {
        slot.Words[i].store(words[i], std::memory_order_relaxed);
    }

    slot.Sequence.store(number + 1u, std::memory_order_release);
}

std::vector<DeviceAddressLog::Event> DeviceAddressLog::history() const
{
    const uint64_t end = nextEvent.load(std::memory_order_acquire);
    const uint64_t begin = end > capacity ? end - capacity : 0u;
    std::vector<Event> events;

    events.reserve(end - begin);

    for (uint64_t number = begin; number < end; ++number)
    {
        const Slot& slot = slots[number % capacity];

        if (slot.Sequence.load(std::memory_order_acquire) != number + 1u)
        {
            continue;
        }

        EventWords words{};

        for (size_t i = 0u; i < words.size(); ++i)
        {
            words[i] = slot.Words[i].load(std::memory_order_relaxed);
        }

        std::atomic_thread_fence(std::memory_order_acquire);

        // a writer lapped this read, so the words can be a mix of two events
        if (slot.Sequence.load(std::memory_order_relaxed) != number + 1u)
        {
            continue;
        }

        events.push_back(std::bit_cast<Event>(words));
    }

    return events;
}

}

namespace
{
    uint64_t LastAddress(const AddressRange& range) noexcept
    {
        return range.BaseAddress + std::max<uint64_t>(range.Size, 1u) - 1u;
    }

    std::string DescribeRange(const AddressRange& range)
    {
        return std::format("    {} '{}' (handle {:#x}), {:#x} to {:#x}, {} bytes, {}\n",
                           string_VkObjectType(range.ObjectType),
                           range.Name.empty() ? "unnamed" : range.Name,
                           range.Handle,
                           range.BaseAddress,
                           LastAddress(range),
                           range.Size,
                           range.Live ? "live" : "FREED");
    }

    std::string DescribeNearest(const std::vector<AddressRange>& ranges, uint64_t first_address, uint64_t last_address)
    {
        const AddressRange* below = nullptr;
        const AddressRange* above = nullptr;

        for (const AddressRange& range : ranges)
        {
            if (!range.Live)
            {
                continue;
            }

            if (LastAddress(range) < first_address && (below == nullptr || LastAddress(range) > LastAddress(*below)))
            {
                below = &range;
            }

            if (range.BaseAddress > last_address && (above == nullptr || range.BaseAddress < above->BaseAddress))
            {
                above = &range;
            }
        }

        std::string text{ "    no recorded object has this address\n" };

        if (below != nullptr)
        {
            text += std::format("    {} bytes past the end of:\n{}", first_address - LastAddress(*below), DescribeRange(*below));
        }

        if (above != nullptr)
        {
            text += std::format("    {} bytes before the start of:\n{}", above->BaseAddress - last_address, DescribeRange(*above));
        }

        return text;
    }
}
