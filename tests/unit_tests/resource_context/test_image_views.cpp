#include "CommandBuffer.hpp"
#include "CommandPool.hpp"
#include "Device.hpp"
#include "Fence.hpp"
#include "Queue.hpp"
#include "ResourceContext.hpp"
#include "ResourceContextFixture.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiFlags.hpp"
#include "RhiResourceFlags.hpp"
#include "RhiTypes.hpp"
#include "Semaphore.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <span>
#include <vector>
#include <vulkan/vulkan_core.h>

// CreateImageView on a real device. A view is read by a compute shader that writes what it fetched into a buffer, so a
// wrong mip range or layer shows as wrong words.

namespace
{
    // long enough that a retirement that should not happen would have happened, short enough to keep the suite fast
    constexpr uint64_t k_ShortWaitNs = 100'000'000ull;
    constexpr uint32_t k_ImageSize = 32u;
    constexpr uint32_t k_MipCount = 6u;
    constexpr uint32_t k_LayerCount = 4u;
    constexpr int32_t k_ManyViews = 64;
    constexpr ImageFormat k_TexelFormat{ ImageComponentFormats::R32, ImageDataType::UInt };

    // read_texel.comp (glslc -O, Vulkan 1.3 target): writes texelFetch(sourceView, texel, lod).r of a width by height box
    // into the output words, at the output offset. The shader module is kept as words, as in test_device_address.cpp
    //
    //   #version 450
    //   #extension GL_EXT_samplerless_texture_functions : require
    //   layout(local_size_x = 8, local_size_y = 8) in;
    //   layout(set = 0, binding = 0) uniform utexture2D sourceView;
    //   layout(set = 0, binding = 1) buffer Output { uint words[]; } outputWords;
    //   layout(push_constant) uniform Params { uint lod; uint width; uint height; uint outputOffset; } params;
    //   void main()
    //   {
    //       uvec2 texel = gl_GlobalInvocationID.xy;
    //       if (texel.x < params.width && texel.y < params.height)
    //       {
    //           outputWords.words[params.outputOffset + texel.y * params.width + texel.x] = texelFetch(sourceView, ivec2(texel), int(params.lod)).r;
    //       }
    //   }
    constexpr uint32_t k_ReadTexelSpirv[] =
    {
        0x07230203, 0x00010600, 0x000d000b, 0x00000049, 0x00000000, 0x00020011,
        0x00000001, 0x0006000b, 0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e,
        0x00000000, 0x0003000e, 0x00000000, 0x00000001, 0x0009000f, 0x00000005,
        0x00000004, 0x6e69616d, 0x00000000, 0x0000000c, 0x00000016, 0x0000002c,
        0x0000003c, 0x00060010, 0x00000004, 0x00000011, 0x00000008, 0x00000008,
        0x00000001, 0x00040047, 0x0000000c, 0x0000000b, 0x0000001c, 0x00030047,
        0x00000014, 0x00000002, 0x00050048, 0x00000014, 0x00000000, 0x00000023,
        0x00000000, 0x00050048, 0x00000014, 0x00000001, 0x00000023, 0x00000004,
        0x00050048, 0x00000014, 0x00000002, 0x00000023, 0x00000008, 0x00050048,
        0x00000014, 0x00000003, 0x00000023, 0x0000000c, 0x00040047, 0x00000029,
        0x00000006, 0x00000004, 0x00030047, 0x0000002a, 0x00000002, 0x00050048,
        0x0000002a, 0x00000000, 0x00000023, 0x00000000, 0x00040047, 0x0000002c,
        0x00000021, 0x00000001, 0x00040047, 0x0000002c, 0x00000022, 0x00000000,
        0x00040047, 0x0000003c, 0x00000021, 0x00000000, 0x00040047, 0x0000003c,
        0x00000022, 0x00000000, 0x00020013, 0x00000002, 0x00030021, 0x00000003,
        0x00000002, 0x00040015, 0x00000006, 0x00000020, 0x00000000, 0x00040017,
        0x00000007, 0x00000006, 0x00000002, 0x00040017, 0x0000000a, 0x00000006,
        0x00000003, 0x00040020, 0x0000000b, 0x00000001, 0x0000000a, 0x0004003b,
        0x0000000b, 0x0000000c, 0x00000001, 0x00020014, 0x0000000f, 0x0006001e,
        0x00000014, 0x00000006, 0x00000006, 0x00000006, 0x00000006, 0x00040020,
        0x00000015, 0x00000009, 0x00000014, 0x0004003b, 0x00000015, 0x00000016,
        0x00000009, 0x00040015, 0x00000017, 0x00000020, 0x00000001, 0x0004002b,
        0x00000017, 0x00000018, 0x00000001, 0x00040020, 0x00000019, 0x00000009,
        0x00000006, 0x0004002b, 0x00000017, 0x00000022, 0x00000002, 0x0003001d,
        0x00000029, 0x00000006, 0x0003001e, 0x0000002a, 0x00000029, 0x00040020,
        0x0000002b, 0x0000000c, 0x0000002a, 0x0004003b, 0x0000002b, 0x0000002c,
        0x0000000c, 0x0004002b, 0x00000017, 0x0000002d, 0x00000000, 0x0004002b,
        0x00000017, 0x0000002e, 0x00000003, 0x00090019, 0x0000003a, 0x00000006,
        0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000000,
        0x00040020, 0x0000003b, 0x00000000, 0x0000003a, 0x0004003b, 0x0000003b,
        0x0000003c, 0x00000000, 0x00040017, 0x0000003f, 0x00000017, 0x00000002,
        0x00040017, 0x00000044, 0x00000006, 0x00000004, 0x00040020, 0x00000047,
        0x0000000c, 0x00000006, 0x00050036, 0x00000002, 0x00000004, 0x00000000,
        0x00000003, 0x000200f8, 0x00000005, 0x0004003d, 0x0000000a, 0x0000000d,
        0x0000000c, 0x0007004f, 0x00000007, 0x0000000e, 0x0000000d, 0x0000000d,
        0x00000000, 0x00000001, 0x00050051, 0x00000006, 0x00000013, 0x0000000d,
        0x00000000, 0x00050041, 0x00000019, 0x0000001a, 0x00000016, 0x00000018,
        0x0004003d, 0x00000006, 0x0000001b, 0x0000001a, 0x000500b0, 0x0000000f,
        0x0000001c, 0x00000013, 0x0000001b, 0x000300f7, 0x0000001e, 0x00000000,
        0x000400fa, 0x0000001c, 0x0000001d, 0x0000001e, 0x000200f8, 0x0000001d,
        0x00050051, 0x00000006, 0x00000021, 0x0000000d, 0x00000001, 0x00050041,
        0x00000019, 0x00000023, 0x00000016, 0x00000022, 0x0004003d, 0x00000006,
        0x00000024, 0x00000023, 0x000500b0, 0x0000000f, 0x00000025, 0x00000021,
        0x00000024, 0x000200f9, 0x0000001e, 0x000200f8, 0x0000001e, 0x000700f5,
        0x0000000f, 0x00000026, 0x0000001c, 0x00000005, 0x00000025, 0x0000001d,
        0x000300f7, 0x00000028, 0x00000000, 0x000400fa, 0x00000026, 0x00000027,
        0x00000028, 0x000200f8, 0x00000027, 0x00050041, 0x00000019, 0x0000002f,
        0x00000016, 0x0000002e, 0x0004003d, 0x00000006, 0x00000030, 0x0000002f,
        0x00050051, 0x00000006, 0x00000032, 0x0000000d, 0x00000001, 0x00050084,
        0x00000006, 0x00000035, 0x00000032, 0x0000001b, 0x00050080, 0x00000006,
        0x00000036, 0x00000030, 0x00000035, 0x00050080, 0x00000006, 0x00000039,
        0x00000036, 0x00000013, 0x0004003d, 0x0000003a, 0x0000003d, 0x0000003c,
        0x0004007c, 0x0000003f, 0x00000040, 0x0000000e, 0x00050041, 0x00000019,
        0x00000041, 0x00000016, 0x0000002d, 0x0004003d, 0x00000006, 0x00000042,
        0x00000041, 0x0004007c, 0x00000017, 0x00000043, 0x00000042, 0x0007005f,
        0x00000044, 0x00000045, 0x0000003d, 0x00000040, 0x00002002, 0x00000043,
        0x00050051, 0x00000006, 0x00000046, 0x00000045, 0x00000000, 0x00060041,
        0x00000047, 0x00000048, 0x0000002c, 0x0000002d, 0x00000039, 0x0003003e,
        0x00000048, 0x00000046, 0x000200f9, 0x00000028, 0x000200f8, 0x00000028,
        0x000100fd, 0x00010038,
    };

    // the push constants of the shader
    struct TexelRead
    {
        uint32_t Lod{ 0u };
        uint32_t Width{ 0u };
        uint32_t Height{ 0u };
        uint32_t OutputOffset{ 0u };
    };

    [[nodiscard]] uint32_t MipExtent(uint32_t mip) noexcept
    {
        return std::max(k_ImageSize >> mip, 1u);
    }

    [[nodiscard]] std::vector<uint32_t> ExpectedTexels(uint32_t mip, uint32_t layer)
    {
        const uint32_t extent = MipExtent(mip);
        return MakeWordPattern(extent * extent, 1000u * mip + layer + 1u);
    }

    [[nodiscard]] ImageCreateInfo TexelImageInfo(uint32_t mips, uint32_t layers)
    {
        ImageCreateInfo info{};
        info.Domain = ResourceDomain::GPUOnly;
        info.Usage = ImageUsageBits::SampledImage | ImageUsageBits::ComputeShaderSRV | ImageUsageBits::TransferSource;
        info.Type = ImageType::Type2D;
        info.Format = k_TexelFormat;
        info.Width = k_ImageSize;
        info.Height = k_ImageSize;
        info.Depth = 1u;
        info.MipLevels = mips;
        info.ArrayLayers = layers;
        return info;
    }

    [[nodiscard]] ImageCreateInfo Nv12Info()
    {
        ImageCreateInfo info{};
        info.Domain = ResourceDomain::GPUOnly;
        info.Usage = ImageUsageBits::TransferSource | ImageUsageBits::TransferDestination;
        info.Type = ImageType::Type2D;
        info.Format = ImageFormat{ ImageComponentFormats::G8_B8R8_2Plane420, ImageDataType::UNorm };
        info.Width = 64u;
        info.Height = 64u;
        info.Depth = 1u;
        return info;
    }

    [[nodiscard]] ImageViewCreateInfo ColorView(ImageViewType view_type, uint32_t base_mip, uint32_t mip_count, uint32_t base_layer, uint32_t layer_count)
    {
        ImageViewCreateInfo info{};
        info.ViewType = view_type;
        info.Range = ImageRange{ ImageAspectFlags::Color, base_mip, mip_count, base_layer, layer_count };
        info.Usage = ImageUsageBits::ComputeShaderSRV;
        return info;
    }
}

/** A device with a compute pipeline that reads texels of a 2D view, and a context. The image of a test has one pattern
 *  for each mip level and layer, so a view shows its own subresources and no others. */
class ImageViewTest : public ResourceContextTest
{
protected:
    void SetUp() override
    {
        ResourceContextTest::SetUp();
        ASSERT_NE(rhiSystem, nullptr);

        device = rhiSystem->GetDevice();
        vkDevice = device->Handle().As<VkDevice>();
        queue = device->GetGeneralQueue();

        const VkShaderModuleCreateInfo moduleInfo{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, sizeof(k_ReadTexelSpirv), k_ReadTexelSpirv };
        ASSERT_EQ(vkCreateShaderModule(vkDevice, &moduleInfo, nullptr, &module), VK_SUCCESS);

        const std::array<VkDescriptorSetLayoutBinding, 2> bindings
        {
            VkDescriptorSetLayoutBinding{ 0u, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1u, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
            VkDescriptorSetLayoutBinding{ 1u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
        };
        const VkDescriptorSetLayoutCreateInfo setLayoutInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 2u, bindings.data() };
        ASSERT_EQ(vkCreateDescriptorSetLayout(vkDevice, &setLayoutInfo, nullptr, &setLayout), VK_SUCCESS);

        const VkPushConstantRange pushRange{ VK_SHADER_STAGE_COMPUTE_BIT, 0u, sizeof(TexelRead) };
        const VkPipelineLayoutCreateInfo pipelineLayoutInfo{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &setLayout, 1, &pushRange };
        ASSERT_EQ(vkCreatePipelineLayout(vkDevice, &pipelineLayoutInfo, nullptr, &pipelineLayout), VK_SUCCESS);

        const VkComputePipelineCreateInfo pipelineInfo
        {
            VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, nullptr, 0,
            VkPipelineShaderStageCreateInfo{ VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, module, "main", nullptr },
            pipelineLayout, VK_NULL_HANDLE, 0
        };
        ASSERT_EQ(vkCreateComputePipelines(vkDevice, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &pipeline), VK_SUCCESS);

        const std::array<VkDescriptorPoolSize, 2> poolSizes
        {
            VkDescriptorPoolSize{ VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1u },
            VkDescriptorPoolSize{ VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1u },
        };
        const VkDescriptorPoolCreateInfo poolInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, 1u, 2u, poolSizes.data() };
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

        ResourceContextTest::TearDown();
    }

    /** Makes an image with a pattern in every mip level and layer, and waits for the upload. The future stays valid,
     *  because its completion is what a read waits for on the GPU. */
    [[nodiscard]] rhi::ResourceFuture<GraphicsResource> createPatternImage(uint32_t mips, uint32_t layers)
    {
        std::vector<std::vector<uint32_t>> patterns;
        std::vector<RhiImageResourceData> pieces;
        patterns.reserve(size_t{ mips } * layers);
        pieces.reserve(size_t{ mips } * layers);

        for (uint32_t mip = 0u; mip < mips; ++mip)
        {
            for (uint32_t layer = 0u; layer < layers; ++layer)
            {
                patterns.push_back(ExpectedTexels(mip, layer));
                const int32_t extent = static_cast<int32_t>(MipExtent(mip));
                pieces.push_back(RhiImageResourceData{ std::as_bytes(std::span{ patterns.back() }), extent, extent, static_cast<int32_t>(layer), 1, static_cast<int32_t>(mip), 1 });
            }
        }

        rhi::ResourceFuture<GraphicsResource> reply = context->CreateImage(TexelImageInfo(mips, layers), pieces, ImageUsageBits::ComputeShaderSRV);
        EXPECT_EQ(context->Wait(reply, k_TimeoutNs), rhi::FutureState::Complete) << rhi::ToString(reply.Error());
        return reply;
    }

    [[nodiscard]] GraphicsResource createViewAndWait(const GraphicsResource& image, const ImageViewCreateInfo& view_info)
    {
        rhi::ResourceFuture<GraphicsResource> reply = context->CreateImageView(image, view_info);
        EXPECT_EQ(context->Wait(reply, k_TimeoutNs), rhi::FutureState::Complete) << rhi::ToString(reply.Error());
        return reply.Get();
    }

    /** Runs the shader once for each read, over the view, and returns the words that it wrote. The submit waits for the
     *  upload on the GPU, through the completion of the image's future. */
    [[nodiscard]] std::vector<uint32_t> readTexels(const GraphicsResource& view, const rhi::GpuWait& upload, std::span<const TexelRead> reads, size_t word_count)
    {
        BufferCreateInfo outputInfo{};
        outputInfo.Domain = ResourceDomain::GPUToCPU;
        outputInfo.Usage = BufferUsageBits::ComputeShaderUAV | BufferUsageBits::TransferDestination;
        outputInfo.Size = word_count * sizeof(uint32_t);
        const GraphicsResource output = CreateBufferAndWait(outputInfo, {});

        EXPECT_EQ(vkResetDescriptorPool(vkDevice, descriptorPool, 0u), VK_SUCCESS);
        VkDescriptorSet set = VK_NULL_HANDLE;
        const VkDescriptorSetAllocateInfo allocateInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, descriptorPool, 1, &setLayout };
        EXPECT_EQ(vkAllocateDescriptorSets(vkDevice, &allocateInfo, &set), VK_SUCCESS);

        const VkDescriptorImageInfo imageInfo{ VK_NULL_HANDLE, reinterpret_cast<VkImageView>(view.VkViewHandle), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        const VkDescriptorBufferInfo bufferInfo{ reinterpret_cast<VkBuffer>(output.VkHandle), 0u, VK_WHOLE_SIZE };
        const std::array<VkWriteDescriptorSet, 2> writes
        {
            VkWriteDescriptorSet{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 0u, 0u, 1u, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &imageInfo, nullptr, nullptr },
            VkWriteDescriptorSet{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 1u, 0u, 1u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bufferInfo, nullptr },
        };
        vkUpdateDescriptorSets(vkDevice, 2u, writes.data(), 0u, nullptr);

        rhi::CommandPool commandPool(device->Handle(), rhi::CommandPool::Type::Graphics, device->GetQueueFamilyIndices().Graphics);
        EXPECT_TRUE(commandPool.AllocateCommandBuffers(1).IsSuccess());
        rhi::CommandBuffer cmd(commandPool.GetCommandBuffer(0));
        EXPECT_TRUE(cmd.Begin().IsSuccess());

        const VkCommandBuffer vkCmd = cmd.Handle().As<VkCommandBuffer>();
        vkCmdBindPipeline(vkCmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(vkCmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout, 0, 1, &set, 0, nullptr);

        for (const TexelRead& read : reads)
        {
            vkCmdPushConstants(vkCmd, pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0u, sizeof(TexelRead), &read);
            vkCmdDispatch(vkCmd, (read.Width + 7u) / 8u, (read.Height + 7u) / 8u, 1u);
        }

        // the shader writes must reach the host that reads them after the fence wait
        const rhi::GlobalBarrier toHost{ rhi::PipelineStage::ComputeShader, rhi::Access::ShaderWrite, rhi::PipelineStage::Host, rhi::Access::HostRead };
        cmd.Barrier(rhi::DependencyInfo{ std::span{ &toHost, 1u }, {}, {} });
        EXPECT_TRUE(cmd.End().IsSuccess());

        rhi::Fence fence(device->Handle());
        const rhi::CommandBufferHandle cmdHandle = cmd.Handle();
        const rhi::SemaphoreSubmitInfo uploadWait{ upload.Semaphore, upload.Value, rhi::PipelineStage::ComputeShader };
        const rhi::SubmitInfo submit{ std::span{ &uploadWait, 1u }, std::span{ &cmdHandle, 1u }, {} };
        EXPECT_TRUE(rhi::QueueSubmit(queue, submit, fence.Handle()).IsSuccess());
        EXPECT_TRUE(fence.Wait(k_TimeoutNs));

        return ReadWordsAndDestroy(output, outputInfo.Size);
    }

    [[nodiscard]] rhi::ResourceError referenceError(const GraphicsResource& resource)
    {
        rhi::ResourceFuture<GraphicsResource> reply = context->ReferenceResource(resource);
        EXPECT_EQ(context->Wait(reply, k_TimeoutNs), rhi::FutureState::Failed);
        return reply.Error();
    }

    rhi::Device* device{ nullptr };
    VkDevice vkDevice{ VK_NULL_HANDLE };
    rhi::QueueHandle queue;
    VkShaderModule module{ VK_NULL_HANDLE };
    VkDescriptorSetLayout setLayout{ VK_NULL_HANDLE };
    VkPipelineLayout pipelineLayout{ VK_NULL_HANDLE };
    VkPipeline pipeline{ VK_NULL_HANDLE };
    VkDescriptorPool descriptorPool{ VK_NULL_HANDLE };
};

TEST_F(ImageViewTest, MipRangeViewIsReadByCompute)
{
    rhi::ResourceFuture<GraphicsResource> imageReply = createPatternImage(k_MipCount, 1u);
    ASSERT_EQ(imageReply.State(), rhi::FutureState::Complete);
    const GraphicsResource image = imageReply.Get();

    // mips 2 and 3 are 8 by 8 and 4 by 4: the view shows them as its levels 0 and 1
    const GraphicsResource view = createViewAndWait(image, ColorView(ImageViewType::Type2D, 2u, 2u, 0u, 1u));
    EXPECT_EQ(view.Type, ResourceType::ImageView);
    EXPECT_EQ(view.VkHandle, image.VkHandle);
    EXPECT_NE(view.VkViewHandle, 0u);
    EXPECT_NE(view.EntityHandle, image.EntityHandle);

    const std::array<TexelRead, 2> reads{ TexelRead{ 0u, 8u, 8u, 0u }, TexelRead{ 1u, 4u, 4u, 64u } };
    const std::vector<uint32_t> words = readTexels(view, imageReply.Completion(), reads, 80u);

    std::vector<uint32_t> expected = ExpectedTexels(2u, 0u);
    const std::vector<uint32_t> mip3 = ExpectedTexels(3u, 0u);
    expected.insert(expected.end(), mip3.begin(), mip3.end());
    EXPECT_EQ(words, expected);

    DestroyAndWait(image);
}

TEST_F(ImageViewTest, LayerViewIsReadByCompute)
{
    rhi::ResourceFuture<GraphicsResource> imageReply = createPatternImage(1u, k_LayerCount);
    ASSERT_EQ(imageReply.State(), rhi::FutureState::Complete);
    const GraphicsResource image = imageReply.Get();

    const GraphicsResource view = createViewAndWait(image, ColorView(ImageViewType::Type2D, 0u, 1u, 2u, 1u));
    EXPECT_EQ(view.Type, ResourceType::ImageView);

    const std::array<TexelRead, 1> reads{ TexelRead{ 0u, k_ImageSize, k_ImageSize, 0u } };
    const std::vector<uint32_t> words = readTexels(view, imageReply.Completion(), reads, size_t{ k_ImageSize } * k_ImageSize);

    EXPECT_EQ(words, ExpectedTexels(0u, 2u));

    DestroyAndWait(image);
}

TEST_F(ImageViewTest, EmptyViewTypeAndUsageTakeTheImagesOwn)
{
    rhi::ResourceFuture<GraphicsResource> imageReply = createPatternImage(k_MipCount, 1u);
    ASSERT_EQ(imageReply.State(), rhi::FutureState::Complete);
    const GraphicsResource image = imageReply.Get();

    // the whole image, with no view type and no usage named. the image has the transfer source usage too, which the view
    // inherits, and a color view of this format takes it
    ImageViewCreateInfo wholeImage{};
    wholeImage.Range = ImageRange{ ImageAspectFlags::Color, 0u, k_MipCount, 0u, 1u };
    const GraphicsResource view = createViewAndWait(image, wholeImage);

    const std::array<TexelRead, 1> reads{ TexelRead{ 1u, 16u, 16u, 0u } };
    const std::vector<uint32_t> words = readTexels(view, imageReply.Completion(), reads, 256u);
    EXPECT_EQ(words, ExpectedTexels(1u, 0u));

    DestroyAndWait(image);
}

TEST_F(ImageViewTest, RefusalsNameTheirCause)
{
    rhi::ResourceFuture<GraphicsResource> imageReply = createPatternImage(k_MipCount, 1u);
    ASSERT_EQ(imageReply.State(), rhi::FutureState::Complete);
    const GraphicsResource image = imageReply.Get();

    rhi::ResourceFuture<GraphicsResource> nv12Reply = context->CreateImage(Nv12Info());
    ASSERT_EQ(context->Wait(nv12Reply, k_TimeoutNs), rhi::FutureState::Complete);
    const GraphicsResource nv12 = nv12Reply.Get();

    struct Refusal
    {
        const char* Name;
        GraphicsResource Image;
        ImageViewCreateInfo Info;
        rhi::ResourceError Error;
    };

    ImageViewCreateInfo mipsOutside = ColorView(ImageViewType::Type2D, 5u, 2u, 0u, 1u);
    ImageViewCreateInfo layerOutside = ColorView(ImageViewType::Type2D, 0u, 1u, 1u, 1u);
    ImageViewCreateInfo noMips = ColorView(ImageViewType::Type2D, 0u, 0u, 0u, 1u);
    ImageViewCreateInfo noLayers = ColorView(ImageViewType::Type2D, 0u, 1u, 0u, 0u);
    ImageViewCreateInfo planeOnSinglePlane = ColorView(ImageViewType::Type2D, 0u, 1u, 0u, 1u);
    planeOnSinglePlane.Range.AspectMask = ImageAspectFlags::Plane0;
    ImageViewCreateInfo colorOnNv12 = ColorView(ImageViewType::Type2D, 0u, 1u, 0u, 1u);
    colorOnNv12.FormatOverride = CommonFormats::R8_UNorm;
    colorOnNv12.Usage = ImageUsageBits::TransferSource;
    ImageViewCreateInfo chromaFormatOnLuma = ColorView(ImageViewType::Type2D, 0u, 1u, 0u, 1u);
    chromaFormatOnLuma.Range.AspectMask = ImageAspectFlags::Plane0;
    chromaFormatOnLuma.FormatOverride = CommonFormats::RG8_UNorm;
    chromaFormatOnLuma.Usage = ImageUsageBits::TransferSource;
    ImageViewCreateInfo noFormatOnPlane = ColorView(ImageViewType::Type2D, 0u, 1u, 0u, 1u);
    noFormatOnPlane.Range.AspectMask = ImageAspectFlags::Plane1;
    noFormatOnPlane.Usage = ImageUsageBits::TransferSource;
    ImageViewCreateInfo notASubset = ColorView(ImageViewType::Type2D, 0u, 1u, 0u, 1u);
    notASubset.Usage = ImageUsageBits::ComputeShaderUAV;
    ImageViewCreateInfo emptyUsage = ColorView(ImageViewType::Type2D, 0u, 1u, 0u, 1u);
    emptyUsage.Usage = ImageUsageBits::Invalid;
    ImageViewCreateInfo otherFormat = ColorView(ImageViewType::Type2D, 0u, 1u, 0u, 1u);
    otherFormat.FormatOverride = CommonFormats::R32_Float;
    ImageViewCreateInfo depthOnColor = ColorView(ImageViewType::Type2D, 0u, 1u, 0u, 1u);
    depthOnColor.Range.AspectMask = ImageAspectFlags::Depth;
    ImageViewCreateInfo cubeOnPlainImage = ColorView(ImageViewType::Cube, 0u, 1u, 0u, 6u);
    ImageViewCreateInfo arrayOnOneLayer = ColorView(ImageViewType::Type2DArray, 0u, 1u, 0u, 2u);
    // a whole-image NV12 view takes only the video usages, given explicitly
    ImageViewCreateInfo wholeNv12Transfer = ColorView(ImageViewType::Type2D, 0u, 1u, 0u, 1u);
    wholeNv12Transfer.Usage = ImageUsageBits::TransferSource;
    ImageViewCreateInfo wholeNv12Sampled = ColorView(ImageViewType::Type2D, 0u, 1u, 0u, 1u);
    ImageViewCreateInfo wholeNv12NoUsage = ColorView(ImageViewType::Type2D, 0u, 1u, 0u, 1u);
    wholeNv12NoUsage.Usage = std::nullopt;

    const std::array<Refusal, 17> refusals
    {
        Refusal{ "mips outside the image", image, mipsOutside, rhi::ResourceError::InvalidCreateInfo },
        Refusal{ "layer outside the image", image, layerOutside, rhi::ResourceError::InvalidCreateInfo },
        Refusal{ "no mip level", image, noMips, rhi::ResourceError::InvalidCreateInfo },
        Refusal{ "no layer", image, noLayers, rhi::ResourceError::InvalidCreateInfo },
        Refusal{ "plane on a single-plane image", image, planeOnSinglePlane, rhi::ResourceError::InvalidCreateInfo },
        Refusal{ "color on NV12", nv12, colorOnNv12, rhi::ResourceError::InvalidCreateInfo },
        Refusal{ "RG8 on plane 0", nv12, chromaFormatOnLuma, rhi::ResourceError::InvalidCreateInfo },
        Refusal{ "a plane view with no format", nv12, noFormatOnPlane, rhi::ResourceError::InvalidCreateInfo },
        Refusal{ "usage that is not a subset", image, notASubset, rhi::ResourceError::InvalidCreateInfo },
        Refusal{ "usage of 0", image, emptyUsage, rhi::ResourceError::InvalidCreateInfo },
        Refusal{ "another format on a single-plane image", image, otherFormat, rhi::ResourceError::InvalidCreateInfo },
        Refusal{ "depth aspect on a color image", image, depthOnColor, rhi::ResourceError::InvalidCreateInfo },
        Refusal{ "cube view on an image that is not cube compatible", image, cubeOnPlainImage, rhi::ResourceError::InvalidCreateInfo },
        Refusal{ "array view with more layers than the image", image, arrayOnOneLayer, rhi::ResourceError::InvalidCreateInfo },
        Refusal{ "whole NV12 view with a transfer usage", nv12, wholeNv12Transfer, rhi::ResourceError::InvalidCreateInfo },
        Refusal{ "whole NV12 view with a sampled usage", nv12, wholeNv12Sampled, rhi::ResourceError::InvalidCreateInfo },
        Refusal{ "whole NV12 view with the image's usage", nv12, wholeNv12NoUsage, rhi::ResourceError::InvalidCreateInfo },
    };

    for (const Refusal& refusal : refusals)
    {
        rhi::ResourceFuture<GraphicsResource> reply = context->CreateImageView(refusal.Image, refusal.Info);
        EXPECT_EQ(context->Wait(reply, k_TimeoutNs), rhi::FutureState::Failed) << refusal.Name;
        EXPECT_EQ(reply.Error(), refusal.Error) << refusal.Name;
    }

    // a view of a view
    const GraphicsResource view = createViewAndWait(image, ColorView(ImageViewType::Type2D, 0u, 1u, 0u, 1u));
    rhi::ResourceFuture<GraphicsResource> viewOfView = context->CreateImageView(view, ColorView(ImageViewType::Type2D, 0u, 1u, 0u, 1u));
    EXPECT_EQ(context->Wait(viewOfView, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(viewOfView.Error(), rhi::ResourceError::WrongResourceKind);

    // a view of a buffer
    BufferCreateInfo bufferInfo{};
    bufferInfo.Domain = ResourceDomain::GPUOnly;
    bufferInfo.Usage = BufferUsageBits::ComputeShaderUAV;
    bufferInfo.Size = 256u;
    const GraphicsResource buffer = CreateBufferAndWait(bufferInfo, {});
    rhi::ResourceFuture<GraphicsResource> viewOfBuffer = context->CreateImageView(buffer, ColorView(ImageViewType::Type2D, 0u, 1u, 0u, 1u));
    EXPECT_EQ(context->Wait(viewOfBuffer, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(viewOfBuffer.Error(), rhi::ResourceError::WrongResourceKind);

    // a refusal makes nothing, so the image still has the one view
    DestroyAndWait(buffer);
    DestroyAndWait(nv12);
    const int64_t retiredBefore = context->Counters().ResourcesRetired;
    DestroyAndWait(image);
    EXPECT_EQ(context->Counters().ResourcesRetired - retiredBefore, 2);
}

TEST_F(ImageViewTest, AnImageCallRefusesAView)
{
    rhi::ResourceFuture<GraphicsResource> imageReply = createPatternImage(1u, 1u);
    ASSERT_EQ(imageReply.State(), rhi::FutureState::Complete);
    const GraphicsResource image = imageReply.Get();
    const GraphicsResource view = createViewAndWait(image, ColorView(ImageViewType::Type2D, 0u, 1u, 0u, 1u));

    const rhi::ImageUsageTransition sampledToSampled{ ImageUsageBits::ComputeShaderSRV, ImageUsageBits::ComputeShaderSRV };
    BufferCreateInfo bufferInfo{};
    bufferInfo.Domain = ResourceDomain::GPUOnly;
    bufferInfo.Usage = BufferUsageBits::TransferDestination;
    bufferInfo.Size = size_t{ k_ImageSize } * k_ImageSize * sizeof(uint32_t);
    const GraphicsResource buffer = CreateBufferAndWait(bufferInfo, {});

    rhi::OperationFuture toBuffer = context->CopyImageToBuffer(view, sampledToSampled, buffer, {});
    EXPECT_EQ(context->Wait(toBuffer, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(toBuffer.Error(), rhi::ResourceError::WrongResourceKind);

    rhi::OperationFuture contents = context->CopyImageContents(view, sampledToSampled, image, sampledToSampled, {});
    EXPECT_EQ(context->Wait(contents, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(contents.Error(), rhi::ResourceError::WrongResourceKind);

    const std::vector<uint32_t> texels = ExpectedTexels(0u, 0u);
    RhiImageResourceData data{};
    data.Data = std::as_bytes(std::span{ texels });
    data.Width = static_cast<int32_t>(k_ImageSize);
    data.Height = static_cast<int32_t>(k_ImageSize);
    rhi::OperationFuture upload = context->SetImageData(view, sampledToSampled, std::span{ &data, 1u }, {});
    EXPECT_EQ(context->Wait(upload, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(upload.Error(), rhi::ResourceError::WrongResourceKind);

    DestroyAndWait(buffer);
    DestroyAndWait(image);
}

TEST_F(ImageViewTest, ReferenceNamesAViewWithTheFactsOfItsImage)
{
    rhi::ResourceFuture<GraphicsResource> imageReply = createPatternImage(k_MipCount, 1u);
    ASSERT_EQ(imageReply.State(), rhi::FutureState::Complete);
    const GraphicsResource image = imageReply.Get();

    rhi::ResourceFuture<GraphicsResource> viewReply = context->CreateImageView(image, ColorView(ImageViewType::Type2D, 1u, 3u, 0u, 1u));
    ASSERT_EQ(context->Wait(viewReply, k_TimeoutNs), rhi::FutureState::Complete) << rhi::ToString(viewReply.Error());

    // the call itself describes the view the same way
    EXPECT_EQ(viewReply.Description().Type, ResourceType::ImageView);
    EXPECT_EQ(viewReply.Description().Format, k_TexelFormat);
    EXPECT_EQ(viewReply.Description().Width, static_cast<int32_t>(k_ImageSize));
    EXPECT_EQ(viewReply.Description().MipLevels, static_cast<int32_t>(k_MipCount));

    rhi::ResourceFuture<GraphicsResource> reference = context->ReferenceResource(viewReply.Get());
    ASSERT_EQ(context->Wait(reference, k_TimeoutNs), rhi::FutureState::Complete) << rhi::ToString(reference.Error());
    EXPECT_EQ(reference.Get(), viewReply.Get());
    EXPECT_EQ(reference.Description().Type, ResourceType::ImageView);
    EXPECT_EQ(reference.Description().Format, k_TexelFormat);
    EXPECT_EQ(reference.Description().ImageUsage, imageReply.Description().ImageUsage);
    EXPECT_EQ(reference.Description().InitialUsage, ImageUsageBits::Invalid);

    // a caller copy with the handle of the view changed is another view, and it is stale
    GraphicsResource wrongView = viewReply.Get();
    wrongView.VkViewHandle += 8u;
    EXPECT_EQ(referenceError(wrongView), rhi::ResourceError::StaleResource);

    DestroyAndWait(image);
}

TEST_F(ResourceContextTest, ReferenceReturnsTheStoredHandlesAndNotTheCallersCopy)
{
    BufferCreateInfo bufferInfo{};
    bufferInfo.Domain = ResourceDomain::GPUOnly;
    bufferInfo.Usage = BufferUsageBits::ComputeShaderUAV;
    bufferInfo.Size = 256u;
    const GraphicsResource buffer = CreateBufferAndWait(bufferInfo, {});

    GraphicsResource forged = buffer;
    forged.DeviceAddress = 0x123456789ull;
    forged.VkViewHandle = 0xAAAAull;
    forged.VkSamplerHandle = 0xBBBBull;
    forged.Domain = ResourceDomain::CPUToGPU;

    rhi::ResourceFuture<GraphicsResource> reference = context->ReferenceResource(forged);
    ASSERT_EQ(context->Wait(reference, k_TimeoutNs), rhi::FutureState::Complete) << rhi::ToString(reference.Error());

    EXPECT_EQ(reference.Get(), buffer);
    EXPECT_EQ(reference.Get().DeviceAddress, 0u);
    EXPECT_EQ(reference.Get().VkViewHandle, 0u);
    EXPECT_EQ(reference.Get().VkSamplerHandle, 0u);
    EXPECT_EQ(reference.Get().Domain, ResourceDomain::GPUOnly);

    DestroyAndWait(buffer);
}

TEST_F(ImageViewTest, DestroyingAViewLeavesTheImageWorking)
{
    rhi::ResourceFuture<GraphicsResource> imageReply = createPatternImage(1u, 1u);
    ASSERT_EQ(imageReply.State(), rhi::FutureState::Complete);
    const GraphicsResource image = imageReply.Get();

    const GraphicsResource first = createViewAndWait(image, ColorView(ImageViewType::Type2D, 0u, 1u, 0u, 1u));
    const int64_t retiredBefore = context->Counters().ResourcesRetired;
    DestroyAndWait(first);
    EXPECT_EQ(context->Counters().ResourcesRetired - retiredBefore, 1);

    // the old handle is stale, and the image answers a readback
    EXPECT_EQ(referenceError(first), rhi::ResourceError::StaleResource);
    const rhi::ImageUsageTransition sampledToSampled{ ImageUsageBits::ComputeShaderSRV, ImageUsageBits::ComputeShaderSRV };
    const std::vector<uint32_t> words = ReadBackImageWords(image, sampledToSampled, size_t{ k_ImageSize } * k_ImageSize * sizeof(uint32_t));
    EXPECT_EQ(words, ExpectedTexels(0u, 0u));

    // a second view of the image works, and has its own handle
    const GraphicsResource second = createViewAndWait(image, ColorView(ImageViewType::Type2D, 0u, 1u, 0u, 1u));
    EXPECT_NE(second.VkViewHandle, 0u);
    const std::array<TexelRead, 1> reads{ TexelRead{ 0u, k_ImageSize, k_ImageSize, 0u } };
    const std::vector<uint32_t> viewWords = readTexels(second, imageReply.Completion(), reads, size_t{ k_ImageSize } * k_ImageSize);
    EXPECT_EQ(viewWords, ExpectedTexels(0u, 0u));

    DestroyAndWait(image);
}

TEST_F(ImageViewTest, DestroyingTheImageRetiresItsViews)
{
    rhi::TimelineSemaphore timeline(rhiSystem->GetDevice()->Handle());
    ASSERT_EQ(context->Wait(context->RegisterConsumerTimeline(timeline.Handle()), k_TimeoutNs), rhi::FutureState::Complete);
    const ConsumerTimelineValue pending{ timeline.Handle(), 5u };
    context->Tick(std::span{ &pending, 1u });

    rhi::ResourceFuture<GraphicsResource> imageReply = createPatternImage(k_MipCount, 1u);
    ASSERT_EQ(imageReply.State(), rhi::FutureState::Complete);
    const GraphicsResource image = imageReply.Get();
    const GraphicsResource viewA = createViewAndWait(image, ColorView(ImageViewType::Type2D, 0u, 1u, 0u, 1u));
    const GraphicsResource viewB = createViewAndWait(image, ColorView(ImageViewType::Type2D, 2u, 2u, 0u, 1u));
    const int64_t retiredBefore = context->Counters().ResourcesRetired;

    rhi::OperationFuture destroy = context->DestroyResource(image);
    EXPECT_EQ(context->Wait(destroy, k_ShortWaitNs), rhi::FutureState::Pending);

    // the image and both views are refused at once
    EXPECT_EQ(referenceError(viewA), rhi::ResourceError::ResourceRetiring);
    EXPECT_EQ(referenceError(viewB), rhi::ResourceError::ResourceRetiring);
    EXPECT_EQ(referenceError(image), rhi::ResourceError::ResourceRetiring);

    rhi::ResourceFuture<GraphicsResource> lateView = context->CreateImageView(image, ColorView(ImageViewType::Type2D, 0u, 1u, 0u, 1u));
    EXPECT_EQ(context->Wait(lateView, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(lateView.Error(), rhi::ResourceError::ResourceRetiring);

    rhi::OperationFuture destroyView = context->DestroyResource(viewA);
    EXPECT_EQ(context->Wait(destroyView, k_TimeoutNs), rhi::FutureState::Failed);
    EXPECT_EQ(destroyView.Error(), rhi::ResourceError::ResourceRetiring);
    EXPECT_EQ(context->Counters().RetirementsPending, 1);

    ASSERT_TRUE(timeline.SetValue(5u).IsSuccess());
    context->Tick(std::span{ &pending, 1u });
    EXPECT_EQ(context->Wait(destroy, k_TimeoutNs), rhi::FutureState::Complete);

    // all three are gone: the views are stale as the image is
    EXPECT_EQ(referenceError(viewA), rhi::ResourceError::StaleResource);
    EXPECT_EQ(referenceError(viewB), rhi::ResourceError::StaleResource);
    EXPECT_EQ(referenceError(image), rhi::ResourceError::StaleResource);
    EXPECT_EQ(context->Counters().ResourcesRetired - retiredBefore, 3);
    EXPECT_EQ(context->Counters().RetirementsPending, 0);

    EXPECT_EQ(context->Wait(context->UnregisterConsumerTimeline(timeline.Handle()), k_TimeoutNs), rhi::FutureState::Complete);
}

TEST_F(ImageViewTest, AViewDestroyedBeforeItsImageIsFreedOnce)
{
    rhi::TimelineSemaphore timeline(rhiSystem->GetDevice()->Handle());
    ASSERT_EQ(context->Wait(context->RegisterConsumerTimeline(timeline.Handle()), k_TimeoutNs), rhi::FutureState::Complete);

    // an earlier destroy holds the first entry of the retirement list. when it retires, the list moves its last entry to
    // the front, so the entry of the image comes before the entry of the view
    const ConsumerTimelineValue earlier{ timeline.Handle(), 4u };
    context->Tick(std::span{ &earlier, 1u });
    BufferCreateInfo bufferInfo{};
    bufferInfo.Domain = ResourceDomain::GPUOnly;
    bufferInfo.Usage = BufferUsageBits::ComputeShaderUAV;
    bufferInfo.Size = 256u;
    const GraphicsResource buffer = CreateBufferAndWait(bufferInfo, {});
    rhi::OperationFuture destroyBuffer = context->DestroyResource(buffer);
    EXPECT_EQ(context->Wait(destroyBuffer, k_ShortWaitNs), rhi::FutureState::Pending);

    const ConsumerTimelineValue later{ timeline.Handle(), 5u };
    context->Tick(std::span{ &later, 1u });
    rhi::ResourceFuture<GraphicsResource> imageReply = createPatternImage(1u, 1u);
    ASSERT_EQ(imageReply.State(), rhi::FutureState::Complete);
    const GraphicsResource image = imageReply.Get();
    const GraphicsResource view = createViewAndWait(image, ColorView(ImageViewType::Type2D, 0u, 1u, 0u, 1u));
    const GraphicsResource other = createViewAndWait(image, ColorView(ImageViewType::Type2D, 0u, 1u, 0u, 1u));
    const int64_t retiredBefore = context->Counters().ResourcesRetired;

    rhi::OperationFuture destroyView = context->DestroyResource(view);
    rhi::OperationFuture destroyImage = context->DestroyResource(image);
    EXPECT_EQ(context->Wait(destroyView, k_ShortWaitNs), rhi::FutureState::Pending);
    EXPECT_EQ(context->Wait(destroyImage, k_ShortWaitNs), rhi::FutureState::Pending);
    EXPECT_EQ(context->Counters().RetirementsPending, 3);

    // the other view has no entry, and the destroy of the image tagged it
    EXPECT_EQ(referenceError(other), rhi::ResourceError::ResourceRetiring);

    ASSERT_TRUE(timeline.SetValue(4u).IsSuccess());
    context->Tick(std::span{ &later, 1u });
    EXPECT_EQ(context->Wait(destroyBuffer, k_TimeoutNs), rhi::FutureState::Complete);
    EXPECT_EQ(context->Wait(destroyView, k_ShortWaitNs), rhi::FutureState::Pending);
    EXPECT_EQ(context->Wait(destroyImage, k_ShortWaitNs), rhi::FutureState::Pending);

    ASSERT_TRUE(timeline.SetValue(5u).IsSuccess());
    context->Tick(std::span{ &later, 1u });
    EXPECT_EQ(context->Wait(destroyView, k_TimeoutNs), rhi::FutureState::Complete);
    EXPECT_EQ(context->Wait(destroyImage, k_TimeoutNs), rhi::FutureState::Complete);

    // the buffer, the image and its two views, each freed once
    EXPECT_EQ(context->Counters().ResourcesRetired - retiredBefore, 4);
    EXPECT_EQ(context->Counters().RetirementsPending, 0);

    EXPECT_EQ(context->Wait(context->UnregisterConsumerTimeline(timeline.Handle()), k_TimeoutNs), rhi::FutureState::Complete);
}

TEST_F(ImageViewTest, TheImageWaitsForTheAfterWaitOfAViewDestroy)
{
    rhi::TimelineSemaphore timeline(rhiSystem->GetDevice()->Handle());

    rhi::ResourceFuture<GraphicsResource> imageReply = createPatternImage(1u, 1u);
    ASSERT_EQ(imageReply.State(), rhi::FutureState::Complete);
    const GraphicsResource image = imageReply.Get();
    const GraphicsResource view = createViewAndWait(image, ColorView(ImageViewType::Type2D, 0u, 1u, 0u, 1u));

    // an entry holds one after wait, so the entry of the image waits on the one of its view
    rhi::OperationFuture destroyView = context->DestroyResource(view, rhi::GpuWait{ timeline.Handle(), 3u, true });
    rhi::OperationFuture destroyImage = context->DestroyResource(image);
    EXPECT_EQ(context->Wait(destroyView, k_ShortWaitNs), rhi::FutureState::Pending);
    EXPECT_EQ(context->Wait(destroyImage, k_ShortWaitNs), rhi::FutureState::Pending);

    ASSERT_TRUE(timeline.SetValue(3u).IsSuccess());
    context->Tick({});
    EXPECT_EQ(context->Wait(destroyView, k_TimeoutNs), rhi::FutureState::Complete);
    EXPECT_EQ(context->Wait(destroyImage, k_TimeoutNs), rhi::FutureState::Complete);
    EXPECT_EQ(context->Counters().RetirementsPending, 0);
}

TEST_F(ImageViewTest, ManyViewsComeAndGoWithNoLeak)
{
    rhi::ResourceFuture<GraphicsResource> imageReply = createPatternImage(k_MipCount, 1u);
    ASSERT_EQ(imageReply.State(), rhi::FutureState::Complete);
    const GraphicsResource image = imageReply.Get();

    const ResourceContextCounters before = context->Counters();

    for (int32_t i = 0; i < k_ManyViews; ++i)
    {
        const uint32_t mip = static_cast<uint32_t>(i) % k_MipCount;
        const GraphicsResource view = createViewAndWait(image, ColorView(ImageViewType::Type2D, mip, 1u, 0u, 1u));
        DestroyAndWait(view);
    }

    EXPECT_EQ(context->Counters().FuturesLive, before.FuturesLive);
    EXPECT_EQ(context->Counters().ResourcesRetired - before.ResourcesRetired, k_ManyViews);
    EXPECT_EQ(context->Counters().RetirementsPending, 0);

    // 64 views alive at once go with the image, and a view that leaked would be counted here
    {
        std::vector<rhi::ResourceFuture<GraphicsResource>> views;
        views.reserve(k_ManyViews);

        for (int32_t i = 0; i < k_ManyViews; ++i)
        {
            views.push_back(context->CreateImageView(image, ColorView(ImageViewType::Type2D, 0u, 1u, 0u, 1u)));
        }

        for (const rhi::ResourceFuture<GraphicsResource>& view : views)
        {
            EXPECT_EQ(context->Wait(view, k_TimeoutNs), rhi::FutureState::Complete);
        }

        const int64_t retiredBeforeImage = context->Counters().ResourcesRetired;
        DestroyAndWait(image);
        EXPECT_EQ(context->Counters().ResourcesRetired - retiredBeforeImage, k_ManyViews + 1);
    }

    EXPECT_EQ(context->Counters().FuturesLive, before.FuturesLive);
}
