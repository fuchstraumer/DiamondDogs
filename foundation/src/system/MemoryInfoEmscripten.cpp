#include "system/MemoryInfo.hpp"
#include <cstdint>
#include <emscripten/heap.h>
#include <optional>

namespace foundation::system
{

std::optional<SystemMemory> QuerySystemMemory() noexcept
{
    // the heap is all that a page can use, and it never shrinks
    const uint64_t limit = emscripten_get_heap_max();
    const uint64_t available = limit - emscripten_get_heap_size();

    return SystemMemory
    {
        .TotalRamBytes = limit,
        .AvailableRamBytes = available,
        .CommitLimitBytes = limit,
        .AvailableCommitBytes = available,
    };
}

std::optional<ProcessMemory> QueryProcessMemory() noexcept
{
    const uint64_t used = emscripten_get_heap_size();

    return ProcessMemory
    {
        .ResidentBytes = used,
        .CommittedBytes = used,
        .PeakCommittedBytes = used,
    };
}

}
