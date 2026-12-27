#include "MemoryPressure.hpp"
#include <algorithm>
#include <cstdint>
#include <format>
#include <string>

namespace
{
    // Low starts at a sixteenth of the machine's RAM and ends at an eighth, which DefaultRamBudget() keeps free.
    constexpr uint64_t k_LowPartOfRam = 16;
    constexpr uint64_t k_CalmPartOfRam = 8;

    [[nodiscard]] double Gigabytes(uint64_t bytes) noexcept;
}

namespace cc
{

MemoryPressure PressureOf(const MemoryReport& report, uint64_t available_commit_bytes, uint64_t unexplained_limit_bytes,
                          MemoryPressure previous) noexcept
{
    const uint64_t available = std::min(report.AvailableRamBytes, available_commit_bytes);
    const uint64_t neededPart = previous == MemoryPressure::MachineIsLow ? k_CalmPartOfRam : k_LowPartOfRam;

    if (available < report.MachineRamBytes / neededPart)
    {
        return MemoryPressure::MachineIsLow;
    }

    const uint64_t limit = previous == MemoryPressure::ProcessIsLarge ? unexplained_limit_bytes - unexplained_limit_bytes / 4
                                                                      : unexplained_limit_bytes;

    return report.UnexplainedBytes > limit ? MemoryPressure::ProcessIsLarge : MemoryPressure::Normal;
}

std::string MessageOf(const MemoryReport& report)
{
    switch (report.Pressure)
    {
    case MemoryPressure::MachineIsLow:
        return std::format("This machine is almost out of memory: {:.1f} of {:.1f} GB are free, and this program uses {:.1f} GB. "
                           "No new work starts until more is free.",
                           Gigabytes(report.AvailableRamBytes), Gigabytes(report.MachineRamBytes),
                           Gigabytes(report.ProcessBytes));
    case MemoryPressure::ProcessIsLarge:
        return std::format("This program uses {:.1f} GB of memory, and {:.1f} GB of it are not results or running work. "
                           "This can be a leak: save your work and restart. No new work starts until then.",
                           Gigabytes(report.ProcessBytes), Gigabytes(report.UnexplainedBytes));
    default:
        return {};
    }
}

}

namespace
{
    double Gigabytes(uint64_t bytes) noexcept
    {
        constexpr double k_BytesPerGigabyte = 1024.0 * 1024.0 * 1024.0;

        return static_cast<double>(bytes) / k_BytesPerGigabyte;
    }
}
