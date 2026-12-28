#include <gtest/gtest.h>

#include "async/Scheduler.hpp"
#include "async/Task.hpp"
#include "async/WorkerThreads.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <numeric>
#include <thread>
#include <vector>

using foundation::Scheduler;
using foundation::Task;
using foundation::WorkerThreads;

namespace
{
    constexpr std::chrono::seconds k_Timeout{ 20 };

    // Ticks until every root has finished. False on a timeout.
    bool TickUntilIdle(Scheduler& scheduler);

    struct RunRecord
    {
        std::thread::id RanOn;
        std::thread::id ResumedOn;
        int32_t Value{ 0 };
    };

    Task<void> RunOnce(WorkerThreads& workers, RunRecord& record);
    Task<void> WaitForGate(WorkerThreads& workers, std::atomic<bool>& gate, bool& finished);
    Task<void> AppendInOrder(WorkerThreads& workers, std::vector<int32_t>& order, int32_t value);
    Task<void> AddOne(WorkerThreads& workers, std::atomic<int64_t>& sum, std::vector<int32_t>& resumed, int32_t index);
    Task<void> ReturnMoveOnly(WorkerThreads& workers, std::unique_ptr<int32_t>& result);
    Task<void> RunInARow(WorkerThreads& workers, int32_t count, int64_t& sum);
}

TEST(WorkerThreadsTest, WorkRunsOnAWorkerAndTheCoroutineResumesOnTheOwnerThread)
{
    Scheduler scheduler;
    WorkerThreads workers{ scheduler, 1 };
    RunRecord record;

    scheduler.Spawn(RunOnce(workers, record));
    ASSERT_TRUE(TickUntilIdle(scheduler));

    EXPECT_EQ(record.Value, 7);
    EXPECT_NE(record.RanOn, std::thread::id{});
    EXPECT_NE(record.RanOn, std::this_thread::get_id());
    EXPECT_EQ(record.ResumedOn, std::this_thread::get_id());
}

TEST(WorkerThreadsTest, ATickReturnsWhileTheWorkStillRuns)
{
    Scheduler scheduler;
    WorkerThreads workers{ scheduler, 1 };
    std::atomic<bool> gate{ false };
    bool finished = false;

    scheduler.Spawn(WaitForGate(workers, gate, finished));

    // the work waits for the gate, which only this thread opens: a Tick that waited for the work would never return
    for (int32_t tick = 0; tick < 10; ++tick)
    {
        scheduler.Tick();
    }

    EXPECT_FALSE(finished);
    EXPECT_EQ(workers.UnfinishedCount(), 1);

    gate.store(true, std::memory_order_release);
    gate.notify_all();
    ASSERT_TRUE(TickUntilIdle(scheduler));

    EXPECT_TRUE(finished);
    EXPECT_EQ(workers.UnfinishedCount(), 0);
}

TEST(WorkerThreadsTest, OneWorkerRunsWorkInTheOrderOfTheCalls)
{
    constexpr int32_t k_Jobs = 100;
    Scheduler scheduler;
    WorkerThreads workers{ scheduler, 1 };
    // only the one worker writes it, and this thread reads it after the last job
    std::vector<int32_t> order;

    for (int32_t index = 0; index < k_Jobs; ++index)
    {
        scheduler.Spawn(AppendInOrder(workers, order, index));
    }

    ASSERT_TRUE(TickUntilIdle(scheduler));

    std::vector<int32_t> expected(k_Jobs);
    std::iota(expected.begin(), expected.end(), 0);
    EXPECT_EQ(order, expected);
}

TEST(WorkerThreadsTest, MoreJobsThanTheQueueHoldsAllRunOnce)
{
    constexpr int32_t k_Jobs = 5000;
    Scheduler scheduler;
    WorkerThreads workers{ scheduler, 4 };
    std::atomic<int64_t> sum{ 0 };
    std::vector<int32_t> resumed(k_Jobs, 0);

    for (int32_t index = 0; index < k_Jobs; ++index)
    {
        scheduler.Spawn(AddOne(workers, sum, resumed, index));
    }

    ASSERT_TRUE(TickUntilIdle(scheduler));

    EXPECT_EQ(sum.load(), k_Jobs);
    EXPECT_EQ(resumed, std::vector<int32_t>(k_Jobs, 1));
}

TEST(WorkerThreadsTest, FourWorkersRunFourJobsAtOnce)
{
    constexpr int32_t k_Workers = 4;
    Scheduler scheduler;
    WorkerThreads workers{ scheduler, k_Workers };
    std::atomic<int32_t> arrived{ 0 };
    int32_t finished = 0;

    // each job waits until all four have started, so fewer than four threads would never finish them
    const auto meet = [](WorkerThreads& lanes, std::atomic<int32_t>& arrivals, int32_t& done) -> Task<void>
    {
        const auto waitForAll = [&arrivals]
        {
            arrivals.fetch_add(1);
            arrivals.notify_all();

            for (int32_t seen = arrivals.load(); seen < k_Workers; seen = arrivals.load())
            {
                arrivals.wait(seen);
            }
        };

        co_await lanes.Run(waitForAll);
        ++done;
    };

    for (int32_t index = 0; index < k_Workers; ++index)
    {
        scheduler.Spawn(meet(workers, arrived, finished));
    }

    const bool idle = TickUntilIdle(scheduler);

    if (!idle)
    {
        // let the jobs go, so that a failure ends the test and does not hang it
        arrived.store(k_Workers);
        arrived.notify_all();
        ASSERT_TRUE(TickUntilIdle(scheduler));
    }

    EXPECT_TRUE(idle);
    EXPECT_EQ(finished, k_Workers);
}

TEST(WorkerThreadsTest, AMoveOnlyResultComesBack)
{
    Scheduler scheduler;
    WorkerThreads workers{ scheduler, 2 };
    std::unique_ptr<int32_t> result;

    scheduler.Spawn(ReturnMoveOnly(workers, result));
    ASSERT_TRUE(TickUntilIdle(scheduler));

    ASSERT_NE(result, nullptr);
    EXPECT_EQ(*result, 11);
}

TEST(WorkerThreadsTest, ManyShortLivesOfTheThreadsEndCleanly)
{
    // the frame of each job dies right after the worker's last store, and the threads end right after that
    for (int32_t life = 0; life < 200; ++life)
    {
        Scheduler scheduler;
        WorkerThreads workers{ scheduler, 3 };
        int64_t sum = 0;

        scheduler.Spawn(RunInARow(workers, 5, sum));
        ASSERT_TRUE(TickUntilIdle(scheduler));
        ASSERT_EQ(sum, 10);
    }
}

TEST(WorkerThreadsTest, ThreadsThatNeverGotWorkEnd)
{
    Scheduler scheduler;
    const WorkerThreads workers{ scheduler, 8 };

    EXPECT_EQ(workers.ThreadCount(), 8);
}

namespace
{
    bool TickUntilIdle(Scheduler& scheduler)
    {
        const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + k_Timeout;

        while (!scheduler.Idle())
        {
            if (std::chrono::steady_clock::now() > deadline)
            {
                return false;
            }

            scheduler.Tick();
            std::this_thread::yield();
        }

        return true;
    }

    Task<void> RunOnce(WorkerThreads& workers, RunRecord& record)
    {
        const auto work = [&record]
        {
            record.RanOn = std::this_thread::get_id();
            return 7;
        };

        record.Value = co_await workers.Run(work);
        record.ResumedOn = std::this_thread::get_id();
    }

    Task<void> WaitForGate(WorkerThreads& workers, std::atomic<bool>& gate, bool& finished)
    {
        const auto work = [&gate]
        {
            gate.wait(false, std::memory_order_acquire);
        };

        co_await workers.Run(work);
        finished = true;
    }

    Task<void> AppendInOrder(WorkerThreads& workers, std::vector<int32_t>& order, int32_t value)
    {
        const auto work = [&order, value]
        {
            order.push_back(value);
        };

        co_await workers.Run(work);
    }

    Task<void> AddOne(WorkerThreads& workers, std::atomic<int64_t>& sum, std::vector<int32_t>& resumed, int32_t index)
    {
        const auto work = [&sum]
        {
            sum.fetch_add(1, std::memory_order_relaxed);
        };

        co_await workers.Run(work);
        ++resumed[static_cast<size_t>(index)];
    }

    Task<void> ReturnMoveOnly(WorkerThreads& workers, std::unique_ptr<int32_t>& result)
    {
        const auto work = []
        {
            return std::make_unique<int32_t>(11);
        };

        result = co_await workers.Run(work);
    }

    Task<void> RunInARow(WorkerThreads& workers, int32_t count, int64_t& sum)
    {
        for (int32_t index = 0; index < count; ++index)
        {
            const auto work = [index]
            {
                return index;
            };

            sum += co_await workers.Run(work);
        }
    }
}
