#include <gtest/gtest.h>
#include "CommandBuffer.hpp"
#include "CommandPool.hpp"
#include "Device.hpp"
#include "Fence.hpp"
#include "GpuTimers.hpp"
#include "QueryPool.hpp"
#include "Queue.hpp"
#include "RhiFlags.hpp"
#include "RhiResult.hpp"
#include "RhiSystem.hpp"
#include "RhiSystemStart.hpp"
#include "StartTestRhi.hpp"
#include "RhiTypes.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <optional>
#include <string_view>
#include <thread>
#include <vector>
#include <vulkan/vulkan_core.h>

namespace
{
    constexpr uint64_t k_TimeoutNs = 5'000'000'000ull;
    // large enough that a fill or copy takes measurable time
    constexpr VkDeviceSize k_BufferBytes = 16ull * 1024ull * 1024ull;

    struct TestBuffer
    {
        VkBuffer Buffer{ VK_NULL_HANDLE };
        VkDeviceMemory Memory{ VK_NULL_HANDLE };
        [[nodiscard]] rhi::BufferHandle Handle() const noexcept { return rhi::BufferHandle{ reinterpret_cast<uint64_t>(Buffer) }; }
    };
}

class GpuTimersTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        const test_rhi::Needs needs{};

        rhiSystem = std::make_unique<rhi::RhiSystem>();

        const rhi::RhiSystemResult started = test_rhi::StartTestRhi(*rhiSystem, "GpuTimersTest", rhi::ApiVersion::Vulkan13, rhi::ValidationLayers::WithSynchronization, needs);

        ASSERT_TRUE(started.Succeeded()) << started.Subject << ": " << started.Detail;
        device = rhiSystem->GetDevice();
        ASSERT_NE(device, nullptr);
        vkDevice = device->Handle().As<VkDevice>();
        graphicsFamily = device->GetQueueFamilyIndices().Graphics;
        graphicsPool = std::make_unique<rhi::CommandPool>(device->Handle(), rhi::CommandPool::Type::Graphics, graphicsFamily);
        ASSERT_TRUE(graphicsPool->AllocateCommandBuffers(2).IsSuccess());
    }

    void TearDown() override
    {
        if (device != nullptr)
        {
            device->WaitDeviceIdle();
        }

        for (const TestBuffer& buffer : buffers)
        {
            vkDestroyBuffer(vkDevice, buffer.Buffer, nullptr);
            vkFreeMemory(vkDevice, buffer.Memory, nullptr);
        }

        transferPool.reset();
        graphicsPool.reset();
        rhiSystem.reset();
    }

    const TestBuffer& createBuffer(VkBufferUsageFlags usage)
    {
        TestBuffer& buffer = buffers.emplace_back();
        const VkBufferCreateInfo bufferInfo{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, k_BufferBytes, usage, VK_SHARING_MODE_EXCLUSIVE, 0, nullptr };
        EXPECT_EQ(vkCreateBuffer(vkDevice, &bufferInfo, nullptr, &buffer.Buffer), VK_SUCCESS);
        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(vkDevice, buffer.Buffer, &requirements);
        const VkMemoryAllocateInfo allocInfo
        {
            VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            nullptr,
            requirements.size,
            device->GetMemoryTypeIndex(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
        };
        EXPECT_EQ(vkAllocateMemory(vkDevice, &allocInfo, nullptr, &buffer.Memory), VK_SUCCESS);
        EXPECT_EQ(vkBindBufferMemory(vkDevice, buffer.Buffer, buffer.Memory, 0), VK_SUCCESS);
        return buffer;
    }

    void submitAndWait(rhi::QueueHandle queue, const rhi::CommandBuffer& cmd)
    {
        rhi::Fence fence(device->Handle());
        const rhi::CommandBufferHandle handle = cmd.Handle();
        ASSERT_TRUE(rhi::QueueSubmit(queue, rhi::SubmitInfo{ {}, std::span{ &handle, 1 }, {} }, fence.Handle()).IsSuccess());
        ASSERT_TRUE(fence.Wait(k_TimeoutNs));
    }

    std::unique_ptr<rhi::RhiSystem> rhiSystem;
    rhi::Device* device{ nullptr };
    VkDevice vkDevice{ VK_NULL_HANDLE };
    uint32_t graphicsFamily{ ~0u };
    std::unique_ptr<rhi::CommandPool> graphicsPool;
    std::unique_ptr<rhi::CommandPool> transferPool;
    std::deque<TestBuffer> buffers;
};

// The query pool layer is in every configuration: two timestamps around a fill, read without waiting
TEST_F(GpuTimersTest, QueryPoolTimestampsAroundWork)
{
    const TestBuffer& target = createBuffer(VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    rhi::QueryPool pool(device->Handle(), rhi::QueryType::Timestamp, 2u);
    std::array<uint64_t, 2> ticks{};

    // nothing was written yet: the read reports that instead of blocking
    EXPECT_FALSE(pool.TryGetResults(0u, 2u, ticks));

    rhi::CommandBuffer cmd(graphicsPool->GetCommandBuffer(0));
    ASSERT_TRUE(cmd.Begin().IsSuccess());
    cmd.WriteTimestamp(rhi::PipelineStage::TopOfPipe, pool.Handle(), 0u);
    cmd.FillBuffer(target.Handle(), 0, rhi::k_WholeSize, 0x12345678u);
    cmd.WriteTimestamp(rhi::PipelineStage::AllCommands, pool.Handle(), 1u);
    ASSERT_TRUE(cmd.End().IsSuccess());
    submitAndWait(device->GetGeneralQueue(), cmd);

    ASSERT_TRUE(pool.TryGetResults(0u, 2u, ticks));
    EXPECT_GE(ticks[1], ticks[0]);

    // a host reset makes the queries unavailable again
    pool.Reset(0u, 2u);
    EXPECT_FALSE(pool.TryGetResults(0u, 2u, ticks));
}

#if RHI_GPU_TIMERS_ENABLED
TEST_F(GpuTimersTest, NestedScopesDepthsAndDroppedScopes)
{
    const TestBuffer& target = createBuffer(VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    rhi::GpuTimers timers(*device, rhi::GpuTimersCreateInfo{ graphicsFamily, 2u, 2u });
    ASSERT_TRUE(timers.Active()) << timers.InactiveReason();

    rhi::CommandBuffer cmd(graphicsPool->GetCommandBuffer(0));
    ASSERT_TRUE(cmd.Begin().IsSuccess());

    {
        rhi::GpuTimerBlock block(timers, cmd, 7u);
        ASSERT_TRUE(block.Active());
        rhi::ScopedGpuTimer outer(block, "outer");
        cmd.FillBuffer(target.Handle(), 0, rhi::k_WholeSize, 1u);

        {
            rhi::ScopedGpuTimer inner(block, "inner");
            const rhi::GlobalBarrier fillToFill{ rhi::PipelineStage::Clear, rhi::Access::TransferWrite, rhi::PipelineStage::Clear, rhi::Access::TransferWrite };
            cmd.Barrier(rhi::DependencyInfo{ std::span{ &fillToFill, 1 }, {}, {} });
            cmd.FillBuffer(target.Handle(), 0, rhi::k_WholeSize, 2u);
        }

        // MaxScopesPerBlock is 2, so this one records nothing and is counted
        rhi::ScopedGpuTimer dropped(block, "dropped");
    }

    ASSERT_TRUE(cmd.End().IsSuccess());

    // submission 7 has not finished yet, so Collect leaves its block alone, and does not wait
    timers.Collect(7u);
    EXPECT_FALSE(timers.Latest().has_value());

    submitAndWait(device->GetGeneralQueue(), cmd);
    timers.Collect(8u);
    const std::optional<rhi::GpuTimingBlock> latest = timers.Latest();
    ASSERT_TRUE(latest.has_value());
    EXPECT_EQ(latest->Submission, 7u);
    EXPECT_EQ(latest->DroppedScopes, 1u);
    ASSERT_EQ(latest->Timings.size(), 2u);

    const rhi::GpuTiming& outerTiming = latest->Timings[0];
    const rhi::GpuTiming& innerTiming = latest->Timings[1];
    EXPECT_EQ(outerTiming.Hash, rhi::HashGpuTimerName("outer"));
    EXPECT_EQ(innerTiming.Hash, rhi::HashGpuTimerName("inner"));
    EXPECT_EQ(outerTiming.Depth, 0u);
    EXPECT_EQ(innerTiming.Depth, 1u);
    EXPECT_GT(innerTiming.Nanoseconds, 0.0);
    EXPECT_GE(outerTiming.Nanoseconds, innerTiming.Nanoseconds);
    EXPECT_EQ(timers.Name(outerTiming.Hash), "outer");
    EXPECT_EQ(timers.Name(rhi::HashGpuTimerName("never opened")), "");

    ASSERT_TRUE(timers.Find("inner").has_value());
    EXPECT_DOUBLE_EQ(*timers.Find("inner"), innerTiming.Nanoseconds);
    EXPECT_FALSE(timers.Find("dropped").has_value());

    // busy time is the depth 0 scopes only, and taking it clears it
    EXPECT_DOUBLE_EQ(timers.TakeBusyNanoseconds(), outerTiming.Nanoseconds);
    EXPECT_DOUBLE_EQ(timers.TakeBusyNanoseconds(), 0.0);
    EXPECT_EQ(timers.TakeCompleted().size(), 1u);
    EXPECT_TRUE(timers.TakeCompleted().empty());
}

// A frame loop that hashes once and takes into a kept vector: the results match the name path, and after the first
// frame neither the taken blocks nor Latest() get new Timings storage
TEST_F(GpuTimersTest, PrehashedScopesAndTakeIntoKeptVectorReuseStorage)
{
    const TestBuffer& target = createBuffer(VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    rhi::GpuTimers timers(*device, rhi::GpuTimersCreateInfo{ graphicsFamily, 2u, 4u });
    ASSERT_TRUE(timers.Active()) << timers.InactiveReason();

    constexpr std::string_view k_Fill = "prehashed fill";
    constexpr uint64_t k_FillHash = rhi::HashGpuTimerName(k_Fill);
    constexpr uint32_t k_Frames = 4u;
    std::vector<rhi::GpuTimingBlock> taken;
    const rhi::GpuTiming* firstStorage = nullptr;

    for (uint32_t frame = 0; frame < k_Frames; ++frame)
    {
        // the last frame's submit has finished, so the pool may be reset
        ASSERT_TRUE(graphicsPool->Reset().IsSuccess());
        rhi::CommandBuffer cmd(graphicsPool->GetCommandBuffer(0));
        ASSERT_TRUE(cmd.Begin().IsSuccess());

        {
            rhi::GpuTimerBlock block(timers, cmd, frame);
            ASSERT_TRUE(block.Active());
            rhi::ScopedGpuTimer fill(block, k_FillHash, k_Fill);
            cmd.FillBuffer(target.Handle(), 0, rhi::k_WholeSize, frame);

            {
                rhi::ScopedGpuTimer named(block, "named");
                const rhi::GlobalBarrier fillToFill{ rhi::PipelineStage::Clear, rhi::Access::TransferWrite, rhi::PipelineStage::Clear, rhi::Access::TransferWrite };
                cmd.Barrier(rhi::DependencyInfo{ std::span{ &fillToFill, 1 }, {}, {} });
                cmd.FillBuffer(target.Handle(), 0, rhi::k_WholeSize, frame + 1u);
            }

        }

        ASSERT_TRUE(cmd.End().IsSuccess());
        submitAndWait(device->GetGeneralQueue(), cmd);
        timers.Collect(frame + 1u);
        timers.TakeCompleted(taken);

        ASSERT_EQ(taken.size(), 1u);
        const rhi::GpuTimingBlock& result = taken.front();
        EXPECT_EQ(result.Submission, frame);
        ASSERT_EQ(result.Timings.size(), 2u);
        EXPECT_EQ(result.Timings[0].Hash, k_FillHash);
        EXPECT_EQ(result.Timings[0].Depth, 0u);
        EXPECT_EQ(result.Timings[1].Hash, rhi::HashGpuTimerName("named"));
        EXPECT_EQ(result.Timings[1].Depth, 1u);
        EXPECT_GT(result.Timings[1].Nanoseconds, 0.0);
        EXPECT_DOUBLE_EQ(result.TopLevelNanoseconds, result.Timings[0].Nanoseconds);
        EXPECT_EQ(timers.Name(k_FillHash), k_Fill);

        // Latest() and the taken block hold the same values
        const std::optional<rhi::GpuTimingBlock> latest = timers.Latest();
        ASSERT_TRUE(latest.has_value());
        EXPECT_EQ(latest->Submission, frame);
        ASSERT_EQ(latest->Timings.size(), 2u);
        EXPECT_DOUBLE_EQ(latest->Timings[0].Nanoseconds, result.Timings[0].Nanoseconds);
        ASSERT_TRUE(timers.Find(k_FillHash).has_value());
        EXPECT_DOUBLE_EQ(*timers.Find(k_Fill), result.Timings[0].Nanoseconds);

        // two buffers swap between `taken` and the ring each frame, so frame 2 sees frame 0's storage again
        if (frame == 0u)
        {
            firstStorage = result.Timings.data();
        }

        if (frame == 2u)
        {
            EXPECT_EQ(result.Timings.data(), firstStorage);
        }

    }

    timers.TakeCompleted(taken);
    EXPECT_TRUE(taken.empty());
}

TEST_F(GpuTimersTest, BlocksRunOutWhilePendingAndComeBackAfterCollect)
{
    const TestBuffer& target = createBuffer(VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    rhi::GpuTimers timers(*device, rhi::GpuTimersCreateInfo{ graphicsFamily, 1u, 4u });
    ASSERT_TRUE(timers.Active()) << timers.InactiveReason();

    rhi::CommandBuffer first(graphicsPool->GetCommandBuffer(0));
    rhi::CommandBuffer second(graphicsPool->GetCommandBuffer(1));
    ASSERT_TRUE(first.Begin().IsSuccess());

    {
        rhi::GpuTimerBlock block(timers, first, 1u);
        ASSERT_TRUE(block.Active());
        rhi::ScopedGpuTimer scope(block, "first");
        first.FillBuffer(target.Handle(), 0, rhi::k_WholeSize, 1u);
    }

    ASSERT_TRUE(first.End().IsSuccess());

    // the only block is pending until its results are collected
    ASSERT_TRUE(second.Begin().IsSuccess());

    {
        rhi::GpuTimerBlock block(timers, second, 2u);
        EXPECT_FALSE(block.Active());
        rhi::ScopedGpuTimer scope(block, "second");
    }

    ASSERT_TRUE(second.End().IsSuccess());
    EXPECT_EQ(timers.DroppedBlocks(), 1u);

    submitAndWait(device->GetGeneralQueue(), first);
    timers.Collect(2u);
    ASSERT_TRUE(timers.Latest().has_value());
    EXPECT_EQ(timers.Latest()->Submission, 1u);

    // collected, so the block is free again
    ASSERT_TRUE(graphicsPool->Reset().IsSuccess());
    rhi::CommandBuffer again(graphicsPool->GetCommandBuffer(0));
    ASSERT_TRUE(again.Begin().IsSuccess());

    {
        rhi::GpuTimerBlock block(timers, again, 3u);
        EXPECT_TRUE(block.Active());
        rhi::ScopedGpuTimer scope(block, "again");
        again.FillBuffer(target.Handle(), 0, rhi::k_WholeSize, 3u);
    }

    ASSERT_TRUE(again.End().IsSuccess());
    submitAndWait(device->GetGeneralQueue(), again);
    timers.Collect(4u);
    EXPECT_EQ(timers.Latest()->Submission, 3u);
}

// A block whose command buffer is never submitted can't be read, but once its submission value is completed it is
// freed, so a skipped frame doesn't leak a block
TEST_F(GpuTimersTest, UnsubmittedBlockIsLostAndFreed)
{
    rhi::GpuTimers timers(*device, rhi::GpuTimersCreateInfo{ graphicsFamily, 1u, 4u });
    ASSERT_TRUE(timers.Active()) << timers.InactiveReason();

    rhi::CommandBuffer skipped(graphicsPool->GetCommandBuffer(0));
    ASSERT_TRUE(skipped.Begin().IsSuccess());

    {
        rhi::GpuTimerBlock block(timers, skipped, 0u);
        ASSERT_TRUE(block.Active());
        rhi::ScopedGpuTimer scope(block, "never submitted");
    }

    ASSERT_TRUE(skipped.End().IsSuccess());
    timers.Collect(1u);
    EXPECT_EQ(timers.LostBlocks(), 1u);
    EXPECT_FALSE(timers.Latest().has_value());

    rhi::CommandBuffer next(graphicsPool->GetCommandBuffer(1));
    ASSERT_TRUE(next.Begin().IsSuccess());

    {
        rhi::GpuTimerBlock block(timers, next, 1u);
        EXPECT_TRUE(block.Active());
    }

    ASSERT_TRUE(next.End().IsSuccess());
}

// Four threads record their own blocks at the same time, with no lock in GpuTimers; one coalesce step collects them
TEST_F(GpuTimersTest, ThreadsRecordBlocksAtOnce)
{
    constexpr uint32_t k_Threads = 4u;
    constexpr uint32_t k_ScopesPerThread = 8u;
    constexpr VkDeviceSize k_Chunk = k_BufferBytes / k_ScopesPerThread;
    constexpr std::array<std::string_view, k_ScopesPerThread> k_Names{ "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7" };
    rhi::GpuTimers timers(*device, rhi::GpuTimersCreateInfo{ graphicsFamily, k_Threads, k_ScopesPerThread });
    ASSERT_TRUE(timers.Active()) << timers.InactiveReason();

    // command pools are externally synchronized, so each thread gets its own, and its own buffer
    std::vector<std::unique_ptr<rhi::CommandPool>> pools;
    std::vector<const TestBuffer*> targets;

    for (uint32_t thread = 0; thread < k_Threads; ++thread)
    {
        pools.push_back(std::make_unique<rhi::CommandPool>(device->Handle(), rhi::CommandPool::Type::Graphics, graphicsFamily));
        ASSERT_TRUE(pools.back()->AllocateCommandBuffers(1).IsSuccess());
        targets.push_back(&createBuffer(VK_BUFFER_USAGE_TRANSFER_DST_BIT));
    }

    std::array<bool, k_Threads> recorded{};
    std::vector<std::thread> threads;

    for (uint32_t thread = 0; thread < k_Threads; ++thread)
    {
        threads.emplace_back([&, thread]()
        {
            rhi::CommandBuffer cmd(pools[thread]->GetCommandBuffer(0));
            recorded[thread] = cmd.Begin().IsSuccess();

            {
                rhi::GpuTimerBlock block(timers, cmd, thread);
                recorded[thread] = recorded[thread] && block.Active();

                // each scope fills its own chunk, so the fills need no barriers between them
                for (uint32_t scope = 0; scope < k_ScopesPerThread; ++scope)
                {
                    rhi::ScopedGpuTimer timer(block, k_Names[scope]);
                    cmd.FillBuffer(targets[thread]->Handle(), scope * k_Chunk, k_Chunk, scope);
                }
            }

            recorded[thread] = cmd.End().IsSuccess() && recorded[thread];
        });
    }

    for (std::thread& thread : threads)
    {
        thread.join();
    }

    std::vector<rhi::CommandBufferHandle> handles;

    for (uint32_t thread = 0; thread < k_Threads; ++thread)
    {
        ASSERT_TRUE(recorded[thread]) << "thread " << thread;
        handles.push_back(pools[thread]->GetCommandBuffer(0));
    }

    rhi::Fence fence(device->Handle());
    ASSERT_TRUE(rhi::QueueSubmit(device->GetGeneralQueue(), rhi::SubmitInfo{ {}, handles, {} }, fence.Handle()).IsSuccess());
    ASSERT_TRUE(fence.Wait(k_TimeoutNs));

    // each thread used its index as the submission value, and the one submit finished all of them
    timers.Collect(k_Threads);
    const std::vector<rhi::GpuTimingBlock> completed = timers.TakeCompleted();
    ASSERT_EQ(completed.size(), k_Threads);
    std::array<bool, k_Threads> seenSubmissions{};

    for (const rhi::GpuTimingBlock& result : completed)
    {
        ASSERT_LT(result.Submission, k_Threads);
        seenSubmissions[result.Submission] = true;
        ASSERT_EQ(result.Timings.size(), k_ScopesPerThread);

        for (uint32_t scope = 0; scope < k_ScopesPerThread; ++scope)
        {
            EXPECT_EQ(result.Timings[scope].Hash, rhi::HashGpuTimerName(k_Names[scope]));
            EXPECT_EQ(result.Timings[scope].Depth, 0u);
        }
    }

    EXPECT_TRUE(std::ranges::all_of(seenSubmissions, [](bool seen) { return seen; }));
    EXPECT_EQ(timers.Name(rhi::HashGpuTimerName("s5")), "s5");
    EXPECT_EQ(timers.DroppedBlocks(), 0u);
}

// The transfer queue cannot reset a query pool in a command buffer, so this proves the host reset path too
TEST_F(GpuTimersTest, TransferQueueBusyTime)
{
    if (device->GetTransferQueueCount() == 0u)
    {
        GTEST_SKIP() << "no transfer queue";
    }

    const uint32_t transferFamily = device->GetQueueFamilyIndices().Transfer;
    transferPool = std::make_unique<rhi::CommandPool>(device->Handle(), rhi::CommandPool::Type::Transfer, transferFamily);
    ASSERT_TRUE(transferPool->AllocateCommandBuffers(1).IsSuccess());
    const TestBuffer& source = createBuffer(VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    const TestBuffer& destination = createBuffer(VK_BUFFER_USAGE_TRANSFER_DST_BIT);

    rhi::GpuTimers timers(*device, rhi::GpuTimersCreateInfo{ transferFamily, 2u, 4u });
    ASSERT_TRUE(timers.Active()) << timers.InactiveReason();

    rhi::CommandBuffer cmd(transferPool->GetCommandBuffer(0));
    ASSERT_TRUE(cmd.Begin().IsSuccess());

    {
        rhi::GpuTimerBlock block(timers, cmd, 0u);
        rhi::ScopedGpuTimer upload(block, "transfer batch");
        const rhi::BufferCopy region{ 0u, 0u, k_BufferBytes };
        cmd.CopyBuffer(source.Handle(), destination.Handle(), std::span{ &region, 1 });
    }

    ASSERT_TRUE(cmd.End().IsSuccess());
    submitAndWait(device->GetTransferQueue(0), cmd);
    timers.Collect(1u);
    EXPECT_GT(timers.TakeBusyNanoseconds(), 0.0);
}
#else
TEST_F(GpuTimersTest, CompiledOutOfRelease)
{
    rhi::GpuTimers timers(*device, rhi::GpuTimersCreateInfo{ graphicsFamily, 2u, 2u });
    EXPECT_FALSE(timers.Active());

    rhi::CommandBuffer cmd(graphicsPool->GetCommandBuffer(0));
    ASSERT_TRUE(cmd.Begin().IsSuccess());

    {
        rhi::GpuTimerBlock block(timers, cmd, 0u);
        EXPECT_FALSE(block.Active());
        rhi::ScopedGpuTimer scope(block, "nothing");
    }

    ASSERT_TRUE(cmd.End().IsSuccess());
    timers.Collect(1u);
    EXPECT_FALSE(timers.Latest().has_value());
}
#endif
