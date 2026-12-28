#include "system/MemoryInfo.hpp"
#include <gtest/gtest.h>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

using foundation::system::ProcessMemory;
using foundation::system::QueryProcessMemory;
using foundation::system::QuerySystemMemory;
using foundation::system::SystemMemory;

namespace
{
    constexpr uint64_t k_Gigabyte = 1ull << 30;
    constexpr size_t k_BlockBytes = size_t{ 256 } << 20;
}

TEST(MemoryInfoTest, TheMachineHasMoreMemoryThanIsAvailable)
{
    const std::optional<SystemMemory> memory = QuerySystemMemory();
    ASSERT_TRUE(memory.has_value());

    EXPECT_GE(memory->TotalRamBytes, k_Gigabyte);
    EXPECT_GT(memory->AvailableRamBytes, 0u);
    EXPECT_LT(memory->AvailableRamBytes, memory->TotalRamBytes);
    // the limit is RAM plus the page file. a swap of the two pairs would fail here
    EXPECT_GE(memory->CommitLimitBytes, memory->TotalRamBytes);
    EXPECT_LT(memory->AvailableCommitBytes, memory->CommitLimitBytes);
}

TEST(MemoryInfoTest, TheProcessNumbersFollowAnAllocation)
{
    const std::optional<ProcessMemory> before = QueryProcessMemory();
    ASSERT_TRUE(before.has_value());
    std::optional<ProcessMemory> during;

    {
        const std::vector<std::byte> block(k_BlockBytes, std::byte{ 1 });
        during = QueryProcessMemory();
        ASSERT_EQ(block.back(), std::byte{ 1 });
    }

    ASSERT_TRUE(during.has_value());
    EXPECT_GE(during->CommittedBytes, before->CommittedBytes + k_BlockBytes);
    EXPECT_GE(during->ResidentBytes, before->ResidentBytes + k_BlockBytes / 2);
    EXPECT_GE(during->PeakCommittedBytes, during->CommittedBytes);
}
