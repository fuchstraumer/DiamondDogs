#include "Device.hpp"
#include "ResourceContext.hpp"
#include "ResourceContextFixture.hpp"
#include "ResourcePlacement.hpp"
#include "ResourceTypes.hpp"
#include "RhiContextVulkan.hpp"
#include "RhiResourceFlags.hpp"
#include "StartTestRhi.hpp"
#include <gtest/gtest.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    constexpr uint64_t k_WaitNs = 5'000'000'000u;
    constexpr size_t k_SmallBytes = 4096u;
    constexpr std::string_view k_PriorityFeature{ "VkPhysicalDeviceMemoryPriorityFeaturesEXT.memoryPriority" };
    constexpr std::string_view k_PageableFeature{ "VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT.pageableDeviceLocalMemory" };

    [[nodiscard]] BufferCreateInfo SmallBuffer(MemoryPriority priority);

    /** A context with device addresses on its own device, so that a test can decline an extension. */
    class PriorityContext
    {
    public:
        explicit PriorityContext(std::span<const std::string_view> declined);
        ~PriorityContext();

        [[nodiscard]] bool Started() const noexcept;
        [[nodiscard]] const rhi::Device& Device() noexcept;
        [[nodiscard]] ResourceContext& Context() noexcept;
        [[nodiscard]] GraphicsResource Create(MemoryPriority priority);
        /** Returns the text that identifies the VkDeviceMemory at the buffer's address, from the driver's reports. */
        [[nodiscard]] std::string MemoryOf(const GraphicsResource& buffer);

    private:
        rhi::RhiSystem system;
        rhi::RhiContext rhiContext;
        std::unique_ptr<ResourceContext> context;
    };
}

TEST(MemoryPriority, EachPriorityHasItsOwnMemoryBlocks)
{
    PriorityContext test({});

    ASSERT_TRUE(test.Started());

    if (!test.Device().IsFeatureEnabled(k_PriorityFeature) || !test.Device().HasExtension("VK_EXT_device_address_binding_report"))
    {
        GTEST_SKIP() << "this device has no memory priority, or cannot say which memory a buffer is in";
    }

    EXPECT_TRUE(test.Device().IsFeatureEnabled(k_PageableFeature));

    const std::string normal = test.MemoryOf(test.Create(MemoryPriority::Normal));
    const std::string low = test.MemoryOf(test.Create(MemoryPriority::Low));
    const std::string high = test.MemoryOf(test.Create(MemoryPriority::High));

    ASSERT_FALSE(normal.empty());
    EXPECT_NE(normal, low);
    EXPECT_NE(normal, high);
    EXPECT_NE(low, high);

    // the second buffer of a priority goes into the block of the first, not into an allocation of its own
    EXPECT_EQ(normal, test.MemoryOf(test.Create(MemoryPriority::Normal)));
    EXPECT_EQ(low, test.MemoryOf(test.Create(MemoryPriority::Low)));
    EXPECT_EQ(high, test.MemoryOf(test.Create(MemoryPriority::High)));
}

TEST(MemoryPriority, WithoutTheExtensionEveryPrioritySharesOneBlock)
{
    constexpr std::array<std::string_view, 1> k_Declined{ "VK_EXT_memory_priority" };
    PriorityContext test(k_Declined);

    ASSERT_TRUE(test.Started());
    EXPECT_FALSE(test.Device().IsFeatureEnabled(k_PriorityFeature));
    // it depends on VK_EXT_memory_priority
    EXPECT_FALSE(test.Device().IsFeatureEnabled(k_PageableFeature));

    const GraphicsResource normal = test.Create(MemoryPriority::Normal);
    const GraphicsResource low = test.Create(MemoryPriority::Low);
    const GraphicsResource high = test.Create(MemoryPriority::High);

    if (!test.Device().HasExtension("VK_EXT_device_address_binding_report"))
    {
        GTEST_SKIP() << "this device cannot say which memory a buffer is in";
    }

    ASSERT_FALSE(test.MemoryOf(normal).empty());
    EXPECT_EQ(test.MemoryOf(normal), test.MemoryOf(low));
    EXPECT_EQ(test.MemoryOf(normal), test.MemoryOf(high));
}

TEST_F(ResourceContextTest, ABufferOfEachPriorityHoldsItsData)
{
    constexpr uint32_t k_WordCount = 1024u;

    for (const MemoryPriority priority : { MemoryPriority::Low, MemoryPriority::Normal, MemoryPriority::High })
    {
        for (const ResourceDomain domain : { ResourceDomain::GPUOnly, ResourceDomain::CPUToGPU })
        {
            const std::vector<uint32_t> words = MakeWordPattern(k_WordCount, static_cast<uint32_t>(priority) * 77u);
            BufferCreateInfo info = SmallBuffer(priority);

            info.Domain = domain;
            info.Usage = BufferUsageBits::ComputeShaderSRV | BufferUsageBits::TransferSource;

            const std::array<RhiBufferResourceData, 1> data{ RhiBufferResourceData{ .Data = std::as_bytes(std::span{ words }) } };
            const GraphicsResource buffer = CreateBufferAndWait(info, data);

            EXPECT_EQ(ReadBackWords(buffer, k_SmallBytes), words) << "priority " << static_cast<int32_t>(priority);
            DestroyAndWait(buffer);
        }
    }
}

TEST_F(ResourceContextTest, AnImageAndAHeapTakeAPriority)
{
    for (const MemoryPriority priority : { MemoryPriority::Low, MemoryPriority::High })
    {
        ImageCreateInfo imageInfo{};

        imageInfo.Domain = ResourceDomain::GPUOnly;
        imageInfo.Priority = priority;
        imageInfo.Type = ImageType::Type2D;
        imageInfo.Format = ImageFormat{ ImageComponentFormats::RGBA8, ImageDataType::UNorm };
        imageInfo.Usage = ImageUsageBits::ComputeShaderSRV;
        imageInfo.Width = 64u;
        imageInfo.Height = 64u;
        imageInfo.Depth = 1u;

        rhi::ResourceFuture<GraphicsResource> image = context->CreateImage(imageInfo);

        ASSERT_EQ(context->Wait(image, k_TimeoutNs), rhi::FutureState::Complete);

        const rhi::placement::MemoryRequirements requirements = rhi::placement::GetImageMemoryRequirements(*context, imageInfo);
        const rhi::placement::MemoryHeapCreateInfo heapInfo
        {
            .Size = requirements.Size,
            .MemoryTypeBits = requirements.MemoryTypeBits,
            .Name = "PriorityHeap",
            .Priority = priority,
        };
        rhi::ResourceFuture<GraphicsResource> heap = rhi::placement::CreateMemoryHeap(*context, heapInfo);

        ASSERT_EQ(context->Wait(heap, k_TimeoutNs), rhi::FutureState::Complete);
        DestroyAndWait(image.Get());
        DestroyAndWait(heap.Get());
    }
}

TEST_F(ResourceContextTest, AnInvalidPriorityFailsTheCreate)
{
    rhi::ResourceFuture<GraphicsResource> buffer = context->CreateBuffer(SmallBuffer(MemoryPriority::Invalid), {});

    EXPECT_EQ(context->Wait(buffer, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(buffer.Error(), rhi::ResourceError::InvalidCreateInfo);

    ImageCreateInfo imageInfo{};

    imageInfo.Domain = ResourceDomain::GPUOnly;
    imageInfo.Priority = MemoryPriority::Invalid;
    imageInfo.Type = ImageType::Type2D;
    imageInfo.Format = ImageFormat{ ImageComponentFormats::RGBA8, ImageDataType::UNorm };
    imageInfo.Usage = ImageUsageBits::ComputeShaderSRV;
    imageInfo.Width = 64u;
    imageInfo.Height = 64u;
    imageInfo.Depth = 1u;

    rhi::ResourceFuture<GraphicsResource> image = context->CreateImage(imageInfo);

    EXPECT_EQ(context->Wait(image, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(image.Error(), rhi::ResourceError::InvalidCreateInfo);

    const rhi::placement::MemoryHeapCreateInfo heapInfo{ .Size = 65536u, .MemoryTypeBits = ~0u, .Priority = MemoryPriority::Invalid };
    rhi::ResourceFuture<GraphicsResource> heap = rhi::placement::CreateMemoryHeap(*context, heapInfo);

    EXPECT_EQ(context->Wait(heap, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(heap.Error(), rhi::ResourceError::InvalidCreateInfo);
}

namespace
{
    BufferCreateInfo SmallBuffer(MemoryPriority priority)
    {
        BufferCreateInfo info{};

        info.Domain = ResourceDomain::GPUOnly;
        info.Priority = priority;
        info.Usage = BufferUsageBits::ComputeShaderUAV;
        info.Size = k_SmallBytes;
        return info;
    }

    PriorityContext::PriorityContext(std::span<const std::string_view> declined)
    {
        const test_rhi::Needs needs{ .DeviceExtensions = test_rhi::k_GpuSpineExtensions, .Declined = declined };
        const rhi::RhiSystemResult started =
            test_rhi::StartTestRhi(system, "MemoryPriorityTests", rhi::ApiVersion::Latest, rhi::ValidationLayers::Full, needs);

        if (!started.Succeeded())
        {
            return;
        }

        rhiContext = rhi::MakeVulkanRhiContext(system, true);
        context = std::make_unique<ResourceContext>();

        const ResourceContextCreateInfo createInfo{ .Context = &rhiContext, .DeviceAddressesEnabled = true };

        if (context->Initialize(createInfo) != ResourceContextError::Success)
        {
            context.reset();
        }
    }

    PriorityContext::~PriorityContext() = default;

    bool PriorityContext::Started() const noexcept
    {
        return context != nullptr;
    }

    const rhi::Device& PriorityContext::Device() noexcept
    {
        return *system.GetDevice();
    }

    ResourceContext& PriorityContext::Context() noexcept
    {
        return *context;
    }

    GraphicsResource PriorityContext::Create(MemoryPriority priority)
    {
        BufferCreateInfo info = SmallBuffer(priority);

        info.Usage = BufferUsageBits::ComputeShaderUAV | BufferUsageBits::DeviceAddress;

        rhi::ResourceFuture<GraphicsResource> buffer = context->CreateBuffer(info, {});

        EXPECT_EQ(context->Wait(buffer, k_WaitNs), rhi::FutureState::Complete);
        return buffer.Get();
    }

    std::string PriorityContext::MemoryOf(const GraphicsResource& buffer)
    {
        constexpr std::string_view k_MemoryLine{ "VK_OBJECT_TYPE_DEVICE_MEMORY" };
        const std::string text = Device().DescribeDeviceAddress(buffer.DeviceAddress);
        const size_t begin = text.find(k_MemoryLine);

        if (begin == std::string::npos)
        {
            ADD_FAILURE() << "no memory object at this address:\n" << text;
            return std::string{};
        }

        return text.substr(begin, text.find('\n', begin) - begin);
    }
}
