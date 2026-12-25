#include "threading/CpuTopology.hpp"
#include <cstdint>
#include <span>

namespace foundation::threading
{

std::span<const uint32_t> CpuTopology::PerformanceCores() const noexcept
{
    return performanceCores;
}

std::span<const uint32_t> CpuTopology::EfficiencyCores() const noexcept
{
    return efficiencyCores;
}

std::span<const uint32_t> CpuTopology::AllCores() const noexcept
{
    return allCores;
}

bool CpuTopology::IsHybrid() const noexcept
{
    return !efficiencyCores.empty();
}

bool ScopedThreadPin::IsPinned() const noexcept
{
    return pinned;
}

}
