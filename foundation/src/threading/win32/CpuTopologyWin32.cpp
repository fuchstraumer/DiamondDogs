#include "threading/CpuTopology.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#undef WIN32_LEAN_AND_MEAN

namespace foundation::threading
{

namespace
{
    struct CpuEntry
    {
        uint32_t Id;
        uint32_t GroupAndCoreKey;
        uint8_t EfficiencyClass;
    };

    bool QueryCurrentThreadCpuSets(std::vector<uint32_t>& out_ids) noexcept;
}

CpuTopology CpuTopology::Query(PhysicalCoresOnly physical_only)
{
    CpuTopology topology{};

    if (physical_only == PhysicalCoresOnly::Invalid)
    {
        return topology;
    }

    ULONG requiredBytes = 0;
    GetSystemCpuSetInformation(nullptr, 0, &requiredBytes, GetCurrentProcess(), 0);

    if (requiredBytes == 0)
    {
        return topology;
    }

    std::vector<std::byte> buffer(static_cast<size_t>(requiredBytes));
    const BOOL ok = GetSystemCpuSetInformation(reinterpret_cast<PSYSTEM_CPU_SET_INFORMATION>(buffer.data()),
                                               requiredBytes,
                                               &requiredBytes,
                                               GetCurrentProcess(),
                                               0);

    if (ok == FALSE)
    {
        return topology;
    }

    std::vector<CpuEntry> entries;
    uint8_t minEfficiency = 255u;
    uint8_t maxEfficiency = 0u;
    size_t offset = 0u;

    while (offset < static_cast<size_t>(requiredBytes))
    {
        const auto* info = reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION*>(buffer.data() + offset);

        if (info->Size == 0u)
        {
            break;
        }

        if (info->Type == CpuSetInformation)
        {
            const auto& set = info->CpuSet;
            const uint32_t key = (static_cast<uint32_t>(set.Group) << 16u) | static_cast<uint32_t>(set.CoreIndex);
            entries.push_back(CpuEntry{ set.Id, key, set.EfficiencyClass });
            minEfficiency = std::min(minEfficiency, set.EfficiencyClass);
            maxEfficiency = std::max(maxEfficiency, set.EfficiencyClass);
        }

        offset += static_cast<size_t>(info->Size);
    }

    if (entries.empty())
    {
        return topology;
    }

    const bool filterPhysical = (physical_only == PhysicalCoresOnly::True);
    const bool isHybrid = (maxEfficiency > minEfficiency);
    std::vector<uint32_t> seenCores;

    if (filterPhysical)
    {
        seenCores.reserve(entries.size());
    }

    topology.performanceCores.reserve(entries.size());
    topology.efficiencyCores.reserve(entries.size());

    for (const CpuEntry& entry : entries)
    {
        if (filterPhysical)
        {
            if (std::ranges::find(seenCores, entry.GroupAndCoreKey) != seenCores.end())
            {
                continue;
            }

            seenCores.push_back(entry.GroupAndCoreKey);
        }

        if (!isHybrid || entry.EfficiencyClass == maxEfficiency)
        {
            topology.performanceCores.push_back(entry.Id);
        }
        else
        {
            topology.efficiencyCores.push_back(entry.Id);
        }
    }

    topology.allCores.reserve(topology.performanceCores.size() + topology.efficiencyCores.size());
    topology.allCores.insert(topology.allCores.end(),
                             topology.performanceCores.begin(),
                             topology.performanceCores.end());
    topology.allCores.insert(topology.allCores.end(),
                             topology.efficiencyCores.begin(),
                             topology.efficiencyCores.end());

    return topology;
}

bool PinCurrentThread(uint32_t cpu_id) noexcept
{
    const ULONG id = static_cast<ULONG>(cpu_id);
    return SetThreadSelectedCpuSets(GetCurrentThread(), &id, 1u) != FALSE;
}

bool PinCurrentThread(std::span<const uint32_t> cpu_ids) noexcept
{
    if (cpu_ids.empty())
    {
        return false;
    }

    static_assert(sizeof(ULONG) == sizeof(uint32_t));
    return SetThreadSelectedCpuSets(GetCurrentThread(),
                                    reinterpret_cast<const ULONG*>(cpu_ids.data()),
                                    static_cast<ULONG>(cpu_ids.size())) != FALSE;
}

ScopedThreadPin::ScopedThreadPin(uint32_t cpu_id) noexcept
{
    if (!QueryCurrentThreadCpuSets(previousCpuIds))
    {
        return;
    }

    pinned = PinCurrentThread(cpu_id);
}

ScopedThreadPin::ScopedThreadPin(std::span<const uint32_t> cpu_ids) noexcept
{
    if (!QueryCurrentThreadCpuSets(previousCpuIds))
    {
        return;
    }

    pinned = PinCurrentThread(cpu_ids);
}

ScopedThreadPin::~ScopedThreadPin() noexcept
{
    if (!pinned)
    {
        return;
    }

    if (previousCpuIds.empty())
    {
        SetThreadSelectedCpuSets(GetCurrentThread(), nullptr, 0u);
    }
    else
    {
        static_assert(sizeof(ULONG) == sizeof(uint32_t));
        SetThreadSelectedCpuSets(GetCurrentThread(),
                                 reinterpret_cast<const ULONG*>(previousCpuIds.data()),
                                 static_cast<ULONG>(previousCpuIds.size()));
    }
}

namespace
{

    bool QueryCurrentThreadCpuSets(std::vector<uint32_t>& out_ids) noexcept
    {
        ULONG requiredCount = 0u;
        const HANDLE thread = GetCurrentThread();
        const BOOL firstOk = GetThreadSelectedCpuSets(thread, nullptr, 0u, &requiredCount);

        if (requiredCount == 0u)
        {
            out_ids.clear();
            return firstOk != FALSE || GetLastError() == ERROR_SUCCESS;
        }

        out_ids.resize(static_cast<size_t>(requiredCount));
        static_assert(sizeof(ULONG) == sizeof(uint32_t));
        return GetThreadSelectedCpuSets(thread,
                                        reinterpret_cast<ULONG*>(out_ids.data()),
                                        requiredCount,
                                        &requiredCount) != FALSE;
    }
    
}

}
