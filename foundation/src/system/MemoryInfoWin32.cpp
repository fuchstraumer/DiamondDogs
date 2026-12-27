#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>
#include "system/MemoryInfo.hpp"
#include <optional>

namespace foundation::system
{

std::optional<SystemMemory> QuerySystemMemory() noexcept
{
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);

    if (!GlobalMemoryStatusEx(&status))
    {
        return std::nullopt;
    }

    // "PageFile" is the commit limit, not the size of the page file. The "Virtual" fields are the address space, which
    // never runs out in 64 bits
    return SystemMemory
    {
        .TotalRamBytes = status.ullTotalPhys,
        .AvailableRamBytes = status.ullAvailPhys,
        .CommitLimitBytes = status.ullTotalPageFile,
        .AvailableCommitBytes = status.ullAvailPageFile,
    };
}

std::optional<ProcessMemory> QueryProcessMemory() noexcept
{
    PROCESS_MEMORY_COUNTERS counters{};
    counters.cb = sizeof(counters);

    if (!GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters)))
    {
        return std::nullopt;
    }

    return ProcessMemory
    {
        .ResidentBytes = counters.WorkingSetSize,
        .CommittedBytes = counters.PagefileUsage,
        .PeakCommittedBytes = counters.PeakPagefileUsage,
    };
}

}
