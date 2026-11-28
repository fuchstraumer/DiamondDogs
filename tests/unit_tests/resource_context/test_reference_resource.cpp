#include "ResourceContext.hpp"
#include "ResourceContextFixture.hpp"
#include "RhiResourceFlags.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "Device.hpp"
#include "Semaphore.hpp"
#include <cstdint>
#include <gtest/gtest.h>
#include <span>
#include <vector>

namespace
{
    constexpr uint32_t k_Size = 16u;
    constexpr size_t k_ImageBytes = size_t{ k_Size } * k_Size * sizeof(uint32_t);
    constexpr uint64_t k_ShortWaitNs = 100'000'000ull;
    constexpr int32_t k_ReferenceCount = 200;

    constexpr rhi::ImageUsageTransition k_SampledToSampled{ ImageUsageBits::SampledImage, ImageUsageBits::SampledImage };

    ImageCreateInfo ReadableImageInfo()
    {
        ImageCreateInfo info{};
        info.Domain = ResourceDomain::GPUOnly;
        info.Usage = ImageUsageBits::SampledImage | ImageUsageBits::TransferSource;
        info.Type = ImageType::Type2D;
        info.Format = ImageFormat{ ImageComponentFormats::RGBA8, ImageDataType::UNorm };
        info.Width = k_Size;
        info.Height = k_Size;
        info.Depth = 1u;
        return info;
    }

    BufferCreateInfo DeviceLocalBufferInfo()
    {
        BufferCreateInfo info{};
        info.Domain = ResourceDomain::GPUOnly;
        info.Usage = BufferUsageBits::ComputeShaderUAV | BufferUsageBits::TransferSource | BufferUsageBits::TransferDestination;
        info.Size = 256u;
        return info;
    }
}

TEST_F(ResourceContextTest, ReferenceNamesALiveImageWithItsCreateFacts)
{
    const std::vector<uint32_t> texels = MakeWordPattern(k_Size * k_Size, 31u);
    RhiImageResourceData data{};
    data.Data = std::as_bytes(std::span{ texels });
    data.Width = k_Size;
    data.Height = k_Size;

    rhi::ResourceFuture<GraphicsResource> original = context->CreateImage(ReadableImageInfo(), std::span{ &data, 1u }, ImageUsageBits::SampledImage);
    ASSERT_EQ(context->Wait(original, k_TimeoutNs), rhi::FutureState::Complete);

    rhi::ResourceFuture<GraphicsResource> reference = context->ReferenceResource(original.Get());
    ASSERT_EQ(context->Wait(reference, k_TimeoutNs), rhi::FutureState::Complete);

    const GraphicsResource& image = original.Get();
    const GraphicsResource& named = reference.Get();
    EXPECT_EQ(named, image);
    EXPECT_EQ(named.Domain, image.Domain);
    EXPECT_EQ(named.Type, image.Type);
    EXPECT_EQ(named.EntityHandle, image.EntityHandle);
    EXPECT_EQ(named.VkHandle, image.VkHandle);
    EXPECT_EQ(named.VkViewHandle, image.VkViewHandle);
    EXPECT_EQ(named.VkSamplerHandle, image.VkSamplerHandle);
    EXPECT_EQ(named.DeviceAddress, image.DeviceAddress);

    const ResourceDescription& made = original.Description();
    const ResourceDescription& referenced = reference.Description();
    EXPECT_EQ(referenced.Type, made.Type);
    EXPECT_EQ(referenced.Domain, made.Domain);
    EXPECT_EQ(referenced.ImageUsage, made.ImageUsage);
    EXPECT_EQ(referenced.Dimensions, made.Dimensions);
    EXPECT_EQ(referenced.Format, made.Format);
    EXPECT_EQ(referenced.Width, static_cast<int32_t>(k_Size));
    EXPECT_EQ(referenced.Height, static_cast<int32_t>(k_Size));
    EXPECT_EQ(referenced.Depth, made.Depth);
    EXPECT_EQ(referenced.MipLevels, made.MipLevels);
    EXPECT_EQ(referenced.ArrayLayers, made.ArrayLayers);
    EXPECT_EQ(referenced.SampleCount, made.SampleCount);

    // the upload left the image sampled, and the reference says nothing about usage
    EXPECT_EQ(made.InitialUsage, ImageUsageBits::SampledImage);
    EXPECT_EQ(referenced.InitialUsage, ImageUsageBits::Invalid);

    // no transfer and no ticket
    EXPECT_EQ(reference.Completion().Value, 0u);
    EXPECT_FALSE(reference.Completion().Submitted);

    DestroyAndWait(image);
}

TEST_F(ResourceContextTest, ReferenceNamesABufferAndASampler)
{
    const GraphicsResource buffer = CreateBufferAndWait(DeviceLocalBufferInfo(), {});
    rhi::ResourceFuture<GraphicsResource> bufferReference = context->ReferenceResource(buffer);
    ASSERT_EQ(context->Wait(bufferReference, k_TimeoutNs), rhi::FutureState::Complete);
    EXPECT_EQ(bufferReference.Get(), buffer);
    EXPECT_EQ(bufferReference.Description().Type, ResourceType::Buffer);
    EXPECT_EQ(bufferReference.Description().BufferUsage, DeviceLocalBufferInfo().Usage);
    EXPECT_EQ(bufferReference.Description().ByteSize, 256u);
    EXPECT_EQ(bufferReference.Completion().Value, 0u);

    rhi::ResourceFuture<GraphicsResource> samplerFuture = context->CreateSampler(SamplerCreateInfo{});
    ASSERT_EQ(context->Wait(samplerFuture, k_TimeoutNs), rhi::FutureState::Complete);
    const GraphicsResource sampler = samplerFuture.Get();

    rhi::ResourceFuture<GraphicsResource> samplerReference = context->ReferenceResource(sampler);
    ASSERT_EQ(context->Wait(samplerReference, k_TimeoutNs), rhi::FutureState::Complete);
    EXPECT_EQ(samplerReference.Get(), sampler);
    EXPECT_EQ(samplerReference.Description().Type, ResourceType::Sampler);

    DestroyAndWait(buffer);
    DestroyAndWait(sampler);
}

TEST_F(ResourceContextTest, ReferenceToADestroyedResourceFailsAsStale)
{
    const GraphicsResource buffer = CreateBufferAndWait(DeviceLocalBufferInfo(), {});
    DestroyAndWait(buffer);

    rhi::ResourceFuture<GraphicsResource> reference = context->ReferenceResource(buffer);
    EXPECT_EQ(context->Wait(reference, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(reference.Error(), rhi::ResourceError::StaleResource);
}

TEST_F(ResourceContextTest, ReferenceToARetiringResourceFailsAsRetiring)
{
    rhi::TimelineSemaphore timeline(rhiSystem->GetDevice()->Handle());
    ASSERT_EQ(context->Wait(context->RegisterConsumerTimeline(timeline.Handle()), k_TimeoutNs), rhi::FutureState::Complete);

    // the owner is recording the frame that signals 5, so a destroy waits for it
    const ConsumerTimelineValue pending{ timeline.Handle(), 5u };
    context->Tick(std::span{ &pending, 1u });

    const GraphicsResource buffer = CreateBufferAndWait(DeviceLocalBufferInfo(), {});
    rhi::OperationFuture destroy = context->DestroyResource(buffer);
    EXPECT_EQ(context->Wait(destroy, k_ShortWaitNs), rhi::FutureState::Pending);

    rhi::ResourceFuture<GraphicsResource> reference = context->ReferenceResource(buffer);
    EXPECT_EQ(context->Wait(reference, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(reference.Error(), rhi::ResourceError::ResourceRetiring);

    ASSERT_TRUE(timeline.SetValue(5u).IsSuccess());
    context->Tick(std::span{ &pending, 1u });
    EXPECT_EQ(context->Wait(destroy, k_TimeoutNs), rhi::FutureState::Complete);
    EXPECT_EQ(context->Wait(context->UnregisterConsumerTimeline(timeline.Handle()), k_TimeoutNs), rhi::FutureState::Complete);
}

TEST_F(ResourceContextTest, ReleasingAReferenceLeavesTheResourceAlive)
{
    const std::vector<uint32_t> texels = MakeWordPattern(k_Size * k_Size, 32u);
    RhiImageResourceData data{};
    data.Data = std::as_bytes(std::span{ texels });
    data.Width = k_Size;
    data.Height = k_Size;

    rhi::ResourceFuture<GraphicsResource> original = context->CreateImage(ReadableImageInfo(), std::span{ &data, 1u }, ImageUsageBits::SampledImage);
    ASSERT_EQ(context->Wait(original, k_TimeoutNs), rhi::FutureState::Complete);
    const GraphicsResource image = original.Get();

    {
        rhi::ResourceFuture<GraphicsResource> reference = context->ReferenceResource(image);
        ASSERT_EQ(context->Wait(reference, k_TimeoutNs), rhi::FutureState::Complete);
    }

    // the image still works: a readback sees the uploaded texels
    EXPECT_EQ(ReadBackImageWords(image, k_SampledToSampled, k_ImageBytes), texels);

    // and the creator destroys it as before
    rhi::OperationFuture destroy = context->DestroyResource(image);
    EXPECT_EQ(context->Wait(destroy, k_TimeoutNs), rhi::FutureState::Complete);

    rhi::ResourceFuture<GraphicsResource> late = context->ReferenceResource(image);
    EXPECT_EQ(context->Wait(late, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(late.Error(), rhi::ResourceError::StaleResource);
}

TEST_F(ResourceContextTest, ManyReferencesReleaseTheirSlots)
{
    rhi::ResourceFuture<GraphicsResource> original = context->CreateImage(ReadableImageInfo());
    ASSERT_EQ(context->Wait(original, k_TimeoutNs), rhi::FutureState::Complete);
    const GraphicsResource image = original.Get();
    const int64_t liveBefore = context->Counters().FuturesLive;

    std::vector<rhi::ResourceFuture<GraphicsResource>> references;
    references.reserve(k_ReferenceCount);
    for (int32_t i = 0; i < k_ReferenceCount; ++i)
    {
        references.push_back(context->ReferenceResource(image));
    }

    for (const rhi::ResourceFuture<GraphicsResource>& reference : references)
    {
        ASSERT_EQ(context->Wait(reference, k_TimeoutNs), rhi::FutureState::Complete);
        EXPECT_EQ(reference.Get(), image);
    }

    EXPECT_EQ(context->Counters().FuturesLive, liveBefore + k_ReferenceCount);

    references.clear();
    EXPECT_EQ(context->Counters().FuturesLive, liveBefore);

    DestroyAndWait(image);
}
