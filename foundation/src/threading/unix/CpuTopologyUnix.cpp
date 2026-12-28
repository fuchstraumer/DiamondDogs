#include "threading/CpuTopology.hpp"
#include <algorithm>
#include <cstdint>
#include <fstream>
#include <limits>
#include <span>
#include <string>
#include <unistd.h>
#include <vector>

#if defined(__linux__)
    #include <pthread.h>
    #include <sched.h>
#endif

namespace foundation::threading
{
namespace
{
    struct UnixCpuEntry
    {
        uint32_t CpuId;
        uint64_t CoreKey;
        uint64_t PerfScore;
    };

    bool ReadUint64File(const std::string& path, uint64_t& out_value) noexcept;
    bool QueryCurrentThreadAffinity(std::vector<uint32_t>& out_ids) noexcept;
}

CpuTopology CpuTopology::Query(PhysicalCoresOnly physical_only)
{
    CpuTopology topology{};

    if (physical_only == PhysicalCoresOnly::Invalid)
    {
        return topology;
    }

    const long cpuCountLong = sysconf(_SC_NPROCESSORS_ONLN);

    if (cpuCountLong <= 0)
    {
        return topology;
    }

    const uint32_t cpuCount = static_cast<uint32_t>(cpuCountLong);
    std::vector<UnixCpuEntry> entries;
    entries.reserve(static_cast<size_t>(cpuCount));

    uint64_t minScore = std::numeric_limits<uint64_t>::max();
    uint64_t maxScore = 0u;

    for (uint32_t cpu = 0u; cpu < cpuCount; ++cpu)
    {
        uint64_t packageId = 0u;
        uint64_t coreId = static_cast<uint64_t>(cpu);
        uint64_t score = 0u;

#if defined(__linux__)
        const std::string base = "/sys/devices/system/cpu/cpu" + std::to_string(cpu);
        ReadUint64File(base + "/topology/physical_package_id", packageId);
        ReadUint64File(base + "/topology/core_id", coreId);

        if (!ReadUint64File(base + "/cpu_capacity", score))
        {
            ReadUint64File(base + "/cpufreq/cpuinfo_max_freq", score);
        }
#endif

        const uint64_t coreKey = (packageId << 32u) | (coreId & 0xffffffffu);
        entries.push_back(UnixCpuEntry{ cpu, coreKey, score });
        minScore = std::min(minScore, score);
        maxScore = std::max(maxScore, score);
    }

    const bool filterPhysical = (physical_only == PhysicalCoresOnly::True);
    const bool isHybrid = (maxScore > minScore && maxScore > 0u);
    std::vector<uint64_t> seenCores;

    if (filterPhysical)
    {
        seenCores.reserve(entries.size());
    }

    topology.performanceCores.reserve(entries.size());
    topology.efficiencyCores.reserve(entries.size());

    for (const UnixCpuEntry& entry : entries)
    {
        if (filterPhysical)
        {
            if (std::ranges::find(seenCores, entry.CoreKey) != seenCores.end())
            {
                continue;
            }

            seenCores.push_back(entry.CoreKey);
        }

        if (!isHybrid || entry.PerfScore == maxScore)
        {
            topology.performanceCores.push_back(entry.CpuId);
        }
        else
        {
            topology.efficiencyCores.push_back(entry.CpuId);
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
#if defined(__linux__)
    if (cpu_id >= static_cast<uint32_t>(CPU_SETSIZE))
    {
        return false;
    }

    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(static_cast<int>(cpu_id), &set);
    return pthread_setaffinity_np(pthread_self(), sizeof(cpu_set_t), &set) == 0;
#else
    (void)cpu_id;
    return false;
#endif
}

bool PinCurrentThread(std::span<const uint32_t> cpu_ids) noexcept
{
#if defined(__linux__)
    if (cpu_ids.empty())
    {
        return false;
    }

    cpu_set_t set;
    CPU_ZERO(&set);

    for (const uint32_t cpuId : cpu_ids)
    {
        if (cpuId >= static_cast<uint32_t>(CPU_SETSIZE))
        {
            return false;
        }

        CPU_SET(static_cast<int>(cpuId), &set);
    }

    return pthread_setaffinity_np(pthread_self(), sizeof(cpu_set_t), &set) == 0;
#else
    (void)cpu_ids;
    return false;
#endif
}

ScopedThreadPin::ScopedThreadPin(uint32_t cpu_id) noexcept
{
    if (!QueryCurrentThreadAffinity(previousCpuIds))
    {
        return;
    }

    pinned = PinCurrentThread(cpu_id);
}

ScopedThreadPin::ScopedThreadPin(std::span<const uint32_t> cpu_ids) noexcept
{
    if (!QueryCurrentThreadAffinity(previousCpuIds))
    {
        return;
    }

    pinned = PinCurrentThread(cpu_ids);
}

ScopedThreadPin::~ScopedThreadPin() noexcept
{
    if (!pinned || previousCpuIds.empty())
    {
        return;
    }

    (void)PinCurrentThread(std::span<const uint32_t>(previousCpuIds));
}

namespace
{

    bool ReadUint64File(const std::string& path, uint64_t& out_value) noexcept
    {
        std::ifstream file(path);

        if (!file.is_open())
        {
            return false;
        }

        uint64_t value = 0u;

        if (!(file >> value))
        {
            return false;
        }

        out_value = value;
        return true;
    }

    bool QueryCurrentThreadAffinity(std::vector<uint32_t>& out_ids) noexcept
    {
        out_ids.clear();
#if defined(__linux__)
        cpu_set_t set;
        CPU_ZERO(&set);

        if (pthread_getaffinity_np(pthread_self(), sizeof(cpu_set_t), &set) != 0)
        {
            return false;
        }

        for (uint32_t cpu = 0u; cpu < static_cast<uint32_t>(CPU_SETSIZE); ++cpu)
        {
            if (CPU_ISSET(static_cast<int>(cpu), &set))
            {
                out_ids.push_back(cpu);
            }
        }

        return !out_ids.empty();
#else
        return false;
#endif
    }

}

}
