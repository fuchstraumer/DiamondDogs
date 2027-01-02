#include "Device.hpp"
#include "ResourceContext.hpp"
#include "ResourceContextFixture.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiResourceFlags.hpp"
#include "Semaphore.hpp"
#include "VulkanConversions.hpp"
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <gtest/gtest.h>
#include <span>
#include <vector>
#include <vk_mem_alloc.h>
#include <vulkan/vulkan_core.h>

namespace
{
    constexpr int32_t k_BatchSize = 8;
    constexpr uint32_t k_Words = 256u;
    constexpr size_t k_Bytes = size_t{ k_Words } * sizeof(uint32_t);
    constexpr uint64_t k_ShortWaitNs = 20'000'000u;

    using MapFutures = std::array<rhi::ResourceFuture<void*>, k_BatchSize>;

    [[nodiscard]] BufferCreateInfo HostBuffer(ResourceDomain domain, ResourceCreationFlags flags);
}

class MapBatchTest : public ResourceContextTest
{
protected:
    [[nodiscard]] std::vector<BufferMapRange> createRanges(ResourceDomain domain, ResourceCreationFlags flags)
    {
        std::vector<BufferMapRange> ranges;

        for (int32_t index = 0; index < k_BatchSize; ++index)
        {
            ranges.push_back(BufferMapRange{ CreateBufferAndWait(HostBuffer(domain, flags), {}), k_Bytes, 0u });
        }

        return ranges;
    }

    void destroyRanges(std::span<const BufferMapRange> ranges)
    {
        for (const BufferMapRange& range : ranges)
        {
            DestroyAndWait(range.Buffer);
        }
    }
};

TEST_F(MapBatchTest, EachFutureHasThePointerOfItsOwnBuffer)
{
    const std::vector<BufferMapRange> ranges = createRanges(ResourceDomain::CPUToGPU, ResourceCreationFlags::None);
    const int64_t messagesBefore = context->Counters().MessagesProcessed;

    MapFutures maps;
    context->MapBuffers(ranges, maps);
    ASSERT_EQ(context->WaitAll(maps, k_TimeoutNs), rhi::FutureState::Complete);

    for (int32_t index = 0; index < k_BatchSize; ++index)
    {
        const std::vector<uint32_t> words = MakeWordPattern(k_Words, static_cast<uint32_t>(index));
        std::memcpy(maps[index].Get(), words.data(), k_Bytes);
    }

    const rhi::OperationFuture unmap = context->UnmapBuffers(ranges);
    ASSERT_EQ(context->Wait(unmap, k_TimeoutNs), rhi::FutureState::Complete);

    // the GPU reads each buffer, so a pointer of the wrong buffer shows here
    for (int32_t index = 0; index < k_BatchSize; ++index)
    {
        EXPECT_EQ(ReadBackWords(ranges[index].Buffer, k_Bytes), MakeWordPattern(k_Words, static_cast<uint32_t>(index)));
    }

    EXPECT_GE(context->Counters().MessagesProcessed, messagesBefore + 2);
    destroyRanges(ranges);
}

TEST_F(MapBatchTest, ABatchIsOneMessage)
{
    const std::vector<BufferMapRange> ranges = createRanges(ResourceDomain::CPUToGPU, ResourceCreationFlags::None);

    // the worker counts a message after it publishes the futures, so one more call puts the count in order
    const rhi::ResourceFuture<GraphicsResource> first = context->ReferenceResource(ranges[0].Buffer);
    ASSERT_EQ(context->Wait(first, k_TimeoutNs), rhi::FutureState::Complete);

    MapFutures maps;
    const int64_t before = context->Counters().MessagesProcessed;
    context->MapBuffers(ranges, maps);
    const rhi::OperationFuture unmap = context->UnmapBuffers(ranges);
    const rhi::ResourceFuture<GraphicsResource> last = context->ReferenceResource(ranges[0].Buffer);
    ASSERT_EQ(context->Wait(last, k_TimeoutNs), rhi::FutureState::Complete);

    // the first and the last reference can each fall on either side of its count
    const int64_t processed = context->Counters().MessagesProcessed - before;
    EXPECT_GE(processed, 2);
    EXPECT_LE(processed, 4);
    EXPECT_EQ(unmap.State(), rhi::FutureState::Complete);
    destroyRanges(ranges);
}

TEST_F(MapBatchTest, OffsetsMoveThePointers)
{
    const GraphicsResource buffer = CreateBufferAndWait(HostBuffer(ResourceDomain::CPUToGPU, ResourceCreationFlags::None), {});
    const std::array<BufferMapRange, 2> ranges
    {
        BufferMapRange{ buffer, 64u, 0u },
        BufferMapRange{ buffer, 64u, 128u },
    };

    std::array<rhi::ResourceFuture<void*>, 2> maps;
    context->MapBuffers(ranges, maps);
    ASSERT_EQ(context->WaitAll(maps, k_TimeoutNs), rhi::FutureState::Complete);

    const std::byte* start = static_cast<const std::byte*>(maps[0].Get());
    EXPECT_EQ(static_cast<const std::byte*>(maps[1].Get()) - start, 128);

    const rhi::OperationFuture unmap = context->UnmapBuffers(ranges);
    EXPECT_EQ(context->Wait(unmap, k_TimeoutNs), rhi::FutureState::Complete);
    DestroyAndWait(buffer);
}

TEST_F(MapBatchTest, ABadRangeFailsAlone)
{
    std::vector<BufferMapRange> ranges = createRanges(ResourceDomain::CPUToGPU, ResourceCreationFlags::None);
    DestroyAndWait(ranges[2].Buffer);

    MapFutures maps;
    context->MapBuffers(ranges, maps);
    EXPECT_EQ(context->WaitAll(maps, k_TimeoutNs), rhi::FutureState::Failed);

    for (int32_t index = 0; index < k_BatchSize; ++index)
    {
        // WaitAll waits for the futures behind a failed one
        ASSERT_TRUE(maps[index].IsDone()) << index;
        EXPECT_EQ(maps[index].Error(), index == 2 ? rhi::ResourceError::StaleResource : rhi::ResourceError::Success) << index;
        EXPECT_EQ(maps[index].Get() == nullptr, index == 2) << index;
    }

    const rhi::OperationFuture unmap = context->UnmapBuffers(ranges);
    EXPECT_EQ(context->Wait(unmap, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(unmap.Error(), rhi::ResourceError::StaleResource);

    ranges.erase(ranges.begin() + 2);
    destroyRanges(ranges);
}

TEST_F(MapBatchTest, SpansOfDifferentSizesMapNothing)
{
    const std::vector<BufferMapRange> ranges = createRanges(ResourceDomain::CPUToGPU, ResourceCreationFlags::None);

    MapFutures maps;
    context->MapBuffers(std::span{ ranges }.first(3), maps);
    EXPECT_EQ(context->WaitAll(maps, k_TimeoutNs), rhi::FutureState::Failed);

    for (const rhi::ResourceFuture<void*>& map : maps)
    {
        EXPECT_EQ(map.Error(), rhi::ResourceError::InvalidRegion);
    }

    destroyRanges(ranges);
}

TEST_F(MapBatchTest, AnEmptyBatchIsComplete)
{
    context->MapBuffers({}, {});
    EXPECT_EQ(context->WaitAll(std::span<const rhi::ResourceFuture<void*>>{}, 0u), rhi::FutureState::Complete);

    const rhi::OperationFuture unmap = context->UnmapBuffers({});
    EXPECT_EQ(context->Wait(unmap, k_TimeoutNs), rhi::FutureState::Complete);
}

TEST_F(MapBatchTest, AFullTableFailsTheRestOfTheBatch)
{
    constexpr int32_t k_Slots = 6;
    RecreateContext(k_Slots);
    const GraphicsResource buffer = CreateBufferAndWait(HostBuffer(ResourceDomain::CPUToGPU, ResourceCreationFlags::None), {});
    const std::vector<BufferMapRange> ranges(static_cast<size_t>(k_BatchSize), BufferMapRange{ buffer, k_Bytes, 0u });

    {
        MapFutures maps;
        context->MapBuffers(ranges, maps);
        EXPECT_EQ(context->WaitAll(maps, k_TimeoutNs), rhi::FutureState::Failed);

        int32_t mapped = 0;

        for (const rhi::ResourceFuture<void*>& map : maps)
        {
            const bool full = map.Error() == rhi::ResourceError::FutureTableFull;
            EXPECT_TRUE(full || map.State() == rhi::FutureState::Complete);
            mapped += full ? 0 : 1;
        }

        EXPECT_GT(mapped, 0);
        EXPECT_LT(mapped, k_Slots);
    }

    // the destroy undoes the maps that are left
    DestroyAndWait(buffer);
}

// The readback recipe: one persistent map for the life of the buffers, and only the copies to wait for.
TEST_F(MapBatchTest, PersistentReadbacksKeepTheirPointers)
{
    const std::vector<BufferMapRange> ranges = createRanges(ResourceDomain::GPUToCPU, ResourceCreationFlags::PersistentlyMapped);
    MapFutures maps;
    context->MapBuffers(ranges, maps);
    ASSERT_EQ(context->WaitAll(maps, k_TimeoutNs), rhi::FutureState::Complete);

    for (uint32_t round = 0u; round < 3u; ++round)
    {
        std::vector<GraphicsResource> sources;
        std::vector<rhi::OperationFuture> copies;

        for (int32_t index = 0; index < k_BatchSize; ++index)
        {
            const std::vector<uint32_t> words = MakeWordPattern(k_Words, round * 100u + static_cast<uint32_t>(index));
            const RhiBufferResourceData data{ std::as_bytes(std::span{ words }), 0u };
            BufferCreateInfo info{};
            info.Domain = ResourceDomain::GPUOnly;
            info.Usage = BufferUsageBits::ComputeShaderUAV | BufferUsageBits::TransferSource;
            info.Size = k_Bytes;

            const GraphicsResource& source = sources.emplace_back(CreateBufferAndWait(info, std::span{ &data, 1u }));
            copies.push_back(context->CopyBufferContents(source, ranges[index].Buffer, {}));
        }

        ASSERT_EQ(context->WaitAll(copies, k_TimeoutNs), rhi::FutureState::Complete);

        for (int32_t index = 0; index < k_BatchSize; ++index)
        {
            const std::vector<uint32_t> expected = MakeWordPattern(k_Words, round * 100u + static_cast<uint32_t>(index));
            EXPECT_EQ(std::memcmp(maps[index].Get(), expected.data(), k_Bytes), 0) << "round " << round << " buffer " << index;
        }

        for (const GraphicsResource& source : sources)
        {
            DestroyAndWait(source);
        }
    }

    destroyRanges(ranges);
}

TEST_F(MapBatchTest, WaitAllHasOneTimeoutForAllFutures)
{
    rhi::TimelineSemaphore timeline(rhiSystem->GetDevice()->Handle());
    const GraphicsResource source = CreateBufferAndWait(HostBuffer(ResourceDomain::CPUToGPU, ResourceCreationFlags::None), {});
    const GraphicsResource target = CreateBufferAndWait(HostBuffer(ResourceDomain::GPUToCPU, ResourceCreationFlags::None), {});
    const rhi::TransferWait wait{ timeline.Handle(), 1u };

    std::array<rhi::OperationFuture, 3> copies;

    for (rhi::OperationFuture& copy : copies)
    {
        copy = context->CopyBufferContents(source, target, std::span{ &wait, 1u });
    }

    const auto start = std::chrono::steady_clock::now();
    const rhi::FutureState held = context->WaitAll(copies, k_ShortWaitNs);
    const auto elapsed = std::chrono::steady_clock::now() - start;

    // release the GPU before any check can end the test
    ASSERT_TRUE(timeline.SetValue(1u).IsSuccess());
    EXPECT_NE(held, rhi::FutureState::Complete);
    EXPECT_NE(held, rhi::FutureState::Failed);
    EXPECT_GE(elapsed, std::chrono::nanoseconds(k_ShortWaitNs / 2u));
    EXPECT_LT(elapsed, std::chrono::nanoseconds(k_ShortWaitNs * 2u));
    EXPECT_EQ(context->WaitAll(copies, k_TimeoutNs), rhi::FutureState::Complete);

    DestroyAndWait(source);
    DestroyAndWait(target);
}

// The CPU reads write-combined memory many times slower than cached memory, so a mapped readback must not ask for it.
TEST(ToVmaAllocationFlags, APersistentReadbackAsksForCachedMemory)
{
    constexpr VmaAllocationCreateFlags k_Random = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT;
    constexpr VmaAllocationCreateFlags k_Sequential = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
    constexpr VmaAllocationCreateFlags k_Access = k_Random | k_Sequential;
    constexpr ResourceCreationFlags k_Persistent = ResourceCreationFlags::PersistentlyMapped;

    EXPECT_EQ(ToVmaAllocationFlags(ResourceDomain::GPUToCPU, ResourceCreationFlags::None) & k_Access, k_Random);
    EXPECT_EQ(ToVmaAllocationFlags(ResourceDomain::GPUToCPU, k_Persistent) & k_Access, k_Random);
    EXPECT_EQ(ToVmaAllocationFlags(ResourceDomain::CPUToGPU, k_Persistent) & k_Access, k_Sequential);
    EXPECT_EQ(ToVmaAllocationFlags(ResourceDomain::CPUOnly, k_Persistent) & k_Access, k_Sequential);
    EXPECT_EQ(ToVmaAllocationFlags(ResourceDomain::GPUOnly, k_Persistent) & k_Access, k_Sequential);
}

// Every host-visible memory type of a desktop NVIDIA GPU is coherent, so no readback can show a missing flag there.
TEST(RequiredBufferMemory, EveryMappableBufferIsCoherent)
{
    constexpr VkMemoryPropertyFlags k_Coherent = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

    EXPECT_EQ(RequiredBufferMemory(ResourceDomain::CPUOnly, ResourceCreationFlags::None), k_Coherent);
    EXPECT_EQ(RequiredBufferMemory(ResourceDomain::CPUToGPU, ResourceCreationFlags::None), k_Coherent);
    EXPECT_EQ(RequiredBufferMemory(ResourceDomain::GPUToCPU, ResourceCreationFlags::None), k_Coherent);
    EXPECT_EQ(RequiredBufferMemory(ResourceDomain::GPUOnly, ResourceCreationFlags::PersistentlyMapped), k_Coherent);
    EXPECT_EQ(RequiredBufferMemory(ResourceDomain::GPUOnly, ResourceCreationFlags::HostWritesLinear), k_Coherent);
    EXPECT_EQ(RequiredBufferMemory(ResourceDomain::GPUOnly, ResourceCreationFlags::None), 0u);
    EXPECT_EQ(RequiredBufferMemory(ResourceDomain::GPUOnly, ResourceCreationFlags::DedicatedMemory), 0u);
}

namespace
{
    BufferCreateInfo HostBuffer(ResourceDomain domain, ResourceCreationFlags flags)
    {
        BufferCreateInfo info{};
        info.Domain = domain;
        info.Usage = BufferUsageBits::TransferSource | BufferUsageBits::TransferDestination;
        info.Flags = flags;
        info.Size = k_Bytes;
        return info;
    }
}
