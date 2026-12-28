#pragma once
#ifndef DIAMOND_DOGS_FOUNDATION_CPU_TOPOLOGY_HPP
#define DIAMOND_DOGS_FOUNDATION_CPU_TOPOLOGY_HPP
#include <cstdint>
#include <span>
#include <vector>

namespace foundation::threading
{
struct CpuTopology
{
public:
    enum class PhysicalCoresOnly : uint8_t
    {
        Invalid = 0,
        True = 1,
        False = 2,
    };

    /** Queries the host CPU topology and partitions logical processor IDs by core class. */
    [[nodiscard]] static CpuTopology Query(PhysicalCoresOnly physical_only);

    /** Returns the performance-core IDs (or all cores on homogeneous CPUs). */
    [[nodiscard]] std::span<const uint32_t> PerformanceCores() const noexcept;

    /** Returns the efficiency-core IDs (empty on homogeneous CPUs). */
    [[nodiscard]] std::span<const uint32_t> EfficiencyCores() const noexcept;

    /** Returns all queried core IDs (performance cores followed by efficiency cores). */
    [[nodiscard]] std::span<const uint32_t> AllCores() const noexcept;

    /** Returns true when the host exposes both performance and efficiency core classes. */
    [[nodiscard]] bool IsHybrid() const noexcept;

private:
    std::vector<uint32_t> performanceCores;
    std::vector<uint32_t> efficiencyCores;
    std::vector<uint32_t> allCores;
};

/** Pins the current thread to one logical processor ID returned by CpuTopology. */
[[nodiscard]] bool PinCurrentThread(uint32_t cpu_id) noexcept;

/** Pins the current thread to the given set of logical processor IDs returned by CpuTopology. */
[[nodiscard]] bool PinCurrentThread(std::span<const uint32_t> cpu_ids) noexcept;

/** RAII guard that pins the current thread for its lifetime and restores the previous pin on exit. */
class ScopedThreadPin final
{
public:
    explicit ScopedThreadPin(uint32_t cpu_id) noexcept;
    explicit ScopedThreadPin(std::span<const uint32_t> cpu_ids) noexcept;
    ~ScopedThreadPin() noexcept;

    ScopedThreadPin(const ScopedThreadPin&) = delete;
    ScopedThreadPin& operator=(const ScopedThreadPin&) = delete;
    ScopedThreadPin(ScopedThreadPin&&) = delete;
    ScopedThreadPin& operator=(ScopedThreadPin&&) = delete;

    /** Returns true when the thread pin succeeded. */
    [[nodiscard]] bool IsPinned() const noexcept;

private:
    std::vector<uint32_t> previousCpuIds;
    bool pinned{ false };
};
}

#endif // !DIAMOND_DOGS_FOUNDATION_CPU_TOPOLOGY_HPP
