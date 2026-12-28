#include "threading/CpuTopology.hpp"
#include <gtest/gtest.h>
#include <cstdint>
#include <thread>

namespace foundation::threading
{
TEST(CpuTopologyTest, InvalidToggleReturnsEmpty)
{
    const CpuTopology topology = CpuTopology::Query(CpuTopology::PhysicalCoresOnly::Invalid);
    EXPECT_TRUE(topology.PerformanceCores().empty());
    EXPECT_TRUE(topology.EfficiencyCores().empty());
    EXPECT_TRUE(topology.AllCores().empty());
    EXPECT_FALSE(topology.IsHybrid());
}

TEST(CpuTopologyTest, QueryReturnsNonEmptyConsistentCounts)
{
    const CpuTopology physical = CpuTopology::Query(CpuTopology::PhysicalCoresOnly::True);
    const CpuTopology logical = CpuTopology::Query(CpuTopology::PhysicalCoresOnly::False);

    EXPECT_FALSE(physical.PerformanceCores().empty());
    EXPECT_FALSE(logical.PerformanceCores().empty());
    EXPECT_EQ(physical.AllCores().size(),
              physical.PerformanceCores().size() + physical.EfficiencyCores().size());
    EXPECT_EQ(logical.AllCores().size(),
              logical.PerformanceCores().size() + logical.EfficiencyCores().size());
    EXPECT_LE(physical.AllCores().size(), logical.AllCores().size());
    EXPECT_EQ(physical.IsHybrid(), !physical.EfficiencyCores().empty());
    EXPECT_EQ(physical.IsHybrid(), logical.IsHybrid());
}

TEST(CpuTopologyTest, PinCurrentThreadAndScopedThreadPinWork)
{
    const CpuTopology topology = CpuTopology::Query(CpuTopology::PhysicalCoresOnly::True);
    ASSERT_FALSE(topology.PerformanceCores().empty());

    EXPECT_FALSE(PinCurrentThread(std::span<const uint32_t>{}));

    bool workerSinglePinned = false;
    bool workerSpanPinned = false;

    const auto runWorker = [&]()
    {
        {
            const ScopedThreadPin singlePin(topology.PerformanceCores()[0]);
            workerSinglePinned = singlePin.IsPinned();
        }

        {
            const ScopedThreadPin spanPin(topology.PerformanceCores());
            workerSpanPinned = spanPin.IsPinned();
        }
    };

    std::jthread worker(runWorker);
    worker.join();

    EXPECT_TRUE(workerSinglePinned);
    EXPECT_TRUE(workerSpanPinned);
}
}
