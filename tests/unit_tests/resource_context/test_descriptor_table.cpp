#include "CommandBuffer.hpp"
#include "CommandPool.hpp"
#include "Device.hpp"
#include "Fence.hpp"
#include "ImageDataFormats.hpp"
#include "Queue.hpp"
#include "ResourceContext.hpp"
#include "ResourceContextFixture.hpp"
#include "ResourceDescriptorTable.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiFlags.hpp"
#include "RhiResourceFlags.hpp"
#include "RhiTypes.hpp"
#include "Semaphore.hpp"
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <memory>
#include <span>
#include <string_view>
#include <utility>
#include <vector>
#include <vulkan/vulkan_core.h>

// The descriptor table on a real device. A compute shader reads through handles at set 3, where the modern profiles of
// Lodestone have their heap, and writes one float4 through the address of a result buffer.

namespace
{
    using Color = std::array<float, 4>;
    using Texel = std::array<uint8_t, 4>;

    constexpr uint32_t k_TableSet = 3u;
    constexpr int32_t k_Extent = 4;
    constexpr uint64_t k_ShortWaitNs = 100'000'000ull;

    // read_table.comp (glslc -O, Vulkan 1.3 target)
    //
    //   #version 460
    //   #extension GL_EXT_buffer_reference : require
    //   #extension GL_EXT_nonuniform_qualifier : require
    //   #extension GL_EXT_samplerless_texture_functions : require
    //   layout(local_size_x = 1) in;
    //   layout(set = 3, binding = 0) uniform sampler samplers[];
    //   layout(set = 3, binding = 2) uniform texture2D textures[];
    //   layout(set = 3, binding = 2) uniform texture2DArray arrays[];
    //   layout(set = 3, binding = 2, rgba8) uniform writeonly image2D images[];
    //   layout(buffer_reference, std430) buffer Result { vec4 value; };
    //   layout(push_constant) uniform Push { Result result; uint mode; uint image; uint smp; uint x; uint y; } push;
    //   void main()
    //   {
    //       vec4 value = vec4(0.0);
    //       switch (push.mode)
    //       {
    //       case 0u: value = texelFetch(textures[push.image], ivec2(push.x, push.y), 0); break;
    //       case 1u: value = textureLod(sampler2D(textures[push.image], samplers[push.smp]), vec2(0.5), 0.0); break;
    //       case 2u: value = texelFetch(arrays[push.image], ivec3(push.x, push.y, 2), 0); break;
    //       case 3u: imageStore(images[push.image], ivec2(push.x, push.y), vec4(0.0, 1.0, 0.0, 1.0)); break;
    //       }
    //       push.result.value = value;
    //   }
    constexpr uint32_t k_ReadTableSpirv[] =
    {
        0x07230203, 0x00010600, 0x000d000b, 0x00000079, 0x00000000, 0x00020011,
        0x00000001, 0x00020011, 0x000014b6, 0x00020011, 0x000014e3, 0x0006000b,
        0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e,
        0x000014e4, 0x00000001, 0x000a000f, 0x00000005, 0x00000004, 0x6e69616d,
        0x00000000, 0x00000011, 0x0000001f, 0x0000003a, 0x0000004b, 0x0000005e,
        0x00060010, 0x00000004, 0x00000011, 0x00000001, 0x00000001, 0x00000001,
        0x00030047, 0x0000000e, 0x00000002, 0x00050048, 0x0000000e, 0x00000000,
        0x00000023, 0x00000000, 0x00050048, 0x0000000e, 0x00000001, 0x00000023,
        0x00000008, 0x00050048, 0x0000000e, 0x00000002, 0x00000023, 0x0000000c,
        0x00050048, 0x0000000e, 0x00000003, 0x00000023, 0x00000010, 0x00050048,
        0x0000000e, 0x00000004, 0x00000023, 0x00000014, 0x00050048, 0x0000000e,
        0x00000005, 0x00000023, 0x00000018, 0x00030047, 0x0000000f, 0x00000002,
        0x00050048, 0x0000000f, 0x00000000, 0x00000023, 0x00000000, 0x00040047,
        0x0000001f, 0x00000021, 0x00000002, 0x00040047, 0x0000001f, 0x00000022,
        0x00000003, 0x00040047, 0x0000003a, 0x00000021, 0x00000000, 0x00040047,
        0x0000003a, 0x00000022, 0x00000003, 0x00040047, 0x0000004b, 0x00000021,
        0x00000002, 0x00040047, 0x0000004b, 0x00000022, 0x00000003, 0x00030047,
        0x0000005e, 0x00000019, 0x00040047, 0x0000005e, 0x00000021, 0x00000002,
        0x00040047, 0x0000005e, 0x00000022, 0x00000003, 0x00020013, 0x00000002,
        0x00030021, 0x00000003, 0x00000002, 0x00030016, 0x00000006, 0x00000020,
        0x00040017, 0x00000007, 0x00000006, 0x00000004, 0x0004002b, 0x00000006,
        0x0000000a, 0x00000000, 0x0007002c, 0x00000007, 0x0000000b, 0x0000000a,
        0x0000000a, 0x0000000a, 0x0000000a, 0x00030027, 0x0000000c, 0x000014e5,
        0x00040015, 0x0000000d, 0x00000020, 0x00000000, 0x0008001e, 0x0000000e,
        0x0000000c, 0x0000000d, 0x0000000d, 0x0000000d, 0x0000000d, 0x0000000d,
        0x0003001e, 0x0000000f, 0x00000007, 0x00040020, 0x0000000c, 0x000014e5,
        0x0000000f, 0x00040020, 0x00000010, 0x00000009, 0x0000000e, 0x0004003b,
        0x00000010, 0x00000011, 0x00000009, 0x00040015, 0x00000012, 0x00000020,
        0x00000001, 0x0004002b, 0x00000012, 0x00000013, 0x00000001, 0x00040020,
        0x00000014, 0x00000009, 0x0000000d, 0x00090019, 0x0000001c, 0x00000006,
        0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000000,
        0x0003001d, 0x0000001d, 0x0000001c, 0x00040020, 0x0000001e, 0x00000000,
        0x0000001d, 0x0004003b, 0x0000001e, 0x0000001f, 0x00000000, 0x0004002b,
        0x00000012, 0x00000020, 0x00000002, 0x00040020, 0x00000023, 0x00000000,
        0x0000001c, 0x0004002b, 0x00000012, 0x00000026, 0x00000004, 0x0004002b,
        0x00000012, 0x0000002a, 0x00000005, 0x00040017, 0x0000002e, 0x00000012,
        0x00000002, 0x0004002b, 0x00000012, 0x00000030, 0x00000000, 0x0002001a,
        0x00000037, 0x0003001d, 0x00000038, 0x00000037, 0x00040020, 0x00000039,
        0x00000000, 0x00000038, 0x0004003b, 0x00000039, 0x0000003a, 0x00000000,
        0x0004002b, 0x00000012, 0x0000003b, 0x00000003, 0x00040020, 0x0000003e,
        0x00000000, 0x00000037, 0x0003001b, 0x00000041, 0x0000001c, 0x00040017,
        0x00000043, 0x00000006, 0x00000002, 0x0004002b, 0x00000006, 0x00000044,
        0x3f000000, 0x0005002c, 0x00000043, 0x00000045, 0x00000044, 0x00000044,
        0x00090019, 0x00000048, 0x00000006, 0x00000001, 0x00000000, 0x00000001,
        0x00000000, 0x00000001, 0x00000000, 0x0003001d, 0x00000049, 0x00000048,
        0x00040020, 0x0000004a, 0x00000000, 0x00000049, 0x0004003b, 0x0000004a,
        0x0000004b, 0x00000000, 0x00040020, 0x0000004e, 0x00000000, 0x00000048,
        0x00040017, 0x00000057, 0x00000012, 0x00000003, 0x00090019, 0x0000005b,
        0x00000006, 0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000002,
        0x00000004, 0x0003001d, 0x0000005c, 0x0000005b, 0x00040020, 0x0000005d,
        0x00000000, 0x0000005c, 0x0004003b, 0x0000005d, 0x0000005e, 0x00000000,
        0x00040020, 0x00000061, 0x00000000, 0x0000005b, 0x0004002b, 0x00000006,
        0x0000006b, 0x3f800000, 0x0007002c, 0x00000007, 0x0000006c, 0x0000000a,
        0x0000006b, 0x0000000a, 0x0000006b, 0x00040020, 0x0000006f, 0x00000009,
        0x0000000c, 0x00040020, 0x00000073, 0x000014e5, 0x00000007, 0x00050036,
        0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005,
        0x00050041, 0x00000014, 0x00000015, 0x00000011, 0x00000013, 0x0004003d,
        0x0000000d, 0x00000016, 0x00000015, 0x000300f7, 0x0000001b, 0x00000000,
        0x000b00fb, 0x00000016, 0x0000001b, 0x00000000, 0x00000017, 0x00000001,
        0x00000018, 0x00000002, 0x00000019, 0x00000003, 0x0000001a, 0x000200f8,
        0x00000017, 0x00050041, 0x00000014, 0x00000021, 0x00000011, 0x00000020,
        0x0004003d, 0x0000000d, 0x00000022, 0x00000021, 0x00050041, 0x00000023,
        0x00000024, 0x0000001f, 0x00000022, 0x0004003d, 0x0000001c, 0x00000025,
        0x00000024, 0x00050041, 0x00000014, 0x00000027, 0x00000011, 0x00000026,
        0x0004003d, 0x0000000d, 0x00000028, 0x00000027, 0x0004007c, 0x00000012,
        0x00000029, 0x00000028, 0x00050041, 0x00000014, 0x0000002b, 0x00000011,
        0x0000002a, 0x0004003d, 0x0000000d, 0x0000002c, 0x0000002b, 0x0004007c,
        0x00000012, 0x0000002d, 0x0000002c, 0x00050050, 0x0000002e, 0x0000002f,
        0x00000029, 0x0000002d, 0x0007005f, 0x00000007, 0x00000031, 0x00000025,
        0x0000002f, 0x00000002, 0x00000030, 0x000200f9, 0x0000001b, 0x000200f8,
        0x00000018, 0x00050041, 0x00000014, 0x00000033, 0x00000011, 0x00000020,
        0x0004003d, 0x0000000d, 0x00000034, 0x00000033, 0x00050041, 0x00000023,
        0x00000035, 0x0000001f, 0x00000034, 0x0004003d, 0x0000001c, 0x00000036,
        0x00000035, 0x00050041, 0x00000014, 0x0000003c, 0x00000011, 0x0000003b,
        0x0004003d, 0x0000000d, 0x0000003d, 0x0000003c, 0x00050041, 0x0000003e,
        0x0000003f, 0x0000003a, 0x0000003d, 0x0004003d, 0x00000037, 0x00000040,
        0x0000003f, 0x00050056, 0x00000041, 0x00000042, 0x00000036, 0x00000040,
        0x00070058, 0x00000007, 0x00000046, 0x00000042, 0x00000045, 0x00000002,
        0x0000000a, 0x000200f9, 0x0000001b, 0x000200f8, 0x00000019, 0x00050041,
        0x00000014, 0x0000004c, 0x00000011, 0x00000020, 0x0004003d, 0x0000000d,
        0x0000004d, 0x0000004c, 0x00050041, 0x0000004e, 0x0000004f, 0x0000004b,
        0x0000004d, 0x0004003d, 0x00000048, 0x00000050, 0x0000004f, 0x00050041,
        0x00000014, 0x00000051, 0x00000011, 0x00000026, 0x0004003d, 0x0000000d,
        0x00000052, 0x00000051, 0x0004007c, 0x00000012, 0x00000053, 0x00000052,
        0x00050041, 0x00000014, 0x00000054, 0x00000011, 0x0000002a, 0x0004003d,
        0x0000000d, 0x00000055, 0x00000054, 0x0004007c, 0x00000012, 0x00000056,
        0x00000055, 0x00060050, 0x00000057, 0x00000058, 0x00000053, 0x00000056,
        0x00000020, 0x0007005f, 0x00000007, 0x00000059, 0x00000050, 0x00000058,
        0x00000002, 0x00000030, 0x000200f9, 0x0000001b, 0x000200f8, 0x0000001a,
        0x00050041, 0x00000014, 0x0000005f, 0x00000011, 0x00000020, 0x0004003d,
        0x0000000d, 0x00000060, 0x0000005f, 0x00050041, 0x00000061, 0x00000062,
        0x0000005e, 0x00000060, 0x0004003d, 0x0000005b, 0x00000063, 0x00000062,
        0x00050041, 0x00000014, 0x00000064, 0x00000011, 0x00000026, 0x0004003d,
        0x0000000d, 0x00000065, 0x00000064, 0x0004007c, 0x00000012, 0x00000066,
        0x00000065, 0x00050041, 0x00000014, 0x00000067, 0x00000011, 0x0000002a,
        0x0004003d, 0x0000000d, 0x00000068, 0x00000067, 0x0004007c, 0x00000012,
        0x00000069, 0x00000068, 0x00050050, 0x0000002e, 0x0000006a, 0x00000066,
        0x00000069, 0x00040063, 0x00000063, 0x0000006a, 0x0000006c, 0x000200f9,
        0x0000001b, 0x000200f8, 0x0000001b, 0x000d00f5, 0x00000007, 0x00000078,
        0x0000000b, 0x00000005, 0x00000031, 0x00000017, 0x00000046, 0x00000018,
        0x00000059, 0x00000019, 0x0000000b, 0x0000001a, 0x00050041, 0x0000006f,
        0x00000070, 0x00000011, 0x00000030, 0x0004003d, 0x0000000c, 0x00000071,
        0x00000070, 0x00050041, 0x00000073, 0x00000074, 0x00000071, 0x00000030,
        0x0005003e, 0x00000074, 0x00000078, 0x00000002, 0x00000010, 0x000100fd,
        0x00010038,
    };

    enum class ReadMode : uint32_t
    {
        Fetch = 0,
        Sample = 1,
        FetchArray = 2,
        Store = 3,
    };

    struct TablePush
    {
        uint64_t Result{ 0u };
        ReadMode Mode{ ReadMode::Fetch };
        uint32_t Image{ 0u };
        uint32_t Sampler{ 0u };
        uint32_t X{ 0u };
        uint32_t Y{ 0u };
        uint32_t Padding{ 0u };
    };

    static_assert(sizeof(TablePush) == 32u);

    // work that the test submitted and has not waited for. the pool and the fence must live until then
    struct PendingRead
    {
        GraphicsResource Result{};
        std::unique_ptr<rhi::CommandPool> Pool;
        std::unique_ptr<rhi::Fence> Done;
    };

    constexpr Texel k_RedTexel{ 255u, 0u, 0u, 255u };
    constexpr Texel k_BlueTexel{ 0u, 0u, 255u, 255u };
    constexpr Color k_Red{ 1.0f, 0.0f, 0.0f, 1.0f };
    constexpr Color k_Green{ 0.0f, 1.0f, 0.0f, 1.0f };
    constexpr Color k_Blue{ 0.0f, 0.0f, 1.0f, 1.0f };
    constexpr Color k_Black{ 0.0f, 0.0f, 0.0f, 1.0f };

    [[nodiscard]] ImageCreateInfo ColorImage(ImageUsageBits usage, int32_t layers);
    [[nodiscard]] ImageViewCreateInfo ColorView(ImageViewType view_type, int32_t layers);
    // the checkerboard is sRGB: full red, almost no green, and about 0.8 blue
    [[nodiscard]] bool IsMagenta(const Color& color);
}

class DescriptorTableTest : public ResourceContextTest
{
protected:
    void SetUp() override
    {
        ResourceContextTest::SetUp();
        ASSERT_NE(rhiSystem, nullptr);
        device = rhiSystem->GetDevice();

        if (!rhi::bindless::IsSupported(*device))
        {
            GTEST_SKIP() << "the test device does not enable every feature of the descriptor table";
        }

        vkDevice = device->Handle().As<VkDevice>();
        ASSERT_EQ(recreateContextWithTable(k_DefaultDescriptorViewSlots, k_DefaultDescriptorSamplerSlots), ResourceContextError::Success);
    }

    void TearDown() override
    {
        if (vkDevice != VK_NULL_HANDLE)
        {
            device->WaitDeviceIdle();
            destroyPipeline();
        }

        ResourceContextTest::TearDown();
    }

    // the layout of the table depends on its size, so each context gets its own pipeline
    [[nodiscard]] ResourceContextError recreateContextWithTable(int32_t view_slots, int32_t sampler_slots)
    {
        destroyPipeline();
        context.reset();
        context = std::make_unique<ResourceContext>();

        const ResourceContextCreateInfo createInfo
        {
            .Context = &rhiContext,
            .DeviceAddressesEnabled = true,
            .DescriptorTableEnabled = true,
            .DescriptorViewSlots = view_slots,
            .DescriptorSamplerSlots = sampler_slots,
        };

        const ResourceContextError error = context->Initialize(createInfo);

        if (error == ResourceContextError::Success)
        {
            createPipeline();
        }

        return error;
    }

    void createPipeline()
    {
        const VkShaderModuleCreateInfo moduleInfo{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, sizeof(k_ReadTableSpirv), k_ReadTableSpirv };
        ASSERT_EQ(vkCreateShaderModule(vkDevice, &moduleInfo, nullptr, &shaderModule), VK_SUCCESS);

        const VkDescriptorSetLayoutCreateInfo emptyInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 0, nullptr };
        ASSERT_EQ(vkCreateDescriptorSetLayout(vkDevice, &emptyInfo, nullptr, &emptyLayout), VK_SUCCESS);

        const VkDescriptorSetLayout tableLayout = rhi::bindless::GetDescriptorTable(*context).Layout.As<VkDescriptorSetLayout>();
        ASSERT_NE(tableLayout, VK_NULL_HANDLE);
        const std::array<VkDescriptorSetLayout, 4> setLayouts{ emptyLayout, emptyLayout, emptyLayout, tableLayout };
        const VkPushConstantRange pushRange{ VK_SHADER_STAGE_COMPUTE_BIT, 0u, sizeof(TablePush) };
        const VkPipelineLayoutCreateInfo layoutInfo{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 4u, setLayouts.data(), 1u, &pushRange };
        ASSERT_EQ(vkCreatePipelineLayout(vkDevice, &layoutInfo, nullptr, &pipelineLayout), VK_SUCCESS);

        const VkComputePipelineCreateInfo pipelineInfo
        {
            VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, nullptr, 0,
            VkPipelineShaderStageCreateInfo{ VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, shaderModule, "main", nullptr },
            pipelineLayout, VK_NULL_HANDLE, 0
        };
        ASSERT_EQ(vkCreateComputePipelines(vkDevice, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &pipeline), VK_SUCCESS);
    }

    void destroyPipeline()
    {
        vkDestroyPipeline(vkDevice, std::exchange(pipeline, VK_NULL_HANDLE), nullptr);
        vkDestroyPipelineLayout(vkDevice, std::exchange(pipelineLayout, VK_NULL_HANDLE), nullptr);
        vkDestroyDescriptorSetLayout(vkDevice, std::exchange(emptyLayout, VK_NULL_HANDLE), nullptr);
        vkDestroyShaderModule(vkDevice, std::exchange(shaderModule, VK_NULL_HANDLE), nullptr);
    }

    // an image of one color, whose upload is done
    [[nodiscard]] GraphicsResource createSolidImage(const Texel& texel, int32_t layers)
    {
        const std::vector<Texel> texels(static_cast<size_t>(k_Extent) * k_Extent * layers, texel);
        const RhiImageResourceData piece
        {
            .Data = std::as_bytes(std::span{ texels }),
            .Width = k_Extent,
            .Height = k_Extent,
            .NumLayers = layers,
            .NumMips = 1,
        };
        rhi::ResourceFuture<GraphicsResource> reply = context->CreateImage(ColorImage(ImageUsageBits::SampledImage, layers), std::span{ &piece, 1u }, ImageUsageBits::SampledImage);
        EXPECT_EQ(context->Wait(reply, k_TimeoutNs), rhi::FutureState::Complete) << rhi::ToString(reply.Error());

        const rhi::GpuWait upload = reply.Completion();
        lastUpload = rhi::SemaphoreSubmitInfo{ upload.Semaphore, upload.Value, rhi::PipelineStage::ComputeShader };
        return reply.Get();
    }

    void recordDispatch(VkCommandBuffer cmd, const TablePush& push) const
    {
        const VkDescriptorSet tableSet = rhi::bindless::GetDescriptorTable(*context).Set.As<VkDescriptorSet>();
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout, k_TableSet, 1u, &tableSet, 0u, nullptr);
        vkCmdPushConstants(cmd, pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0u, sizeof(TablePush), &push);
        vkCmdDispatch(cmd, 1u, 1u, 1u);
    }

    // submits one read. it starts after the last upload, and after `hold` when that is given
    [[nodiscard]] PendingRead submitRead(TablePush push, const rhi::SemaphoreSubmitInfo* hold, const rhi::SemaphoreSubmitInfo* signal)
    {
        return submitStoreAndRead(nullptr, TablePush{}, push, hold, signal);
    }

    // with an image, first stores into it, and then reads
    [[nodiscard]] PendingRead submitStoreAndRead(const GraphicsResource* stored_image, TablePush store, TablePush read,
                                                 const rhi::SemaphoreSubmitInfo* hold, const rhi::SemaphoreSubmitInfo* signal)
    {
        BufferCreateInfo resultInfo{};
        resultInfo.Domain = ResourceDomain::GPUToCPU;
        resultInfo.Usage = BufferUsageBits::ComputeShaderUAV;
        resultInfo.Size = sizeof(Color);

        PendingRead pending;
        pending.Result = CreateBufferAndWait(resultInfo, {});
        pending.Pool = std::make_unique<rhi::CommandPool>(device->Handle(), rhi::CommandPool::Type::Graphics, device->GetQueueFamilyIndices().Graphics);
        pending.Done = std::make_unique<rhi::Fence>(device->Handle());

        // a dispatch to address 0 is a real GPU fault
        if (pending.Result.DeviceAddress == 0u)
        {
            ADD_FAILURE() << "the result buffer has no address";
            return pending;
        }

        store.Result = pending.Result.DeviceAddress;
        read.Result = pending.Result.DeviceAddress;

        EXPECT_TRUE(pending.Pool->AllocateCommandBuffers(1).IsSuccess());
        rhi::CommandBuffer cmd(pending.Pool->GetCommandBuffer(0));
        EXPECT_TRUE(cmd.Begin().IsSuccess());
        const VkCommandBuffer vkCmd = cmd.Handle().As<VkCommandBuffer>();

        if (stored_image != nullptr)
        {
            transition(vkCmd, *stored_image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
            recordDispatch(vkCmd, store);
            transition(vkCmd, *stored_image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        }

        recordDispatch(vkCmd, read);

        const rhi::GlobalBarrier toHost{ rhi::PipelineStage::ComputeShader, rhi::Access::ShaderWrite, rhi::PipelineStage::Host, rhi::Access::HostRead };
        cmd.Barrier(rhi::DependencyInfo{ std::span{ &toHost, 1u }, {}, {} });
        EXPECT_TRUE(cmd.End().IsSuccess());

        std::vector<rhi::SemaphoreSubmitInfo> waits;

        if (lastUpload.Semaphore != 0u)
        {
            waits.push_back(lastUpload);
        }

        if (hold != nullptr)
        {
            waits.push_back(*hold);
        }

        const rhi::CommandBufferHandle cmdHandle = cmd.Handle();
        const std::span<const rhi::SemaphoreSubmitInfo> signals{ signal, signal != nullptr ? size_t{ 1u } : size_t{ 0u } };
        const rhi::SubmitInfo submit{ waits, std::span{ &cmdHandle, 1u }, signals };
        EXPECT_TRUE(rhi::QueueSubmit(device->GetGeneralQueue(), submit, pending.Done->Handle()).IsSuccess());
        return pending;
    }

    [[nodiscard]] Color finishRead(PendingRead& pending)
    {
        EXPECT_TRUE(pending.Done->Wait(k_TimeoutNs));
        const std::vector<uint32_t> words = ReadWordsAndDestroy(pending.Result, sizeof(Color));
        Color color{};

        for (size_t channel = 0u; channel < color.size(); ++channel)
        {
            color[channel] = std::bit_cast<float>(words[channel]);
        }

        return color;
    }

    [[nodiscard]] Color fetch(BindlessHandle handle, uint32_t x, uint32_t y)
    {
        return readAs(ReadMode::Fetch, handle, x, y);
    }

    [[nodiscard]] Color readAs(ReadMode mode, BindlessHandle handle, uint32_t x, uint32_t y)
    {
        PendingRead pending = submitRead(TablePush{ .Mode = mode, .Image = handle.Index, .X = x, .Y = y }, nullptr, nullptr);
        return finishRead(pending);
    }

    [[nodiscard]] Color sampleCheckerboard(BindlessHandle sampler)
    {
        PendingRead pending = submitRead(TablePush{ .Mode = ReadMode::Sample, .Sampler = sampler.Index }, nullptr, nullptr);
        return finishRead(pending);
    }

    void transition(VkCommandBuffer cmd, const GraphicsResource& image, VkImageLayout before, VkImageLayout after) const
    {
        const VkImageMemoryBarrier2 barrier
        {
            VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, nullptr,
            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT,
            before, after, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
            reinterpret_cast<VkImage>(image.VkHandle),
            VkImageSubresourceRange{ VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u }
        };
        // the result buffer is written twice, so the memory barrier orders those writes too
        const VkMemoryBarrier2 memory
        {
            VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, nullptr,
            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT
        };
        const VkDependencyInfo dependency{ VK_STRUCTURE_TYPE_DEPENDENCY_INFO, nullptr, 0u, 1u, &memory, 0u, nullptr, 1u, &barrier };
        vkCmdPipelineBarrier2(cmd, &dependency);
    }

    rhi::Device* device{ nullptr };
    VkDevice vkDevice{ VK_NULL_HANDLE };
    VkShaderModule shaderModule{ VK_NULL_HANDLE };
    VkDescriptorSetLayout emptyLayout{ VK_NULL_HANDLE };
    VkPipelineLayout pipelineLayout{ VK_NULL_HANDLE };
    VkPipeline pipeline{ VK_NULL_HANDLE };
    rhi::SemaphoreSubmitInfo lastUpload{ rhi::TimelineSemaphoreHandle{}, 0u, rhi::PipelineStage::ComputeShader };
};

TEST_F(ResourceContextTest, AContextWithNoTableGivesNoSlots)
{
    EXPECT_FALSE(context->DescriptorTableEnabled());
    EXPECT_FALSE(static_cast<bool>(rhi::bindless::GetDescriptorTable(*context).Set));

    rhi::ResourceFuture<GraphicsResource> reply = context->CreateImage(ColorImage(ImageUsageBits::SampledImage, 1));
    ASSERT_EQ(context->Wait(reply, k_TimeoutNs), rhi::FutureState::Complete);
    EXPECT_EQ(reply.Get().ViewSlot, 0u);
    EXPECT_EQ(context->SampledHandle(reply.Get()), BindlessHandle{});
}

TEST_F(DescriptorTableTest, AShaderReadsEachTextureThroughItsOwnHandle)
{
    const GraphicsResource red = createSolidImage(k_RedTexel, 1);
    const GraphicsResource blue = createSolidImage(k_BlueTexel, 1);

    EXPECT_TRUE(context->DescriptorTableEnabled());
    EXPECT_NE(red.ViewSlot, blue.ViewSlot);
    EXPECT_EQ(fetch(context->SampledHandle(red), 1u, 2u), k_Red);
    EXPECT_EQ(fetch(context->SampledHandle(blue), 1u, 2u), k_Blue);
    EXPECT_EQ(context->Counters().DescriptorViewsInUse, 2);
}

// The middle of the checkerboard is the corner of four squares. The filler sampler is linear, so it mixes them, and a sampler
// with no filter does not.
TEST_F(DescriptorTableTest, AShaderSamplesWithASamplerFromTheTable)
{
    SamplerCreateInfo samplerInfo{};
    samplerInfo.MagFilter = ImageFilteringMode::Nearest;
    samplerInfo.MinFilter = ImageFilteringMode::Nearest;
    rhi::ResourceFuture<GraphicsResource> reply = context->CreateSampler(samplerInfo);
    ASSERT_EQ(context->Wait(reply, k_TimeoutNs), rhi::FutureState::Complete);
    const GraphicsResource nearest = reply.Get();
    ASSERT_NE(nearest.SamplerSlot, 0u);
    EXPECT_EQ(context->Counters().DescriptorSamplersInUse, 1);

    const BindlessHandle handle = context->SamplerHandle(nearest);
    EXPECT_TRUE(IsMagenta(sampleCheckerboard(handle)));
    EXPECT_NEAR(sampleCheckerboard(BindlessHandle{})[0], 0.5f, 0.01f);

    // the slot goes back to the filler sampler
    DestroyAndWait(nearest);
    EXPECT_NEAR(sampleCheckerboard(handle)[0], 0.5f, 0.01f);
    EXPECT_EQ(context->Counters().DescriptorSamplersInUse, 0);
}

TEST_F(DescriptorTableTest, AStorageHandleWritesTheImageThatTheSampledHandleReads)
{
    rhi::ResourceFuture<GraphicsResource> reply = context->CreateImage(ColorImage(ImageUsageBits::SampledImage | ImageUsageBits::ComputeShaderUAV, 1));
    ASSERT_EQ(context->Wait(reply, k_TimeoutNs), rhi::FutureState::Complete);
    const GraphicsResource image = reply.Get();
    ASSERT_NE(image.ViewSlot, 0u);
    EXPECT_NE(context->StorageHandle(image), context->SampledHandle(image));

    const TablePush store{ .Mode = ReadMode::Store, .Image = context->StorageHandle(image).Index, .X = 3u, .Y = 1u };
    const TablePush read{ .Mode = ReadMode::Fetch, .Image = context->SampledHandle(image).Index, .X = 3u, .Y = 1u };
    PendingRead pending = submitStoreAndRead(&image, store, read, nullptr, nullptr);
    EXPECT_EQ(finishRead(pending), k_Green);
}

TEST_F(DescriptorTableTest, TheZeroHandleIsACheckerboardAndThePendingHandleIsGrey)
{
    // squares of 32 texels
    EXPECT_TRUE(IsMagenta(fetch(BindlessHandle{}, 0u, 0u)));
    EXPECT_TRUE(IsMagenta(fetch(BindlessHandle{}, 31u, 31u)));
    EXPECT_EQ(fetch(BindlessHandle{}, 32u, 0u), k_Black);
    EXPECT_EQ(fetch(BindlessHandle{}, 0u, 32u), k_Black);
    EXPECT_TRUE(IsMagenta(fetch(BindlessHandle{}, 32u, 32u)));

    const Color grey = fetch(k_PendingTextureHandle, 0u, 0u);
    EXPECT_NEAR(grey[0], 0.216f, 0.01f);
    EXPECT_EQ(grey[0], grey[1]);
    EXPECT_EQ(grey[0], grey[2]);
}

TEST_F(DescriptorTableTest, AStaleHandleReadsTheCheckerboard)
{
    const GraphicsResource red = createSolidImage(k_RedTexel, 1);
    const BindlessHandle stale = context->SampledHandle(red);
    ASSERT_EQ(fetch(stale, 0u, 0u), k_Red);

    DestroyAndWait(red);
    EXPECT_TRUE(IsMagenta(fetch(stale, 0u, 0u)));
    EXPECT_EQ(context->Counters().DescriptorViewsInUse, 0);
}

// Two free slots. The GPU is blocked before a read of the first image, and the image is destroyed while it waits. Its slot
// must keep the image, and nothing else may get the slot, until the read is done.
TEST_F(DescriptorTableTest, ASlotIsNotReusedBeforeTheGpuIsDoneWithIt)
{
    ASSERT_EQ(recreateContextWithTable(4, k_DefaultDescriptorSamplerSlots), ResourceContextError::Success);
    const GraphicsResource red = createSolidImage(k_RedTexel, 1);
    const GraphicsResource other = createSolidImage(k_BlueTexel, 1);

    rhi::TimelineSemaphore gate(device->Handle());
    rhi::TimelineSemaphore frame(device->Handle());
    const rhi::SemaphoreSubmitInfo hold{ gate.Handle(), 1u, rhi::PipelineStage::ComputeShader };
    const rhi::SemaphoreSubmitInfo done{ frame.Handle(), 1u, rhi::PipelineStage::ComputeShader };
    PendingRead pending = submitRead(TablePush{ .Mode = ReadMode::Fetch, .Image = context->SampledHandle(red).Index }, &hold, &done);

    rhi::OperationFuture destroyed = context->DestroyResource(red, rhi::GpuWait{ .Semaphore = frame.Handle(), .Value = 1u });
    EXPECT_EQ(context->Wait(destroyed, k_ShortWaitNs), rhi::FutureState::Pending);

    rhi::ResourceFuture<GraphicsResource> refused = context->CreateImage(ColorImage(ImageUsageBits::SampledImage, 1));
    EXPECT_EQ(context->Wait(refused, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(refused.Error(), rhi::ResourceError::DescriptorTableFull);

    // open the gate before any assert can leave the test, or the queue never drains
    EXPECT_TRUE(gate.SetValue(1u).IsSuccess());
    EXPECT_EQ(finishRead(pending), k_Red);
    ASSERT_EQ(context->Wait(destroyed, k_TimeoutNs), rhi::FutureState::Complete);

    const GraphicsResource next = createSolidImage(k_BlueTexel, 1);
    EXPECT_EQ(next.ViewSlot, red.ViewSlot);
    EXPECT_EQ(fetch(context->SampledHandle(next), 0u, 0u), k_Blue);
    EXPECT_EQ(fetch(context->SampledHandle(other), 0u, 0u), k_Blue);
}

TEST_F(DescriptorTableTest, AFreedSlotGoesToTheBackOfTheList)
{
    // four free slots
    ASSERT_EQ(recreateContextWithTable(6, k_DefaultDescriptorSamplerSlots), ResourceContextError::Success);
    const GraphicsResource first = createSolidImage(k_RedTexel, 1);
    DestroyAndWait(first);

    for (int32_t count = 0; count < 3; ++count)
    {
        EXPECT_NE(createSolidImage(k_BlueTexel, 1).ViewSlot, first.ViewSlot);
    }

    EXPECT_TRUE(IsMagenta(fetch(context->SampledHandle(first), 0u, 0u)));
    EXPECT_EQ(createSolidImage(k_BlueTexel, 1).ViewSlot, first.ViewSlot);
}

TEST_F(DescriptorTableTest, AFullTableFailsEachKindOfCreateAndLeavesNothingBehind)
{
    ASSERT_EQ(recreateContextWithTable(3, 2), ResourceContextError::Success);
    const GraphicsResource image = createSolidImage(k_RedTexel, 1);
    ASSERT_NE(image.ViewSlot, 0u);

    rhi::ResourceFuture<GraphicsResource> view = context->CreateImageView(image, ColorView(ImageViewType::Type2D, 1));
    EXPECT_EQ(context->Wait(view, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(view.Error(), rhi::ResourceError::DescriptorTableFull);

    rhi::ResourceFuture<GraphicsResource> sampler = context->CreateSampler(SamplerCreateInfo{});
    EXPECT_EQ(context->Wait(sampler, k_TimeoutNs), rhi::FutureState::Complete);
    rhi::ResourceFuture<GraphicsResource> secondSampler = context->CreateSampler(SamplerCreateInfo{});
    EXPECT_EQ(context->Wait(secondSampler, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(secondSampler.Error(), rhi::ResourceError::DescriptorTableFull);

    // an image that no shader reads needs no slot
    rhi::ResourceFuture<GraphicsResource> target = context->CreateImage(ColorImage(ImageUsageBits::RenderTargetWrite, 1));
    EXPECT_EQ(context->Wait(target, k_TimeoutNs), rhi::FutureState::Complete);
    EXPECT_EQ(target.Get().ViewSlot, 0u);

    EXPECT_EQ(context->Counters().DescriptorViewsInUse, 1);
    DestroyAndWait(image);
    EXPECT_NE(createSolidImage(k_BlueTexel, 1).ViewSlot, 0u);
}

TEST_F(DescriptorTableTest, AViewHasItsOwnSlotAndGivesItBackWithItsImage)
{
    const GraphicsResource image = createSolidImage(k_RedTexel, 3);
    rhi::ResourceFuture<GraphicsResource> reply = context->CreateImageView(image, ColorView(ImageViewType::Type2DArray, 3));
    ASSERT_EQ(context->Wait(reply, k_TimeoutNs), rhi::FutureState::Complete) << rhi::ToString(reply.Error());
    const BindlessHandle view = context->SampledHandle(reply.Get());

    EXPECT_NE(view, context->SampledHandle(image));
    EXPECT_EQ(readAs(ReadMode::FetchArray, view, 0u, 0u), k_Red);
    EXPECT_EQ(context->Counters().DescriptorViewsInUse, 2);

    // the same slot again: a reference has the stored slot, and not the one in the caller's copy
    GraphicsResource copy = reply.Get();
    copy.ViewSlot = 0u;
    rhi::ResourceFuture<GraphicsResource> reference = context->ReferenceResource(copy);
    ASSERT_EQ(context->Wait(reference, k_TimeoutNs), rhi::FutureState::Complete);
    EXPECT_EQ(context->SampledHandle(reference.Get()), view);

    // the filler keeps the shape that the slot had
    DestroyAndWait(image);
    EXPECT_TRUE(IsMagenta(readAs(ReadMode::FetchArray, view, 0u, 0u)));
    EXPECT_EQ(context->Counters().DescriptorViewsInUse, 0);
}

TEST_F(DescriptorTableTest, InitializeRefusesATableWithNoRoomForTheFillers)
{
    EXPECT_EQ(recreateContextWithTable(2, 2), ResourceContextError::InvalidCreateInfo);
    EXPECT_EQ(recreateContextWithTable(3, 1), ResourceContextError::InvalidCreateInfo);
    EXPECT_EQ(recreateContextWithTable(3, 2), ResourceContextError::Success);
}

// A device that declined one feature of the table.
class NoDescriptorTableTest : public ResourceContextTest
{
public:
    static void SetUpTestSuite()
    {
        constexpr std::array<std::string_view, 1> k_Declined{ "VkPhysicalDeviceMutableDescriptorTypeFeaturesEXT.mutableDescriptorType" };
        StartSuiteRhi(k_Declined);
    }
};

TEST_F(NoDescriptorTableTest, InitializeRefusesTheTable)
{
    EXPECT_FALSE(rhi::bindless::IsSupported(*rhiSystem->GetDevice()));

    context.reset();
    context = std::make_unique<ResourceContext>();
    const ResourceContextCreateInfo createInfo{ .Context = &rhiContext, .DescriptorTableEnabled = true };
    EXPECT_EQ(context->Initialize(createInfo), ResourceContextError::DescriptorTableUnsupported);
}

namespace
{
    ImageCreateInfo ColorImage(ImageUsageBits usage, int32_t layers)
    {
        ImageCreateInfo info{};
        info.Domain = ResourceDomain::GPUOnly;
        info.Type = ImageType::Type2D;
        info.Format = CommonFormats::RGBA8_UNorm;
        info.Usage = usage;
        info.Width = static_cast<uint32_t>(k_Extent);
        info.Height = static_cast<uint32_t>(k_Extent);
        info.Depth = 1u;
        info.ArrayLayers = static_cast<uint32_t>(layers);
        info.ViewInfo = ColorView(ImageViewType::Type2D, 1);
        return info;
    }

    ImageViewCreateInfo ColorView(ImageViewType view_type, int32_t layers)
    {
        ImageViewCreateInfo info{};
        info.ViewType = view_type;
        info.Range = ImageRange{ ImageAspectFlags::Color, 0u, 1u, 0u, static_cast<uint32_t>(layers) };
        return info;
    }

    bool IsMagenta(const Color& color)
    {
        return color[0] == 1.0f && color[1] < 0.01f && color[2] > 0.75f && color[2] < 0.85f;
    }
}
