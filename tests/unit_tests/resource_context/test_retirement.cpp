#include "Device.hpp"
#include "ResourceContext.hpp"
#include "ResourceContextFixture.hpp"
#include "RhiResourceFlags.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "Semaphore.hpp"
#include <array>
#include <chrono>
#include <cstdint>
#include <gtest/gtest.h>
#include <iostream>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace
{
    // long enough that a retirement that should not happen would have happened, short enough to keep the suite fast
    constexpr uint64_t k_ShortWaitNs = 100'000'000ull;

    BufferCreateInfo DeviceLocalStorageBuffer(size_t size)
    {
        BufferCreateInfo info{};
        info.Domain = ResourceDomain::GPUOnly;
        info.Usage = BufferUsageBits::ComputeShaderUAV | BufferUsageBits::TransferSource | BufferUsageBits::TransferDestination;
        info.Size = size;
        return info;
    }
}

TEST_F(ResourceContextTest, DestroyWaitsForTheConsumerTimeline)
{
    rhi::TimelineSemaphore timeline(rhiSystem->GetDevice()->Handle());
    ASSERT_EQ(context->Wait(context->RegisterConsumerTimeline(timeline.Handle()), k_TimeoutNs), rhi::FutureState::Complete);

    // the owner is recording the frame that signals 5
    const ConsumerTimelineValue pending{ timeline.Handle(), 5u };
    context->Tick(std::span{ &pending, 1u });

    const GraphicsResource buffer = CreateBufferAndWait(DeviceLocalStorageBuffer(256u), {});
    rhi::OperationFuture destroy = context->DestroyResource(buffer);
    EXPECT_EQ(context->Wait(destroy, k_ShortWaitNs), rhi::FutureState::Pending);

    // a retiring resource is refused at once. this future also orders the counter read after the destroy
    const rhi::OperationFuture refusedFill = context->FillBuffer(buffer, 0u, 0u, 256u, {});
    EXPECT_EQ(context->Wait(refusedFill, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(refusedFill.Error(), rhi::ResourceError::ResourceRetiring);
    EXPECT_EQ(context->Counters().RetirementsPending, 1);

    // a tick before the GPU passes the value frees nothing
    context->Tick(std::span{ &pending, 1u });
    EXPECT_EQ(context->Wait(destroy, k_ShortWaitNs), rhi::FutureState::Pending);

    ASSERT_TRUE(timeline.SetValue(5u).IsSuccess());
    context->Tick(std::span{ &pending, 1u });
    EXPECT_EQ(context->Wait(destroy, k_TimeoutNs), rhi::FutureState::Complete);
    EXPECT_EQ(context->Counters().RetirementsPending, 0);

    EXPECT_EQ(context->Wait(context->UnregisterConsumerTimeline(timeline.Handle()), k_TimeoutNs), rhi::FutureState::Complete);
}

TEST_F(ResourceContextTest, UnregisteringATimelineReleasesItsWaits)
{
    rhi::TimelineSemaphore timeline(rhiSystem->GetDevice()->Handle());
    ASSERT_EQ(context->Wait(context->RegisterConsumerTimeline(timeline.Handle()), k_TimeoutNs), rhi::FutureState::Complete);
    const ConsumerTimelineValue pending{ timeline.Handle(), 3u };
    context->Tick(std::span{ &pending, 1u });

    const GraphicsResource buffer = CreateBufferAndWait(DeviceLocalStorageBuffer(256u), {});
    rhi::OperationFuture destroy = context->DestroyResource(buffer);
    EXPECT_EQ(context->Wait(destroy, k_ShortWaitNs), rhi::FutureState::Pending);

    // the owner waited for its frames, then unregisters: nothing waits on this timeline after that
    ASSERT_TRUE(timeline.SetValue(3u).IsSuccess());
    EXPECT_EQ(context->Wait(context->UnregisterConsumerTimeline(timeline.Handle()), k_TimeoutNs), rhi::FutureState::Complete);
    EXPECT_EQ(context->Wait(destroy, k_TimeoutNs), rhi::FutureState::Complete);
}

TEST_F(ResourceContextTest, RegistrationRefusesDuplicatesAndOverflow)
{
    std::vector<std::unique_ptr<rhi::TimelineSemaphore>> timelines;
    for (int32_t i = 0; i < k_MaxConsumerTimelines + 1; ++i)
    {
        timelines.push_back(std::make_unique<rhi::TimelineSemaphore>(rhiSystem->GetDevice()->Handle()));
    }

    for (int32_t i = 0; i < k_MaxConsumerTimelines; ++i)
    {
        EXPECT_EQ(context->Wait(context->RegisterConsumerTimeline(timelines[i]->Handle()), k_TimeoutNs), rhi::FutureState::Complete);
    }

    const rhi::OperationFuture duplicate = context->RegisterConsumerTimeline(timelines[0]->Handle());
    EXPECT_EQ(context->Wait(duplicate, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(duplicate.Error(), rhi::ResourceError::TimelineAlreadyRegistered);

    const rhi::OperationFuture overflow = context->RegisterConsumerTimeline(timelines.back()->Handle());
    EXPECT_EQ(context->Wait(overflow, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(overflow.Error(), rhi::ResourceError::NoFreeTimelineSlot);

    for (int32_t i = 0; i < k_MaxConsumerTimelines; ++i)
    {
        EXPECT_EQ(context->Wait(context->UnregisterConsumerTimeline(timelines[i]->Handle()), k_TimeoutNs), rhi::FutureState::Complete);
    }

    const rhi::OperationFuture missing = context->UnregisterConsumerTimeline(timelines[0]->Handle());
    EXPECT_EQ(context->Wait(missing, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(missing.Error(), rhi::ResourceError::TimelineNotRegistered);
}

TEST_F(ResourceContextTest, ManyTransfersCompleteFromFewCounterReads)
{
    constexpr int32_t k_FillCount = 256;
    constexpr size_t k_BufferBytes = 4096u;
    const GraphicsResource buffer = CreateBufferAndWait(DeviceLocalStorageBuffer(k_BufferBytes), {});
    const ResourceContextCounters before = context->Counters();

    std::vector<rhi::OperationFuture> fills;
    fills.reserve(k_FillCount);
    for (int32_t i = 0; i < k_FillCount; ++i)
    {
        fills.push_back(context->FillBuffer(buffer, static_cast<uint32_t>(i), 0u, k_BufferBytes, {}));
    }

    for (const rhi::OperationFuture& fill : fills)
    {
        ASSERT_EQ(context->Wait(fill, k_TimeoutNs), rhi::FutureState::Complete);
    }

    const ResourceContextCounters after = context->Counters();
    const int64_t transfers = after.TransfersRecorded - before.TransfersRecorded;
    const int64_t batches = after.TransferBatchesSubmitted - before.TransferBatchesSubmitted;
    const int64_t reads = after.TransferCompletionReads - before.TransferCompletionReads;
    std::cout << "fills: " << transfers << ", batches: " << batches << ", completion reads: " << reads << "\n";

    // completion is one counter read per transfer loop, never one per reply
    EXPECT_EQ(transfers, k_FillCount);
    EXPECT_LT(reads, transfers);

    // the ordering barrier between transfers means the last fill wins in every word
    const std::vector<uint32_t> words = ReadBackWords(buffer, k_BufferBytes);
    for (const uint32_t word : words)
    {
        ASSERT_EQ(word, static_cast<uint32_t>(k_FillCount - 1));
    }
}

TEST_F(ResourceContextTest, DestroyWaitsForQueuedUploads)
{
    // several large uploads, then destroys pushed right behind them. a destroy that freed a buffer while its upload was
    // queued or in flight would show as a validation error, which fails the run
    constexpr size_t k_UploadBytes = 4u * 1024u * 1024u;
    const std::vector<uint32_t> words = MakeWordPattern(static_cast<uint32_t>(k_UploadBytes / sizeof(uint32_t)), 0x5EEDu);
    const RhiBufferResourceData data{ std::as_bytes(std::span{ words }), 0u };

    std::vector<rhi::OperationFuture> destroys;
    for (int32_t i = 0; i < 8; ++i)
    {
        const GraphicsResource buffer = CreateBufferAndWait(DeviceLocalStorageBuffer(k_UploadBytes), {});
        rhi::OperationFuture upload = context->SetBufferData(buffer, std::span{ &data, 1u }, {});
        destroys.push_back(context->DestroyResource(buffer));

        // the destroy completes only after the upload's ticket passed
        ASSERT_EQ(context->Wait(destroys.back(), k_TimeoutNs), rhi::FutureState::Complete);
        EXPECT_EQ(upload.State(), rhi::FutureState::Complete);
    }
}

TEST_F(ResourceContextTest, DestroyAfterAWaitOnAnUnregisteredTimelineWaitsForIt)
{
    // the context does not know this timeline, so only the wait of the destroy can hold the resource
    rhi::TimelineSemaphore timeline(rhiSystem->GetDevice()->Handle());
    const GraphicsResource buffer = CreateBufferAndWait(DeviceLocalStorageBuffer(256u), {});
    const rhi::GpuWait after{ timeline.Handle(), 5u, true };
    rhi::OperationFuture destroy = context->DestroyResource(buffer, after);
    EXPECT_EQ(context->Wait(destroy, k_ShortWaitNs), rhi::FutureState::Pending);

    // a retiring resource is refused at once. this future also orders the counter read after the destroy
    const rhi::OperationFuture refusedFill = context->FillBuffer(buffer, 0u, 0u, 256u, {});
    EXPECT_EQ(context->Wait(refusedFill, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(refusedFill.Error(), rhi::ResourceError::ResourceRetiring);
    EXPECT_EQ(context->Counters().RetirementsPending, 1);

    // ticks before the GPU passes the value free nothing, and neither does a value that is one too low
    context->Tick({});
    context->Tick({});
    EXPECT_EQ(context->Wait(destroy, k_ShortWaitNs), rhi::FutureState::Pending);

    ASSERT_TRUE(timeline.SetValue(4u).IsSuccess());
    context->Tick({});
    EXPECT_EQ(context->Wait(destroy, k_ShortWaitNs), rhi::FutureState::Pending);
    EXPECT_EQ(context->Counters().RetirementsPending, 1);

    ASSERT_TRUE(timeline.SetValue(5u).IsSuccess());
    context->Tick({});
    EXPECT_EQ(context->Wait(destroy, k_TimeoutNs), rhi::FutureState::Complete);
    EXPECT_EQ(context->Counters().RetirementsPending, 0);
}

TEST_F(ResourceContextTest, DestroyAfterAWaitThatPassedAlreadyFreesAtOnce)
{
    rhi::TimelineSemaphore timeline(rhiSystem->GetDevice()->Handle());
    ASSERT_TRUE(timeline.SetValue(7u).IsSuccess());

    const GraphicsResource buffer = CreateBufferAndWait(DeviceLocalStorageBuffer(256u), {});
    rhi::OperationFuture destroy = context->DestroyResource(buffer, rhi::GpuWait{ timeline.Handle(), 5u, true });
    EXPECT_EQ(context->Wait(destroy, k_TimeoutNs), rhi::FutureState::Complete);
    EXPECT_EQ(context->Counters().RetirementsPending, 0);
}

TEST_F(ResourceContextTest, DestroyAfterAnInvalidWaitFailsAndKeepsTheResource)
{
    rhi::TimelineSemaphore timeline(rhiSystem->GetDevice()->Handle());
    const std::vector<uint32_t> words = MakeWordPattern(64u, 0xFA11u);
    const RhiBufferResourceData data{ std::as_bytes(std::span{ words }), 0u };
    const GraphicsResource buffer = CreateBufferAndWait(DeviceLocalStorageBuffer(256u), std::span{ &data, 1u });

    // a value of 0, and a null semaphore. each leaves the resource alive and usable
    const rhi::OperationFuture zeroValue = context->DestroyResource(buffer, rhi::GpuWait{ timeline.Handle(), 0u, true });
    EXPECT_EQ(context->Wait(zeroValue, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(zeroValue.Error(), rhi::ResourceError::InvalidWait);

    const rhi::OperationFuture nullSemaphore = context->DestroyResource(buffer, rhi::GpuWait{ rhi::TimelineSemaphoreHandle{}, 5u, true });
    EXPECT_EQ(context->Wait(nullSemaphore, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(nullSemaphore.Error(), rhi::ResourceError::InvalidWait);

    EXPECT_EQ(context->Counters().RetirementsPending, 0);
    EXPECT_EQ(ReadBackWords(buffer, 256u).front(), words.front());

    // the plain destroy still works on it
    DestroyAndWait(buffer);
}

TEST_F(ResourceContextTest, ShutdownFreesADestroyThatStillWaitsForItsWait)
{
    // the semaphore outlives the context, and nothing ever signals it. the shutdown must free the resource anyway
    rhi::TimelineSemaphore timeline(rhiSystem->GetDevice()->Handle());
    const GraphicsResource buffer = CreateBufferAndWait(DeviceLocalStorageBuffer(256u), {});
    rhi::OperationFuture destroy = context->DestroyResource(buffer, rhi::GpuWait{ timeline.Handle(), 9u, true });
    EXPECT_EQ(context->Wait(destroy, k_ShortWaitNs), rhi::FutureState::Pending);

    destroy = rhi::OperationFuture{};
    context.reset();
}

TEST_F(ResourceContextTest, ShutdownFreesQueuedRetirements)
{
    rhi::TimelineSemaphore timeline(rhiSystem->GetDevice()->Handle());
    ASSERT_EQ(context->Wait(context->RegisterConsumerTimeline(timeline.Handle()), k_TimeoutNs), rhi::FutureState::Complete);
    const ConsumerTimelineValue pending{ timeline.Handle(), 100u };
    context->Tick(std::span{ &pending, 1u });

    const std::vector<uint32_t> words = MakeWordPattern(1024u, 0xD1Eu);
    const RhiBufferResourceData data{ std::as_bytes(std::span{ words }), 0u };

    std::vector<GraphicsResource> buffers;
    buffers.push_back(CreateBufferAndWait(DeviceLocalStorageBuffer(4096u), {}));
    buffers.push_back(CreateBufferAndWait(DeviceLocalStorageBuffer(4096u), std::span{ &data, 1u }));
    buffers.push_back(CreateBufferAndWait(DeviceLocalStorageBuffer(4096u), {}));

    std::vector<rhi::OperationFuture> destroys;
    for (const GraphicsResource& buffer : buffers)
    {
        destroys.push_back(context->DestroyResource(buffer));
    }

    // orders the counter read after the destroys
    EXPECT_EQ(context->Wait(context->FillBuffer(buffers[0], 0u, 0u, 4096u, {}), k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(context->Counters().RetirementsPending, 3);

    // the owner waits for its frames before it destroys the context. the context must free the queue, not leak it: a
    // leaked buffer shows as a validation error at vkDestroyDevice, which fails the run. the futures go first, because
    // a future must not outlive its context
    ASSERT_TRUE(timeline.SetValue(100u).IsSuccess());
    destroys.clear();
    context.reset();
}

TEST_F(ResourceContextTest, AWaitOnADestroyNeedsNoTickAfterTheSignal)
{
    rhi::TimelineSemaphore timeline(rhiSystem->GetDevice()->Handle());
    ASSERT_EQ(context->Wait(context->RegisterConsumerTimeline(timeline.Handle()), k_TimeoutNs), rhi::FutureState::Complete);
    const ConsumerTimelineValue pending{ timeline.Handle(), 5u };
    context->Tick(std::span{ &pending, 1u });

    const GraphicsResource buffer = CreateBufferAndWait(DeviceLocalStorageBuffer(256u), {});
    const rhi::OperationFuture destroy = context->DestroyResource(buffer);
    EXPECT_EQ(context->Wait(destroy, k_ShortWaitNs), rhi::FutureState::Pending);

    // the owner is this thread, so nothing calls Tick between the signal and the wait
    ASSERT_TRUE(timeline.SetValue(5u).IsSuccess());
    EXPECT_EQ(context->Wait(destroy, k_TimeoutNs), rhi::FutureState::Complete);
    EXPECT_EQ(context->Counters().RetirementsPending, 0);

    EXPECT_EQ(context->Wait(context->UnregisterConsumerTimeline(timeline.Handle()), k_TimeoutNs), rhi::FutureState::Complete);
}

TEST_F(ResourceContextTest, AWaitOnADestroySeesASignalThatComesDuringTheWait)
{
    // an `after` wait on a timeline that is not registered, signaled from another thread while this one waits
    rhi::TimelineSemaphore timeline(rhiSystem->GetDevice()->Handle());
    const GraphicsResource buffer = CreateBufferAndWait(DeviceLocalStorageBuffer(256u), {});
    const rhi::OperationFuture destroy = context->DestroyResource(buffer, rhi::GpuWait{ timeline.Handle(), 5u, true });
    EXPECT_EQ(context->Wait(destroy, k_ShortWaitNs), rhi::FutureState::Pending);

    const auto signalLater = [&timeline]()
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        EXPECT_TRUE(timeline.SetValue(5u).IsSuccess());
    };

    std::thread signaler(signalLater);
    EXPECT_EQ(context->Wait(destroy, k_TimeoutNs), rhi::FutureState::Complete);
    signaler.join();
}

TEST_F(ResourceContextTest, AWaitOnADestroyNeedsEveryTimeline)
{
    rhi::TimelineSemaphore first(rhiSystem->GetDevice()->Handle());
    rhi::TimelineSemaphore second(rhiSystem->GetDevice()->Handle());
    ASSERT_EQ(context->Wait(context->RegisterConsumerTimeline(first.Handle()), k_TimeoutNs), rhi::FutureState::Complete);
    ASSERT_EQ(context->Wait(context->RegisterConsumerTimeline(second.Handle()), k_TimeoutNs), rhi::FutureState::Complete);
    const std::array<ConsumerTimelineValue, 2> pending
    {
        ConsumerTimelineValue{ first.Handle(), 3u },
        ConsumerTimelineValue{ second.Handle(), 7u },
    };
    context->Tick(pending);

    const GraphicsResource buffer = CreateBufferAndWait(DeviceLocalStorageBuffer(256u), {});
    const rhi::OperationFuture destroy = context->DestroyResource(buffer);

    ASSERT_TRUE(first.SetValue(3u).IsSuccess());
    EXPECT_EQ(context->Wait(destroy, k_ShortWaitNs), rhi::FutureState::Pending);

    // a create in this state is not held back by the destroy
    const GraphicsResource other = CreateBufferAndWait(DeviceLocalStorageBuffer(256u), {});

    ASSERT_TRUE(second.SetValue(7u).IsSuccess());
    EXPECT_EQ(context->Wait(destroy, k_TimeoutNs), rhi::FutureState::Complete);

    EXPECT_EQ(context->Wait(context->UnregisterConsumerTimeline(first.Handle()), k_TimeoutNs), rhi::FutureState::Complete);
    EXPECT_EQ(context->Wait(context->UnregisterConsumerTimeline(second.Handle()), k_TimeoutNs), rhi::FutureState::Complete);
    DestroyAndWait(other);
}

#ifndef NDEBUG
TEST_F(ResourceContextTest, ATimedOutWaitOnADestroyPrintsTheMissingValueOnce)
{
    rhi::TimelineSemaphore timeline(rhiSystem->GetDevice()->Handle());
    ASSERT_TRUE(timeline.SetValue(6u).IsSuccess());
    ASSERT_EQ(context->Wait(context->RegisterConsumerTimeline(timeline.Handle()), k_TimeoutNs), rhi::FutureState::Complete);
    // the owner calls Tick, and then never submits the frame that signals 7
    const ConsumerTimelineValue pending{ timeline.Handle(), 7u };
    context->Tick(std::span{ &pending, 1u });

    BufferCreateInfo info = DeviceLocalStorageBuffer(256u);
    info.Name = "stuck_buffer";
    const GraphicsResource buffer = CreateBufferAndWait(info, {});
    const rhi::OperationFuture destroy = context->DestroyResource(buffer);

    // orders the destroy before the poll, so that the poll finds a retiring destroy
    EXPECT_EQ(context->Wait(context->FillBuffer(buffer, 0u, 0u, 256u, {}), k_TimeoutNs), rhi::FutureState::Failed);

    ::testing::internal::CaptureStderr();
    // a timeout of 0 is a poll, and prints nothing
    EXPECT_EQ(context->Wait(destroy, 0u), rhi::FutureState::Pending);
    EXPECT_EQ(context->Wait(context->FillBuffer(buffer, 0u, 0u, 256u, {}), k_TimeoutNs), rhi::FutureState::Failed);
    const std::string afterPoll = ::testing::internal::GetCapturedStderr();

    ::testing::internal::CaptureStderr();
    EXPECT_EQ(context->Wait(destroy, k_ShortWaitNs), rhi::FutureState::Pending);
    EXPECT_EQ(context->Wait(destroy, k_ShortWaitNs), rhi::FutureState::Pending);
    EXPECT_EQ(context->Wait(context->FillBuffer(buffer, 0u, 0u, 256u, {}), k_TimeoutNs), rhi::FutureState::Failed);
    const std::string printed = ::testing::internal::GetCapturedStderr();
    // the runner looks for validation messages in this output, so the capture must not hide one
    std::cerr << afterPoll << printed;

    EXPECT_EQ(afterPoll.find("Timed out waiting"), std::string::npos);
    const size_t firstReport = printed.find("Timed out waiting to destroy 'stuck_buffer'");
    ASSERT_NE(firstReport, std::string::npos);
    EXPECT_NE(printed.find("current 6, waiting for 7"), std::string::npos);
    EXPECT_EQ(printed.find("Timed out waiting", firstReport + 1u), std::string::npos);

    // the unregister releases the wait, with the value still not signaled
    EXPECT_EQ(context->Wait(context->UnregisterConsumerTimeline(timeline.Handle()), k_TimeoutNs), rhi::FutureState::Complete);
    EXPECT_EQ(context->Wait(destroy, k_TimeoutNs), rhi::FutureState::Complete);
}
#endif
