#include "CommandBuffer.hpp"
#include "CommandPool.hpp"
#include "Device.hpp"
#include "Fence.hpp"
#include "Queue.hpp"
#include "ResourceBarriers.hpp"
#include "ResourceContext.hpp"
#include "ResourceContextFixture.hpp"
#include "ResourceContextVideo.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiContext.hpp"
#include "RhiContextVulkan.hpp"
#include "RhiFlags.hpp"
#include "RhiResourceFlags.hpp"
#include "RhiSystem.hpp"
#include "RhiSystemStart.hpp"
#include "RhiTypes.hpp"
#include "StartTestRhi.hpp"
#include <gtest/gtest.h>
#include <array>
#include <cstdint>
#include <cstring>
#include <format>
#include <iostream>
#include <memory>
#include <span>
#include <vector>
#include <vulkan/vulkan_core.h>

// Video encode resources. The video tests start their own device, because the device of ResourceContextTest does not
// ask for the video extensions. A test skips itself when its device made no HEVC encode queue.

namespace
{
    constexpr uint64_t k_TimeoutNs = 5'000'000'000ull;
    constexpr uint32_t k_EncodeWidth = 1920u;
    constexpr uint32_t k_EncodeHeight = 1088u;
    constexpr uint32_t k_PlaneImageSize = 128u;
    constexpr uint32_t k_ChromaSize = k_PlaneImageSize / 2u;
    constexpr size_t k_LumaBytes = size_t{ k_PlaneImageSize } * k_PlaneImageSize;
    constexpr size_t k_ChromaBytes = size_t{ k_ChromaSize } * k_ChromaSize * 2u;
    constexpr size_t k_BitstreamBytes = 1024u * 1024u;
    // the value of STD_VIDEO_H265_PROFILE_IDC_MAIN
    constexpr int32_t k_HevcMainProfileIdc = 1;

    constexpr rhi::DeviceNeed k_VideoExtensions[]
    {
        rhi::DeviceNeed{ .Name = "VK_KHR_video_queue", .Level = rhi::DeviceNeedLevel::Wanted },
        rhi::DeviceNeed{ .Name = "VK_KHR_video_encode_queue", .Level = rhi::DeviceNeedLevel::Wanted },
        rhi::DeviceNeed{ .Name = "VK_KHR_video_encode_h265", .Level = rhi::DeviceNeedLevel::Wanted },
    };

    // the plane write shader needs the extended storage image formats for r8 and rg8
    constexpr rhi::DeviceNeed k_VideoFeatures[]
    {
        rhi::DeviceNeed{ .Name = "VkPhysicalDeviceFeatures.shaderStorageImageExtendedFormats", .Level = rhi::DeviceNeedLevel::Wanted },
    };

    // write_planes.comp: writes a known pattern to both planes of an NV12 image, through one view for each plane
    //   #version 450
    //   layout(local_size_x = 8, local_size_y = 8) in;
    //   layout(set = 0, binding = 0, r8) uniform writeonly image2D lumaPlane;
    //   layout(set = 0, binding = 1, rg8) uniform writeonly image2D chromaPlane;
    //   float byteValue(uint value) { return float(value & 255u) / 255.0; }
    //   void main()
    //   {
    //       ivec2 texel = ivec2(gl_GlobalInvocationID.xy);
    //       uint x = uint(texel.x);
    //       uint y = uint(texel.y);
    //       if (texel.x < 128 && texel.y < 128)
    //       {
    //           imageStore(lumaPlane, texel, vec4(byteValue(x * 7u + y * 13u), 0.0, 0.0, 0.0));
    //       }
    //       if (texel.x < 64 && texel.y < 64)
    //       {
    //           imageStore(chromaPlane, texel, vec4(byteValue(x * 5u + y * 3u + 1u), byteValue(x * 11u + y * 17u + 2u), 0.0, 0.0));
    //       }
    //   }
    constexpr uint32_t k_WritePlanesSpirv[] =
    {
        0x07230203, 0x00010000, 0x000d000b, 0x00000072, 0x00000000, 0x00020011,
        0x00000001, 0x00020011, 0x00000031, 0x0006000b, 0x00000001, 0x4c534c47,
        0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
        0x0006000f, 0x00000005, 0x00000004, 0x6e69616d, 0x00000000, 0x0000001b,
        0x00060010, 0x00000004, 0x00000011, 0x00000008, 0x00000008, 0x00000001,
        0x00030003, 0x00000002, 0x000001c2, 0x000a0004, 0x475f4c47, 0x4c474f4f,
        0x70635f45, 0x74735f70, 0x5f656c79, 0x656e696c, 0x7269645f, 0x69746365,
        0x00006576, 0x00080004, 0x475f4c47, 0x4c474f4f, 0x6e695f45, 0x64756c63,
        0x69645f65, 0x74636572, 0x00657669, 0x00040005, 0x00000004, 0x6e69616d,
        0x00000000, 0x00060005, 0x0000000b, 0x65747962, 0x756c6156, 0x31752865,
        0x0000003b, 0x00040005, 0x0000000a, 0x756c6176, 0x00000065, 0x00040005,
        0x00000018, 0x65786574, 0x0000006c, 0x00080005, 0x0000001b, 0x475f6c67,
        0x61626f6c, 0x766e496c, 0x7461636f, 0x496e6f69, 0x00000044, 0x00030005,
        0x00000020, 0x00000078, 0x00030005, 0x00000026, 0x00000079, 0x00050005,
        0x0000003a, 0x616d756c, 0x6e616c50, 0x00000065, 0x00040005, 0x00000044,
        0x61726170, 0x0000006d, 0x00050005, 0x00000057, 0x6f726863, 0x6c50616d,
        0x00656e61, 0x00040005, 0x00000062, 0x61726170, 0x0000006d, 0x00040005,
        0x0000006d, 0x61726170, 0x0000006d, 0x00040047, 0x0000001b, 0x0000000b,
        0x0000001c, 0x00030047, 0x0000003a, 0x00000019, 0x00040047, 0x0000003a,
        0x00000021, 0x00000000, 0x00040047, 0x0000003a, 0x00000022, 0x00000000,
        0x00030047, 0x00000057, 0x00000019, 0x00040047, 0x00000057, 0x00000021,
        0x00000001, 0x00040047, 0x00000057, 0x00000022, 0x00000000, 0x00040047,
        0x00000071, 0x0000000b, 0x00000019, 0x00020013, 0x00000002, 0x00030021,
        0x00000003, 0x00000002, 0x00040015, 0x00000006, 0x00000020, 0x00000000,
        0x00040020, 0x00000007, 0x00000007, 0x00000006, 0x00030016, 0x00000008,
        0x00000020, 0x00040021, 0x00000009, 0x00000008, 0x00000007, 0x0004002b,
        0x00000006, 0x0000000e, 0x000000ff, 0x0004002b, 0x00000008, 0x00000011,
        0x437f0000, 0x00040015, 0x00000015, 0x00000020, 0x00000001, 0x00040017,
        0x00000016, 0x00000015, 0x00000002, 0x00040020, 0x00000017, 0x00000007,
        0x00000016, 0x00040017, 0x00000019, 0x00000006, 0x00000003, 0x00040020,
        0x0000001a, 0x00000001, 0x00000019, 0x0004003b, 0x0000001a, 0x0000001b,
        0x00000001, 0x00040017, 0x0000001c, 0x00000006, 0x00000002, 0x0004002b,
        0x00000006, 0x00000021, 0x00000000, 0x00040020, 0x00000022, 0x00000007,
        0x00000015, 0x0004002b, 0x00000006, 0x00000027, 0x00000001, 0x00020014,
        0x0000002b, 0x0004002b, 0x00000015, 0x0000002e, 0x00000080, 0x00090019,
        0x00000038, 0x00000008, 0x00000001, 0x00000000, 0x00000000, 0x00000000,
        0x00000002, 0x0000000f, 0x00040020, 0x00000039, 0x00000000, 0x00000038,
        0x0004003b, 0x00000039, 0x0000003a, 0x00000000, 0x0004002b, 0x00000006,
        0x0000003e, 0x00000007, 0x0004002b, 0x00000006, 0x00000041, 0x0000000d,
        0x0004002b, 0x00000008, 0x00000046, 0x00000000, 0x00040017, 0x00000047,
        0x00000008, 0x00000004, 0x0004002b, 0x00000015, 0x0000004b, 0x00000040,
        0x00090019, 0x00000055, 0x00000008, 0x00000001, 0x00000000, 0x00000000,
        0x00000000, 0x00000002, 0x0000000d, 0x00040020, 0x00000056, 0x00000000,
        0x00000055, 0x0004003b, 0x00000056, 0x00000057, 0x00000000, 0x0004002b,
        0x00000006, 0x0000005b, 0x00000005, 0x0004002b, 0x00000006, 0x0000005e,
        0x00000003, 0x0004002b, 0x00000006, 0x00000065, 0x0000000b, 0x0004002b,
        0x00000006, 0x00000068, 0x00000011, 0x0004002b, 0x00000006, 0x0000006b,
        0x00000002, 0x0004002b, 0x00000006, 0x00000070, 0x00000008, 0x0006002c,
        0x00000019, 0x00000071, 0x00000070, 0x00000070, 0x00000027, 0x00050036,
        0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005,
        0x0004003b, 0x00000017, 0x00000018, 0x00000007, 0x0004003b, 0x00000007,
        0x00000020, 0x00000007, 0x0004003b, 0x00000007, 0x00000026, 0x00000007,
        0x0004003b, 0x00000007, 0x00000044, 0x00000007, 0x0004003b, 0x00000007,
        0x00000062, 0x00000007, 0x0004003b, 0x00000007, 0x0000006d, 0x00000007,
        0x0004003d, 0x00000019, 0x0000001d, 0x0000001b, 0x0007004f, 0x0000001c,
        0x0000001e, 0x0000001d, 0x0000001d, 0x00000000, 0x00000001, 0x0004007c,
        0x00000016, 0x0000001f, 0x0000001e, 0x0003003e, 0x00000018, 0x0000001f,
        0x00050041, 0x00000022, 0x00000023, 0x00000018, 0x00000021, 0x0004003d,
        0x00000015, 0x00000024, 0x00000023, 0x0004007c, 0x00000006, 0x00000025,
        0x00000024, 0x0003003e, 0x00000020, 0x00000025, 0x00050041, 0x00000022,
        0x00000028, 0x00000018, 0x00000027, 0x0004003d, 0x00000015, 0x00000029,
        0x00000028, 0x0004007c, 0x00000006, 0x0000002a, 0x00000029, 0x0003003e,
        0x00000026, 0x0000002a, 0x00050041, 0x00000022, 0x0000002c, 0x00000018,
        0x00000021, 0x0004003d, 0x00000015, 0x0000002d, 0x0000002c, 0x000500b1,
        0x0000002b, 0x0000002f, 0x0000002d, 0x0000002e, 0x000300f7, 0x00000031,
        0x00000000, 0x000400fa, 0x0000002f, 0x00000030, 0x00000031, 0x000200f8,
        0x00000030, 0x00050041, 0x00000022, 0x00000032, 0x00000018, 0x00000027,
        0x0004003d, 0x00000015, 0x00000033, 0x00000032, 0x000500b1, 0x0000002b,
        0x00000034, 0x00000033, 0x0000002e, 0x000200f9, 0x00000031, 0x000200f8,
        0x00000031, 0x000700f5, 0x0000002b, 0x00000035, 0x0000002f, 0x00000005,
        0x00000034, 0x00000030, 0x000300f7, 0x00000037, 0x00000000, 0x000400fa,
        0x00000035, 0x00000036, 0x00000037, 0x000200f8, 0x00000036, 0x0004003d,
        0x00000038, 0x0000003b, 0x0000003a, 0x0004003d, 0x00000016, 0x0000003c,
        0x00000018, 0x0004003d, 0x00000006, 0x0000003d, 0x00000020, 0x00050084,
        0x00000006, 0x0000003f, 0x0000003d, 0x0000003e, 0x0004003d, 0x00000006,
        0x00000040, 0x00000026, 0x00050084, 0x00000006, 0x00000042, 0x00000040,
        0x00000041, 0x00050080, 0x00000006, 0x00000043, 0x0000003f, 0x00000042,
        0x0003003e, 0x00000044, 0x00000043, 0x00050039, 0x00000008, 0x00000045,
        0x0000000b, 0x00000044, 0x00070050, 0x00000047, 0x00000048, 0x00000045,
        0x00000046, 0x00000046, 0x00000046, 0x00040063, 0x0000003b, 0x0000003c,
        0x00000048, 0x000200f9, 0x00000037, 0x000200f8, 0x00000037, 0x00050041,
        0x00000022, 0x00000049, 0x00000018, 0x00000021, 0x0004003d, 0x00000015,
        0x0000004a, 0x00000049, 0x000500b1, 0x0000002b, 0x0000004c, 0x0000004a,
        0x0000004b, 0x000300f7, 0x0000004e, 0x00000000, 0x000400fa, 0x0000004c,
        0x0000004d, 0x0000004e, 0x000200f8, 0x0000004d, 0x00050041, 0x00000022,
        0x0000004f, 0x00000018, 0x00000027, 0x0004003d, 0x00000015, 0x00000050,
        0x0000004f, 0x000500b1, 0x0000002b, 0x00000051, 0x00000050, 0x0000004b,
        0x000200f9, 0x0000004e, 0x000200f8, 0x0000004e, 0x000700f5, 0x0000002b,
        0x00000052, 0x0000004c, 0x00000037, 0x00000051, 0x0000004d, 0x000300f7,
        0x00000054, 0x00000000, 0x000400fa, 0x00000052, 0x00000053, 0x00000054,
        0x000200f8, 0x00000053, 0x0004003d, 0x00000055, 0x00000058, 0x00000057,
        0x0004003d, 0x00000016, 0x00000059, 0x00000018, 0x0004003d, 0x00000006,
        0x0000005a, 0x00000020, 0x00050084, 0x00000006, 0x0000005c, 0x0000005a,
        0x0000005b, 0x0004003d, 0x00000006, 0x0000005d, 0x00000026, 0x00050084,
        0x00000006, 0x0000005f, 0x0000005d, 0x0000005e, 0x00050080, 0x00000006,
        0x00000060, 0x0000005c, 0x0000005f, 0x00050080, 0x00000006, 0x00000061,
        0x00000060, 0x00000027, 0x0003003e, 0x00000062, 0x00000061, 0x00050039,
        0x00000008, 0x00000063, 0x0000000b, 0x00000062, 0x0004003d, 0x00000006,
        0x00000064, 0x00000020, 0x00050084, 0x00000006, 0x00000066, 0x00000064,
        0x00000065, 0x0004003d, 0x00000006, 0x00000067, 0x00000026, 0x00050084,
        0x00000006, 0x00000069, 0x00000067, 0x00000068, 0x00050080, 0x00000006,
        0x0000006a, 0x00000066, 0x00000069, 0x00050080, 0x00000006, 0x0000006c,
        0x0000006a, 0x0000006b, 0x0003003e, 0x0000006d, 0x0000006c, 0x00050039,
        0x00000008, 0x0000006e, 0x0000000b, 0x0000006d, 0x00070050, 0x00000047,
        0x0000006f, 0x00000063, 0x0000006e, 0x00000046, 0x00000046, 0x00040063,
        0x00000058, 0x00000059, 0x0000006f, 0x000200f9, 0x00000054, 0x000200f8,
        0x00000054, 0x000100fd, 0x00010038, 0x00050036, 0x00000008, 0x0000000b,
        0x00000000, 0x00000009, 0x00030037, 0x00000007, 0x0000000a, 0x000200f8,
        0x0000000c, 0x0004003d, 0x00000006, 0x0000000d, 0x0000000a, 0x000500c7,
        0x00000006, 0x0000000f, 0x0000000d, 0x0000000e, 0x00040070, 0x00000008,
        0x00000010, 0x0000000f, 0x00050088, 0x00000008, 0x00000012, 0x00000010,
        0x00000011, 0x000200fe, 0x00000012, 0x00010038,
    };

    /** One HEVC Main, 4:2:0, 8-bit profile in a profile list. The pointers inside point at the other members, so the
     *  object is not copied or moved. */
    struct HevcMainProfile
    {
        HevcMainProfile() noexcept;
        HevcMainProfile(const HevcMainProfile&) = delete;
        HevcMainProfile& operator=(const HevcMainProfile&) = delete;

        VkVideoEncodeH265ProfileInfoKHR H265{};
        VkVideoProfileInfoKHR Profile{};
        VkVideoProfileListInfoKHR List{};
    };

    [[nodiscard]] uint8_t LumaByte(uint32_t x, uint32_t y) noexcept;
    [[nodiscard]] uint8_t ChromaByte(uint32_t x, uint32_t y, uint32_t channel) noexcept;
    [[nodiscard]] ImageCreateInfo Nv12Info(uint32_t width, uint32_t height, ImageUsageBits usage);
    [[nodiscard]] BufferCreateInfo BitstreamInfo();
}

/** One headless device for the whole suite, started with the video extensions as Wanted, and a fresh context for every test. */
class VideoResourceTest : public ::testing::Test
{
public:
    static void SetUpTestSuite()
    {
        const test_rhi::Needs needs
        {
            .DeviceExtensions = k_VideoExtensions,
            .Features = k_VideoFeatures,
        };

        rhiSystem = std::make_unique<rhi::RhiSystem>();
        const rhi::RhiSystemResult started = test_rhi::StartTestRhi(*rhiSystem, "VideoResourceTests", rhi::ApiVersion::Latest, rhi::ValidationLayers::Full, needs);

        if (!started.Succeeded())
        {
            std::cerr << std::format("VideoResourceTests: RhiSystem did not start: {}: {}\n", started.Subject, started.Detail);
            rhiSystem.reset();
            return;
        }

        rhiContext = rhi::MakeVulkanRhiContext(*rhiSystem, true);
    }

    static void TearDownTestSuite()
    {
        rhiContext = rhi::RhiContext{};
        rhiSystem.reset();
    }

protected:
    void SetUp() override
    {
        ASSERT_NE(rhiSystem, nullptr);

        if (rhiSystem->GetDevice()->GetVideoEncodeQueueCount() == 0u)
        {
            GTEST_SKIP() << "the device made no HEVC video encode queue";
        }

        context = std::make_unique<ResourceContext>();
        const ResourceContextCreateInfo createInfo{ .Context = &rhiContext };
        ASSERT_EQ(context->Initialize(createInfo), ResourceContextError::Success);
    }

    void TearDown() override
    {
        // destroys every resource the test left alive, which is part of what the suite checks
        context.reset();
    }

    void destroyAndWait(const GraphicsResource& resource)
    {
        rhi::OperationFuture reply = context->DestroyResource(resource);
        EXPECT_EQ(context->Wait(reply, k_TimeoutNs), rhi::FutureState::Complete);
    }

    GraphicsResource createReadbackBuffer(size_t size_bytes)
    {
        BufferCreateInfo info{};
        info.Domain = ResourceDomain::GPUToCPU;
        info.Usage = BufferUsageBits::TransferDestination;
        info.Size = size_bytes;
        rhi::ResourceFuture<GraphicsResource> reply = context->CreateBuffer(info, {});
        EXPECT_EQ(context->Wait(reply, k_TimeoutNs), rhi::FutureState::Complete);
        return reply.Get();
    }

    /** Reads the bytes of a readback buffer, and destroys the buffer. */
    std::vector<uint8_t> readBytesAndDestroy(const GraphicsResource& readback, size_t size_bytes)
    {
        rhi::ResourceFuture<void*> mapReply = context->MapBuffer(readback, size_bytes, 0u);
        EXPECT_EQ(context->Wait(mapReply, k_TimeoutNs), rhi::FutureState::Complete);
        std::vector<uint8_t> bytes(size_bytes);

        if (mapReply.Get() != nullptr)
        {
            std::memcpy(bytes.data(), mapReply.Get(), size_bytes);
        }

        rhi::OperationFuture unmapReply = context->UnmapBuffer(readback, size_bytes, 0u);
        EXPECT_EQ(context->Wait(unmapReply, k_TimeoutNs), rhi::FutureState::Complete);
        destroyAndWait(readback);
        return bytes;
    }

    static std::unique_ptr<rhi::RhiSystem> rhiSystem;
    static rhi::RhiContext rhiContext;
    std::unique_ptr<ResourceContext> context;
};

std::unique_ptr<rhi::RhiSystem> VideoResourceTest::rhiSystem = nullptr;
rhi::RhiContext VideoResourceTest::rhiContext{};

TEST_F(VideoResourceTest, EncodeSourceAndDpbImagesAreMade)
{
    HevcMainProfile profile;

    const ImageUsageBits sourceUsage = ImageUsageBits::VideoEncodeSource | ImageUsageBits::ComputeShaderUAV;
    rhi::ResourceFuture<GraphicsResource> source = rhi::video::CreateVideoImage(*context, Nv12Info(k_EncodeWidth, k_EncodeHeight, sourceUsage), profile.List);
    rhi::ResourceFuture<GraphicsResource> dpb = rhi::video::CreateVideoImage(*context, Nv12Info(k_EncodeWidth, k_EncodeHeight, ImageUsageBits::VideoEncodeDpb), profile.List);

    ASSERT_EQ(context->Wait(source, k_TimeoutNs), rhi::FutureState::Complete) << rhi::ToString(source.Error());
    ASSERT_EQ(context->Wait(dpb, k_TimeoutNs), rhi::FutureState::Complete) << rhi::ToString(dpb.Error());

    EXPECT_EQ(source.Get().Type, ResourceType::Image);
    EXPECT_NE(source.Get().VkHandle, 0u);
    EXPECT_EQ(source.Get().VkViewHandle, 0u);
    EXPECT_EQ(source.Description().ImageUsage, sourceUsage);
    EXPECT_EQ(source.Description().Format.ComponentFormat, ImageComponentFormats::G8_B8R8_2Plane420);
    EXPECT_EQ(dpb.Description().ImageUsage, ImageUsageBits::VideoEncodeDpb);
    EXPECT_NE(source.Get().VkHandle, dpb.Get().VkHandle);

    destroyAndWait(source.Get());
    destroyAndWait(dpb.Get());
}

TEST_F(VideoResourceTest, BitstreamBufferIsHostVisibleAndMaps)
{
    HevcMainProfile profile;

    rhi::ResourceFuture<GraphicsResource> bitstream = rhi::video::CreateVideoBuffer(*context, BitstreamInfo(), profile.List);
    ASSERT_EQ(context->Wait(bitstream, k_TimeoutNs), rhi::FutureState::Complete) << rhi::ToString(bitstream.Error());
    EXPECT_EQ(bitstream.Description().BufferUsage, BufferUsageBits::VideoEncodeDestination);

    rhi::ResourceFuture<void*> mapReply = context->MapBuffer(bitstream.Get(), k_BitstreamBytes, 0u);
    ASSERT_EQ(context->Wait(mapReply, k_TimeoutNs), rhi::FutureState::Complete) << rhi::ToString(mapReply.Error());
    EXPECT_NE(mapReply.Get(), nullptr);

    rhi::OperationFuture unmapReply = context->UnmapBuffer(bitstream.Get(), k_BitstreamBytes, 0u);
    EXPECT_EQ(context->Wait(unmapReply, k_TimeoutNs), rhi::FutureState::Complete);

    destroyAndWait(bitstream.Get());
}

TEST_F(VideoResourceTest, ReferenceNamesAVideoImage)
{
    HevcMainProfile profile;

    rhi::ResourceFuture<GraphicsResource> image = rhi::video::CreateVideoImage(*context, Nv12Info(k_PlaneImageSize, k_PlaneImageSize, ImageUsageBits::VideoEncodeDpb), profile.List);
    ASSERT_EQ(context->Wait(image, k_TimeoutNs), rhi::FutureState::Complete) << rhi::ToString(image.Error());

    rhi::ResourceFuture<GraphicsResource> reference = context->ReferenceResource(image.Get());
    ASSERT_EQ(context->Wait(reference, k_TimeoutNs), rhi::FutureState::Complete);
    EXPECT_EQ(reference.Get(), image.Get());
    EXPECT_EQ(reference.Description().ImageUsage, ImageUsageBits::VideoEncodeDpb);
    EXPECT_EQ(reference.Description().Format.ComponentFormat, ImageComponentFormats::G8_B8R8_2Plane420);
    EXPECT_EQ(reference.Description().InitialUsage, ImageUsageBits::Invalid);

    destroyAndWait(image.Get());
}

TEST_F(VideoResourceTest, WholeImageViewsTakeTheVideoUsages)
{
    HevcMainProfile profile;

    const ImageUsageBits sourceUsage = ImageUsageBits::VideoEncodeSource | ImageUsageBits::ComputeShaderUAV;
    rhi::ResourceFuture<GraphicsResource> source = rhi::video::CreateVideoImage(*context, Nv12Info(k_EncodeWidth, k_EncodeHeight, sourceUsage), profile.List);
    rhi::ResourceFuture<GraphicsResource> dpb = rhi::video::CreateVideoImage(*context, Nv12Info(k_EncodeWidth, k_EncodeHeight, ImageUsageBits::VideoEncodeDpb), profile.List);
    ASSERT_EQ(context->Wait(source, k_TimeoutNs), rhi::FutureState::Complete) << rhi::ToString(source.Error());
    ASSERT_EQ(context->Wait(dpb, k_TimeoutNs), rhi::FutureState::Complete) << rhi::ToString(dpb.Error());

    ImageViewCreateInfo sourceView{};
    sourceView.ViewType = ImageViewType::Type2D;
    sourceView.Range = ImageRange{ ImageAspectFlags::Color, 0u, 1u, 0u, 1u };
    sourceView.Usage = ImageUsageBits::VideoEncodeSource;

    ImageViewCreateInfo dpbView = sourceView;
    dpbView.Range.AspectMask = ImageAspectFlags::None;
    dpbView.Usage = ImageUsageBits::VideoEncodeDpb;

    // the storage usage of the source image is refused on a whole-image view
    ImageViewCreateInfo storageView = sourceView;
    storageView.Usage = ImageUsageBits::VideoEncodeSource | ImageUsageBits::ComputeShaderUAV;

    rhi::ResourceFuture<GraphicsResource> sourceReply = context->CreateImageView(source.Get(), sourceView);
    rhi::ResourceFuture<GraphicsResource> dpbReply = context->CreateImageView(dpb.Get(), dpbView);
    rhi::ResourceFuture<GraphicsResource> storageReply = context->CreateImageView(source.Get(), storageView);

    ASSERT_EQ(context->Wait(sourceReply, k_TimeoutNs), rhi::FutureState::Complete) << rhi::ToString(sourceReply.Error());
    ASSERT_EQ(context->Wait(dpbReply, k_TimeoutNs), rhi::FutureState::Complete) << rhi::ToString(dpbReply.Error());
    EXPECT_EQ(context->Wait(storageReply, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(storageReply.Error(), rhi::ResourceError::InvalidCreateInfo);

    EXPECT_EQ(sourceReply.Get().Type, ResourceType::ImageView);
    EXPECT_NE(sourceReply.Get().VkViewHandle, 0u);
    EXPECT_EQ(sourceReply.Get().VkHandle, source.Get().VkHandle);
    EXPECT_NE(dpbReply.Get().VkViewHandle, 0u);

    // the images retire their views with them
    destroyAndWait(source.Get());
    destroyAndWait(dpb.Get());
}

/** Plane views made with CreateImageView, a compute shader that writes both planes, and a readback of each plane. */
class VideoPlaneTest : public VideoResourceTest
{
protected:
    void SetUp() override
    {
        VideoResourceTest::SetUp();

        if (IsSkipped())
        {
            return;
        }

        device = rhiSystem->GetDevice();
        vkDevice = device->Handle().As<VkDevice>();

        // the plane views need storage on both plane formats
        const VkPhysicalDevice physicalDevice = device->GetPhysicalDevice().As<VkPhysicalDevice>();
        VkFormatProperties lumaFormat{};
        VkFormatProperties chromaFormat{};
        vkGetPhysicalDeviceFormatProperties(physicalDevice, VK_FORMAT_R8_UNORM, &lumaFormat);
        vkGetPhysicalDeviceFormatProperties(physicalDevice, VK_FORMAT_R8G8_UNORM, &chromaFormat);
        const bool hasStorage = (lumaFormat.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0u &&
                                (chromaFormat.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0u;
        if (!hasStorage)
        {
            GTEST_SKIP() << "the device has no storage image support for R8_UNORM and R8G8_UNORM";
        }

        queue = device->GetGeneralQueue();
        commandPool = std::make_unique<rhi::CommandPool>(device->Handle(), rhi::CommandPool::Type::Graphics, device->GetQueueFamilyIndices().Graphics);
        ASSERT_TRUE(commandPool->AllocateCommandBuffers(1).IsSuccess());

        const VkShaderModuleCreateInfo moduleInfo{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, sizeof(k_WritePlanesSpirv), k_WritePlanesSpirv };
        ASSERT_EQ(vkCreateShaderModule(vkDevice, &moduleInfo, nullptr, &module), VK_SUCCESS);

        const std::array<VkDescriptorSetLayoutBinding, 2> bindings
        {
            VkDescriptorSetLayoutBinding{ 0u, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1u, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
            VkDescriptorSetLayoutBinding{ 1u, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1u, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
        };
        const VkDescriptorSetLayoutCreateInfo setLayoutInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 2u, bindings.data() };
        ASSERT_EQ(vkCreateDescriptorSetLayout(vkDevice, &setLayoutInfo, nullptr, &setLayout), VK_SUCCESS);

        const VkPipelineLayoutCreateInfo pipelineLayoutInfo{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &setLayout, 0, nullptr };
        ASSERT_EQ(vkCreatePipelineLayout(vkDevice, &pipelineLayoutInfo, nullptr, &pipelineLayout), VK_SUCCESS);

        const VkComputePipelineCreateInfo pipelineInfo
        {
            VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, nullptr, 0,
            VkPipelineShaderStageCreateInfo{ VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, module, "main", nullptr },
            pipelineLayout, VK_NULL_HANDLE, 0
        };
        ASSERT_EQ(vkCreateComputePipelines(vkDevice, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &pipeline), VK_SUCCESS);

        const VkDescriptorPoolSize poolSize{ VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2u };
        const VkDescriptorPoolCreateInfo poolInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, 1u, 1u, &poolSize };
        ASSERT_EQ(vkCreateDescriptorPool(vkDevice, &poolInfo, nullptr, &descriptorPool), VK_SUCCESS);
    }

    void TearDown() override
    {
        if (device != nullptr)
        {
            device->WaitDeviceIdle();
            vkDestroyDescriptorPool(vkDevice, descriptorPool, nullptr);
            vkDestroyPipeline(vkDevice, pipeline, nullptr);
            vkDestroyPipelineLayout(vkDevice, pipelineLayout, nullptr);
            vkDestroyDescriptorSetLayout(vkDevice, setLayout, nullptr);
            vkDestroyShaderModule(vkDevice, module, nullptr);
        }

        commandPool.reset();
        VideoResourceTest::TearDown();
    }

    rhi::ResourceFuture<GraphicsResource> createPlaneView(const GraphicsResource& image, ImageFormat format, ImageAspectFlags plane)
    {
        // the usage of the view is storage only: the image also has the video encode usage, which a plane format has not
        ImageViewCreateInfo viewInfo{};
        viewInfo.ViewType = ImageViewType::Type2D;
        viewInfo.Range = ImageRange{ plane, 0u, 1u, 0u, 1u };
        viewInfo.FormatOverride = format;
        viewInfo.Usage = ImageUsageBits::ComputeShaderUAV;

        rhi::ResourceFuture<GraphicsResource> reply = context->CreateImageView(image, viewInfo);
        EXPECT_EQ(context->Wait(reply, k_TimeoutNs), rhi::FutureState::Complete) << rhi::ToString(reply.Error());
        return reply;
    }

    void recordBarrier(rhi::CommandBuffer& cmd, ImageUsageBits before, ImageUsageBits after, const GraphicsResource& image)
    {
        // the planes of a non-disjoint image share one layout, and a barrier on it names the color aspect
        const ImageBarrierInfo change{ rhi::ImageHandle{ image.VkHandle }, before, after, ImageRange{ ImageAspectFlags::Color, 0u, 1u, 0u, 1u } };
        std::array<rhi::ImageBarrier, 1> imageBarriers{};
        const UsageBarriers translated = TranslateUsageChanges({}, std::span{ &change, 1u }, imageBarriers);
        ASSERT_EQ(translated.ImageCount, 1);

        const rhi::DependencyInfo dependency{ {}, {}, std::span<const rhi::ImageBarrier>{ imageBarriers.data(), 1u } };
        cmd.Barrier(dependency);
    }

    rhi::Device* device{ nullptr };
    VkDevice vkDevice{ VK_NULL_HANDLE };
    rhi::QueueHandle queue;
    std::unique_ptr<rhi::CommandPool> commandPool;
    VkShaderModule module{ VK_NULL_HANDLE };
    VkDescriptorSetLayout setLayout{ VK_NULL_HANDLE };
    VkPipelineLayout pipelineLayout{ VK_NULL_HANDLE };
    VkPipeline pipeline{ VK_NULL_HANDLE };
    VkDescriptorPool descriptorPool{ VK_NULL_HANDLE };
};

TEST_F(VideoPlaneTest, ComputeWritesBothPlanesAndEveryByteReadsBack)
{
    HevcMainProfile profile;

    const ImageUsageBits usage = ImageUsageBits::VideoEncodeSource | ImageUsageBits::ComputeShaderUAV | ImageUsageBits::TransferSource;
    rhi::ResourceFuture<GraphicsResource> imageReply = rhi::video::CreateVideoImage(*context, Nv12Info(k_PlaneImageSize, k_PlaneImageSize, usage), profile.List);
    ASSERT_EQ(context->Wait(imageReply, k_TimeoutNs), rhi::FutureState::Complete) << rhi::ToString(imageReply.Error());
    const GraphicsResource image = imageReply.Get();
    const VkImage vkImage = reinterpret_cast<VkImage>(image.VkHandle);

    const rhi::ResourceFuture<GraphicsResource> lumaReply = createPlaneView(image, CommonFormats::R8_UNorm, ImageAspectFlags::Plane0);
    const rhi::ResourceFuture<GraphicsResource> chromaReply = createPlaneView(image, CommonFormats::RG8_UNorm, ImageAspectFlags::Plane1);
    ASSERT_EQ(lumaReply.State(), rhi::FutureState::Complete);
    ASSERT_EQ(chromaReply.State(), rhi::FutureState::Complete);
    EXPECT_EQ(lumaReply.Get().Type, ResourceType::ImageView);
    EXPECT_EQ(lumaReply.Get().VkHandle, image.VkHandle);
    EXPECT_EQ(chromaReply.Description().Format, CommonFormats::RG8_UNorm);

    const VkImageView lumaView = reinterpret_cast<VkImageView>(lumaReply.Get().VkViewHandle);
    const VkImageView chromaView = reinterpret_cast<VkImageView>(chromaReply.Get().VkViewHandle);
    ASSERT_NE(lumaView, static_cast<VkImageView>(VK_NULL_HANDLE));
    ASSERT_NE(chromaView, static_cast<VkImageView>(VK_NULL_HANDLE));

    VkDescriptorSet set = VK_NULL_HANDLE;
    const VkDescriptorSetAllocateInfo allocateInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, descriptorPool, 1, &setLayout };
    ASSERT_EQ(vkAllocateDescriptorSets(vkDevice, &allocateInfo, &set), VK_SUCCESS);

    const std::array<VkDescriptorImageInfo, 2> imageInfos
    {
        VkDescriptorImageInfo{ VK_NULL_HANDLE, lumaView, VK_IMAGE_LAYOUT_GENERAL },
        VkDescriptorImageInfo{ VK_NULL_HANDLE, chromaView, VK_IMAGE_LAYOUT_GENERAL },
    };
    const std::array<VkWriteDescriptorSet, 2> writes
    {
        VkWriteDescriptorSet{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 0u, 0u, 1u, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &imageInfos[0], nullptr, nullptr },
        VkWriteDescriptorSet{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 1u, 0u, 1u, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &imageInfos[1], nullptr, nullptr },
    };
    vkUpdateDescriptorSets(vkDevice, 2u, writes.data(), 0u, nullptr);

    const GraphicsResource lumaReadback = createReadbackBuffer(k_LumaBytes);
    const GraphicsResource chromaReadback = createReadbackBuffer(k_ChromaBytes);

    rhi::CommandBuffer cmd(commandPool->GetCommandBuffer(0));
    ASSERT_TRUE(cmd.Begin().IsSuccess());

    recordBarrier(cmd, ImageUsageBits::Discard, ImageUsageBits::ComputeShaderUAV, image);

    const VkCommandBuffer vkCmd = cmd.Handle().As<VkCommandBuffer>();
    vkCmdBindPipeline(vkCmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(vkCmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout, 0, 1, &set, 0, nullptr);
    vkCmdDispatch(vkCmd, k_PlaneImageSize / 8u, k_PlaneImageSize / 8u, 1u);

    recordBarrier(cmd, ImageUsageBits::ComputeShaderUAV, ImageUsageBits::TransferSource, image);

    // each plane has its own copy, with the plane aspect, and the extent of that plane
    const VkBufferImageCopy lumaCopy{ 0u, 0u, 0u, VkImageSubresourceLayers{ VK_IMAGE_ASPECT_PLANE_0_BIT, 0u, 0u, 1u }, VkOffset3D{ 0, 0, 0 }, VkExtent3D{ k_PlaneImageSize, k_PlaneImageSize, 1u } };
    const VkBufferImageCopy chromaCopy{ 0u, 0u, 0u, VkImageSubresourceLayers{ VK_IMAGE_ASPECT_PLANE_1_BIT, 0u, 0u, 1u }, VkOffset3D{ 0, 0, 0 }, VkExtent3D{ k_ChromaSize, k_ChromaSize, 1u } };
    vkCmdCopyImageToBuffer(vkCmd, vkImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, reinterpret_cast<VkBuffer>(lumaReadback.VkHandle), 1u, &lumaCopy);
    vkCmdCopyImageToBuffer(vkCmd, vkImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, reinterpret_cast<VkBuffer>(chromaReadback.VkHandle), 1u, &chromaCopy);

    // the transfer writes must reach the host that reads them after the fence wait
    const rhi::GlobalBarrier toHost{ rhi::PipelineStage::AllTransfer, rhi::Access::TransferWrite, rhi::PipelineStage::Host, rhi::Access::HostRead };
    cmd.Barrier(rhi::DependencyInfo{ std::span{ &toHost, 1u }, {}, {} });
    ASSERT_TRUE(cmd.End().IsSuccess());

    rhi::Fence fence(device->Handle());
    const rhi::CommandBufferHandle cmdHandle = cmd.Handle();
    const rhi::SubmitInfo submit{ {}, std::span{ &cmdHandle, 1u }, {} };
    ASSERT_TRUE(rhi::QueueSubmit(queue, submit, fence.Handle()).IsSuccess());
    ASSERT_TRUE(fence.Wait(k_TimeoutNs));

    const std::vector<uint8_t> luma = readBytesAndDestroy(lumaReadback, k_LumaBytes);
    const std::vector<uint8_t> chroma = readBytesAndDestroy(chromaReadback, k_ChromaBytes);

    int32_t lumaMismatches = 0;
    for (uint32_t y = 0; y < k_PlaneImageSize; ++y)
    {
        for (uint32_t x = 0; x < k_PlaneImageSize; ++x)
        {
            if (luma[size_t{ y } * k_PlaneImageSize + x] != LumaByte(x, y))
            {
                ++lumaMismatches;
            }
        }
    }

    int32_t chromaMismatches = 0;
    for (uint32_t y = 0; y < k_ChromaSize; ++y)
    {
        for (uint32_t x = 0; x < k_ChromaSize; ++x)
        {
            const size_t offset = (size_t{ y } * k_ChromaSize + x) * 2u;
            if (chroma[offset] != ChromaByte(x, y, 0u) || chroma[offset + 1u] != ChromaByte(x, y, 1u))
            {
                ++chromaMismatches;
            }
        }
    }

    EXPECT_EQ(lumaMismatches, 0);
    EXPECT_EQ(chromaMismatches, 0);

    // the image takes both plane views with it
    device->WaitDeviceIdle();
    const int64_t retiredBefore = context->Counters().ResourcesRetired;
    destroyAndWait(image);
    EXPECT_EQ(context->Counters().ResourcesRetired - retiredBefore, 3);
}

// the refusals do not need a video device, so they run on the plain device of ResourceContextTest

TEST_F(ResourceContextTest, PlainCreateRefusesEveryVideoUsage)
{
    rhi::ResourceFuture<GraphicsResource> source = context->CreateImage(Nv12Info(64u, 64u, ImageUsageBits::VideoEncodeSource));
    EXPECT_EQ(context->Wait(source, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(source.Error(), rhi::ResourceError::InvalidCreateInfo);

    rhi::ResourceFuture<GraphicsResource> dpb = context->CreateImage(Nv12Info(64u, 64u, ImageUsageBits::VideoEncodeDpb));
    EXPECT_EQ(context->Wait(dpb, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(dpb.Error(), rhi::ResourceError::InvalidCreateInfo);

    rhi::ResourceFuture<GraphicsResource> bitstream = context->CreateBuffer(BitstreamInfo(), {});
    EXPECT_EQ(context->Wait(bitstream, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(bitstream.Error(), rhi::ResourceError::InvalidCreateInfo);
}

TEST_F(ResourceContextTest, MultiPlanarImageRefusesAViewAndAnUpload)
{
    const ImageUsageBits transferUsage = ImageUsageBits::TransferSource | ImageUsageBits::TransferDestination;

    ImageCreateInfo withView = Nv12Info(64u, 64u, transferUsage);
    withView.ViewInfo = ImageViewCreateInfo{};
    rhi::ResourceFuture<GraphicsResource> viewReply = context->CreateImage(withView);
    EXPECT_EQ(context->Wait(viewReply, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(viewReply.Error(), rhi::ResourceError::InvalidCreateInfo);

    // initial data is refused before the image exists
    const std::vector<uint8_t> bytes(64u * 64u * 3u / 2u);
    RhiImageResourceData data{};
    data.Data = std::as_bytes(std::span{ bytes });
    data.Width = 64;
    data.Height = 64;
    const ImageCreateInfo plain = Nv12Info(64u, 64u, transferUsage);
    rhi::ResourceFuture<GraphicsResource> dataReply = context->CreateImage(plain, std::span{ &data, 1u }, ImageUsageBits::TransferDestination);
    EXPECT_EQ(context->Wait(dataReply, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(dataReply.Error(), rhi::ResourceError::InvalidCreateInfo);

    // a plain NV12 image with no view and no data is made, and then refuses a write and a copy
    rhi::ResourceFuture<GraphicsResource> imageReply = context->CreateImage(plain);
    ASSERT_EQ(context->Wait(imageReply, k_TimeoutNs), rhi::FutureState::Complete) << rhi::ToString(imageReply.Error());
    const GraphicsResource image = imageReply.Get();

    const rhi::ImageUsageTransition discardToDestination{ ImageUsageBits::Discard, ImageUsageBits::TransferDestination };
    rhi::OperationFuture setReply = context->SetImageData(image, discardToDestination, std::span{ &data, 1u }, {});
    EXPECT_EQ(context->Wait(setReply, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(setReply.Error(), rhi::ResourceError::UnsupportedCopy);

    const rhi::ImageUsageTransition sourceToSource{ ImageUsageBits::TransferSource, ImageUsageBits::TransferSource };
    rhi::OperationFuture copyReply = context->CopyImageContents(image, sourceToSource, image, sourceToSource, {});
    EXPECT_EQ(context->Wait(copyReply, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(copyReply.Error(), rhi::ResourceError::UnsupportedCopy);

    DestroyAndWait(image);
}

TEST_F(ResourceContextTest, VideoCreateOnADeviceWithNoEncodeQueueFails)
{
    if (rhiSystem->GetDevice()->GetVideoEncodeQueueCount() != 0u)
    {
        GTEST_SKIP() << "the device of this suite made a video encode queue";
    }

    // the worker refuses the create before it reads the chain, and this device has not the extensions either
    HevcMainProfile profile;

    rhi::ResourceFuture<GraphicsResource> image = rhi::video::CreateVideoImage(*context, Nv12Info(64u, 64u, ImageUsageBits::VideoEncodeDpb), profile.List);
    EXPECT_EQ(context->Wait(image, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(image.Error(), rhi::ResourceError::UnsupportedUsage);

    rhi::ResourceFuture<GraphicsResource> bitstream = rhi::video::CreateVideoBuffer(*context, BitstreamInfo(), profile.List);
    EXPECT_EQ(context->Wait(bitstream, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(bitstream.Error(), rhi::ResourceError::UnsupportedUsage);
}

namespace
{
    HevcMainProfile::HevcMainProfile() noexcept
    {
        H265.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_PROFILE_INFO_KHR;
        H265.stdProfileIdc = static_cast<StdVideoH265ProfileIdc>(k_HevcMainProfileIdc);

        Profile.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR;
        Profile.pNext = &H265;
        Profile.videoCodecOperation = VK_VIDEO_CODEC_OPERATION_ENCODE_H265_BIT_KHR;
        Profile.chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
        Profile.lumaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
        Profile.chromaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;

        List.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR;
        List.profileCount = 1u;
        List.pProfiles = &Profile;
    }

    uint8_t LumaByte(uint32_t x, uint32_t y) noexcept
    {
        return static_cast<uint8_t>((x * 7u + y * 13u) & 255u);
    }

    uint8_t ChromaByte(uint32_t x, uint32_t y, uint32_t channel) noexcept
    {
        const uint32_t value = channel == 0u ? x * 5u + y * 3u + 1u : x * 11u + y * 17u + 2u;
        return static_cast<uint8_t>(value & 255u);
    }

    ImageCreateInfo Nv12Info(uint32_t width, uint32_t height, ImageUsageBits usage)
    {
        ImageCreateInfo info{};
        info.Domain = ResourceDomain::GPUOnly;
        info.Usage = usage;
        info.Type = ImageType::Type2D;
        info.Format = ImageFormat{ ImageComponentFormats::G8_B8R8_2Plane420, ImageDataType::UNorm };
        info.Width = width;
        info.Height = height;
        info.Depth = 1u;
        return info;
    }

    BufferCreateInfo BitstreamInfo()
    {
        BufferCreateInfo info{};
        info.Domain = ResourceDomain::GPUToCPU;
        info.Usage = BufferUsageBits::VideoEncodeDestination;
        info.Size = k_BitstreamBytes;
        return info;
    }
}
