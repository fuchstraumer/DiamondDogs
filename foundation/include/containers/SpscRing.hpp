#pragma once
#ifndef FOUNDATION_CONTAINERS_SPSC_RING_HPP
#define FOUNDATION_CONTAINERS_SPSC_RING_HPP
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <type_traits>

/**
 * @brief A fixed-size FIFO queue between two threads. One thread calls TryPush and one other thread calls TryPop.
 * Neither call waits, locks or allocates, so either side can be a real-time thread.
 *
 * - All `Capacity` slots are usable. A push into a full ring returns false and changes nothing.
 * - A role can move to another thread if the program synchronizes the handover.
 */
template<typename T, uint32_t Capacity>
class SpscRing
{
    static_assert(std::is_trivially_copyable_v<T>, "a slot is overwritten without a destructor call");
    static_assert(std::has_single_bit(Capacity) && Capacity <= (1u << 31u), "the capacity must be a power of two");
    static_assert(std::atomic<uint32_t>::is_always_lock_free);

public:
    SpscRing() noexcept = default;
    SpscRing(const SpscRing&) = delete;
    SpscRing& operator=(const SpscRing&) = delete;

    /** @brief Adds an item, or returns false when the ring is full. Producer thread only. */
    [[nodiscard]] bool TryPush(const T& item) noexcept
    {
        const uint32_t writeIndex = head.load(std::memory_order_relaxed);

        // acquire: the consumer has finished its copy out of the slot that we reuse
        if (writeIndex - tail.load(std::memory_order_acquire) == Capacity)
        {
            return false;
        }

        slots[writeIndex & k_IndexMask] = item;
        head.store(writeIndex + 1u, std::memory_order_release);
        return true;
    }

    /** @brief Removes the oldest item, or returns nullopt when the ring is empty. Consumer thread only. */
    [[nodiscard]] std::optional<T> TryPop() noexcept
    {
        const uint32_t readIndex = tail.load(std::memory_order_relaxed);

        // acquire: the producer has finished writing the slot
        if (head.load(std::memory_order_acquire) == readIndex)
        {
            return std::nullopt;
        }

        const std::optional<T> item{ slots[readIndex & k_IndexMask] };
        tail.store(readIndex + 1u, std::memory_order_release);
        return item;
    }

private:
    static constexpr uint32_t k_IndexMask = Capacity - 1u;
    static constexpr size_t k_CacheLineBytes = 64u;

    // both indices count up forever and wrap at 2^32, so full and empty differ without a spare slot
    alignas(k_CacheLineBytes) std::atomic<uint32_t> head{ 0u };
    alignas(k_CacheLineBytes) std::atomic<uint32_t> tail{ 0u };
    alignas(k_CacheLineBytes) std::array<T, Capacity> slots{};
};

#endif // !FOUNDATION_CONTAINERS_SPSC_RING_HPP
