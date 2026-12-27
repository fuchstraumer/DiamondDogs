#pragma once
#ifndef DIAMOND_DOGS_FOUNDATION_SYSTEM_MEMORY_INFO_HPP
#define DIAMOND_DOGS_FOUNDATION_SYSTEM_MEMORY_INFO_HPP
#include <cstdint>
#include <optional>

namespace foundation::system
{

struct SystemMemory
{
    uint64_t TotalRamBytes{ 0 };
    /** RAM that can be used at once, without moving memory of another program to the disk. */
    uint64_t AvailableRamBytes{ 0 };
    /** The most memory that every program together can allocate: RAM plus the page file. */
    uint64_t CommitLimitBytes{ 0 };
    uint64_t AvailableCommitBytes{ 0 };
};

struct ProcessMemory
{
    /** The RAM that this process uses now, including the mapped files that it has read. */
    uint64_t ResidentBytes{ 0 };
    /** The private memory that this process has allocated, in RAM or in the page file. */
    uint64_t CommittedBytes{ 0 };
    uint64_t PeakCommittedBytes{ 0 };
};

/** Returns the memory of the machine, or of the heap on the web. Needs no elevated rights, and works from any
 * thread. Returns nothing if the system refuses the query. */
[[nodiscard]] std::optional<SystemMemory> QuerySystemMemory() noexcept;
[[nodiscard]] std::optional<ProcessMemory> QueryProcessMemory() noexcept;

}

#endif // !DIAMOND_DOGS_FOUNDATION_SYSTEM_MEMORY_INFO_HPP
