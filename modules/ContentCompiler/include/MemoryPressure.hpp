#pragma once
#ifndef DIAMOND_DOGS_CC_MEMORY_PRESSURE_HPP
#define DIAMOND_DOGS_CC_MEMORY_PRESSURE_HPP
#include <cstdint>
#include <string>

namespace foundation::system
{
    struct ProcessMemory;
    struct SystemMemory;
}

namespace cc
{

enum class MemoryPressure : uint8_t
{
    Invalid = 0,
    Normal,
    /** The machine has almost no memory left. Any program can be the cause. */
    MachineIsLow,
    /** This process uses much more memory than the content compiler can explain: a leak, or the app itself. */
    ProcessIsLarge,
};

struct MemoryReport
{
    MemoryPressure Pressure{ MemoryPressure::Invalid };
    uint64_t MachineRamBytes{ 0 };
    uint64_t AvailableRamBytes{ 0 };
    uint64_t ProcessBytes{ 0 };
    /** The results in RAM. Mapped files are not in it. */
    uint64_t ResultBytes{ 0 };
    /** What the runs in progress stated. */
    uint64_t RunningBytes{ 0 };
    /** ProcessBytes less the two above. */
    uint64_t UnexplainedBytes{ 0 };
};

/** Returns the pressure for these numbers. A pressure ends at a safer number than the one it starts at, so that it
 * does not change on every call near a limit. */
[[nodiscard]] MemoryPressure PressureOf(const MemoryReport& report, uint64_t available_commit_bytes,
                                        uint64_t unexplained_limit_bytes, MemoryPressure previous) noexcept;

/** Returns one sentence for the user, or an empty string for MemoryPressure::Normal. */
[[nodiscard]] std::string MessageOf(const MemoryReport& report);

}

#endif // !DIAMOND_DOGS_CC_MEMORY_PRESSURE_HPP
