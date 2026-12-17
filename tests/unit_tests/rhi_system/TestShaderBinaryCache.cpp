#include <gtest/gtest.h>
#include "CommandBuffer.hpp"
#include "CommandPool.hpp"
#include "Device.hpp"
#include "Fence.hpp"
#include "Queue.hpp"
#include "RhiFlags.hpp"
#include "RhiHandle.hpp"
#include "RhiResult.hpp"
#include "RhiSystem.hpp"
#include "RhiSystemStart.hpp"
#include "RhiTypes.hpp"
#include "ShaderBinaryCache.hpp"
#include "ShaderProgram.hpp"
#include "ShaderTypes.hpp"
#include "StartTestRhi.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <ranges>
#include <memory>
#include <random>
#include <span>
#include <vector>
#include <vulkan/vulkan_core.h>

// The same shader as k_ProbeComputeSpv in TestExecutableStatistics.cpp:
//
// #version 450
// layout(local_size_x = 64) in;
// layout(set = 0, binding = 0) buffer Values { uint values[]; };
// void main()
// {
//     uint hash = gl_GlobalInvocationID.x;
//     for (int round = 0; round < 8; ++round)
//     {
//         hash ^= hash >> 16;
//         hash *= 0x7feb352du;
//         hash ^= hash >> 15;
//         hash *= 0x846ca68bu;
//     }
//     values[gl_GlobalInvocationID.x] = hash;
// }
constexpr static const uint32_t k_ProbeComputeSpv[] =
{
    0x07230203,0x00010600,0x0008000b,0x0000003c,0x00000000,0x00020011,0x00000001,0x0006000b,
    0x00000001,0x4c534c47,0x6474732e,0x3035342e,0x00000000,0x0003000e,0x00000000,0x00000001,
    0x0007000f,0x00000005,0x00000004,0x6e69616d,0x00000000,0x0000000b,0x00000033,0x00060010,
    0x00000004,0x00000011,0x00000040,0x00000001,0x00000001,0x00030003,0x00000002,0x000001c2,
    0x00040005,0x00000004,0x6e69616d,0x00000000,0x00040005,0x00000008,0x68736168,0x00000000,
    0x00080005,0x0000000b,0x475f6c67,0x61626f6c,0x766e496c,0x7461636f,0x496e6f69,0x00000044,
    0x00040005,0x00000012,0x6e756f72,0x00000064,0x00040005,0x00000031,0x756c6156,0x00007365,
    0x00050006,0x00000031,0x00000000,0x756c6176,0x00007365,0x00030005,0x00000033,0x00000000,
    0x00040047,0x0000000b,0x0000000b,0x0000001c,0x00040047,0x00000030,0x00000006,0x00000004,
    0x00030047,0x00000031,0x00000002,0x00050048,0x00000031,0x00000000,0x00000023,0x00000000,
    0x00040047,0x00000033,0x00000021,0x00000000,0x00040047,0x00000033,0x00000022,0x00000000,
    0x00020013,0x00000002,0x00030021,0x00000003,0x00000002,0x00040015,0x00000006,0x00000020,
    0x00000000,0x00040020,0x00000007,0x00000007,0x00000006,0x00040017,0x00000009,0x00000006,
    0x00000003,0x00040020,0x0000000a,0x00000001,0x00000009,0x0004003b,0x0000000a,0x0000000b,
    0x00000001,0x0004002b,0x00000006,0x0000000c,0x00000000,0x00040020,0x0000000d,0x00000001,
    0x00000006,0x00040015,0x00000010,0x00000020,0x00000001,0x00040020,0x00000011,0x00000007,
    0x00000010,0x0004002b,0x00000010,0x00000013,0x00000000,0x0004002b,0x00000010,0x0000001a,
    0x00000008,0x00020014,0x0000001b,0x0004002b,0x00000010,0x0000001e,0x00000010,0x0004002b,
    0x00000006,0x00000022,0x7feb352d,0x0004002b,0x00000010,0x00000026,0x0000000f,0x0004002b,
    0x00000006,0x0000002a,0x846ca68b,0x0004002b,0x00000010,0x0000002e,0x00000001,0x0003001d,
    0x00000030,0x00000006,0x0003001e,0x00000031,0x00000030,0x00040020,0x00000032,0x0000000c,
    0x00000031,0x0004003b,0x00000032,0x00000033,0x0000000c,0x00040020,0x00000037,0x0000000c,
    0x00000006,0x0004002b,0x00000006,0x00000039,0x00000040,0x0004002b,0x00000006,0x0000003a,
    0x00000001,0x0006002c,0x00000009,0x0000003b,0x00000039,0x0000003a,0x0000003a,0x00050036,
    0x00000002,0x00000004,0x00000000,0x00000003,0x000200f8,0x00000005,0x0004003b,0x00000007,
    0x00000008,0x00000007,0x0004003b,0x00000011,0x00000012,0x00000007,0x00050041,0x0000000d,
    0x0000000e,0x0000000b,0x0000000c,0x0004003d,0x00000006,0x0000000f,0x0000000e,0x0003003e,
    0x00000008,0x0000000f,0x0003003e,0x00000012,0x00000013,0x000200f9,0x00000014,0x000200f8,
    0x00000014,0x000400f6,0x00000016,0x00000017,0x00000000,0x000200f9,0x00000018,0x000200f8,
    0x00000018,0x0004003d,0x00000010,0x00000019,0x00000012,0x000500b1,0x0000001b,0x0000001c,
    0x00000019,0x0000001a,0x000400fa,0x0000001c,0x00000015,0x00000016,0x000200f8,0x00000015,
    0x0004003d,0x00000006,0x0000001d,0x00000008,0x000500c2,0x00000006,0x0000001f,0x0000001d,
    0x0000001e,0x0004003d,0x00000006,0x00000020,0x00000008,0x000500c6,0x00000006,0x00000021,
    0x00000020,0x0000001f,0x0003003e,0x00000008,0x00000021,0x0004003d,0x00000006,0x00000023,
    0x00000008,0x00050084,0x00000006,0x00000024,0x00000023,0x00000022,0x0003003e,0x00000008,
    0x00000024,0x0004003d,0x00000006,0x00000025,0x00000008,0x000500c2,0x00000006,0x00000027,
    0x00000025,0x00000026,0x0004003d,0x00000006,0x00000028,0x00000008,0x000500c6,0x00000006,
    0x00000029,0x00000028,0x00000027,0x0003003e,0x00000008,0x00000029,0x0004003d,0x00000006,
    0x0000002b,0x00000008,0x00050084,0x00000006,0x0000002c,0x0000002b,0x0000002a,0x0003003e,
    0x00000008,0x0000002c,0x000200f9,0x00000017,0x000200f8,0x00000017,0x0004003d,0x00000010,
    0x0000002d,0x00000012,0x00050080,0x00000010,0x0000002f,0x0000002d,0x0000002e,0x0003003e,
    0x00000012,0x0000002f,0x000200f9,0x00000014,0x000200f8,0x00000016,0x00050041,0x0000000d,
    0x00000034,0x0000000b,0x0000000c,0x0004003d,0x00000006,0x00000035,0x00000034,0x0004003d,
    0x00000006,0x00000036,0x00000008,0x00060041,0x00000037,0x00000038,0x00000033,0x00000013,
    0x00000035,0x0003003e,0x00000038,0x00000036,0x000100fd,0x00010038
};

namespace
{
    constexpr uint64_t k_TimeoutNs = 5'000'000'000ull;
    constexpr uint32_t k_GroupSize = 64u;
    constexpr uint32_t k_GroupCount = 4u;
    constexpr uint32_t k_ValueCount = k_GroupSize * k_GroupCount;

    [[nodiscard]] uint32_t CpuHash(uint32_t index) noexcept
    {
        uint32_t hash = index;

        for (int round = 0; round < 8; ++round)
        {
            hash ^= hash >> 16;
            hash *= 0x7feb352du;
            hash ^= hash >> 15;
            hash *= 0x846ca68bu;
        }

        return hash;
    }

    [[nodiscard]] std::vector<std::byte> ReadFile(const std::filesystem::path& path)
    {
        std::vector<std::byte> bytes(static_cast<size_t>(std::filesystem::file_size(path)));
        std::ifstream file(path, std::ios::binary);
        file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        return bytes;
    }
}

// rhi::ShaderBinaryCache through ShaderProgram::CreateFromBinary: a miss writes an entry, a hit makes a program that
// binds and dispatches, and every bad entry is a miss that still makes a working program
class ShaderBinaryCacheTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        const test_rhi::Needs needs{ .Features = test_rhi::k_ShaderObjectFeatures };

        rhiSystem = std::make_unique<rhi::RhiSystem>();

        const rhi::RhiSystemResult started = test_rhi::StartTestRhi(*rhiSystem, "ShaderBinaryCacheTest", rhi::ApiVersion::Vulkan13, rhi::ValidationLayers::WithSynchronization, needs);

        ASSERT_TRUE(started.Succeeded()) << started.Subject << ": " << started.Detail;
        device = rhiSystem->GetDevice();
        ASSERT_NE(device, nullptr);
        vkDevice = device->Handle().As<VkDevice>();

        const VkDescriptorSetLayoutBinding binding{ 0u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
        const VkDescriptorSetLayoutCreateInfo layoutInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 1u, &binding };
        ASSERT_EQ(vkCreateDescriptorSetLayout(vkDevice, &layoutInfo, nullptr, &setLayout), VK_SUCCESS);
        setLayoutHandle.Set(setLayout);

        const VkPipelineLayoutCreateInfo pipelineLayoutInfo{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1u, &setLayout, 0u, nullptr };
        ASSERT_EQ(vkCreatePipelineLayout(vkDevice, &pipelineLayoutInfo, nullptr, &pipelineLayout), VK_SUCCESS);

        std::random_device seed;
        folder = std::filesystem::temp_directory_path() / std::format("dd_shader_binary_cache_{:08x}{:08x}", seed(), seed());
    }

    void TearDown() override
    {
        if (device != nullptr)
        {
            device->WaitDeviceIdle();
        }

        if (pipelineLayout != VK_NULL_HANDLE)
        {
            vkDestroyPipelineLayout(vkDevice, pipelineLayout, nullptr);
        }

        if (setLayout != VK_NULL_HANDLE)
        {
            vkDestroyDescriptorSetLayout(vkDevice, setLayout, nullptr);
        }

        rhiSystem.reset();

        std::error_code ignored;
        std::filesystem::remove_all(folder, ignored);
    }

    // stage_flags changes the key: it goes into LayoutBindings only, not into the real layout
    [[nodiscard]] std::unique_ptr<rhi::ShaderProgram> createProgram(rhi::ShaderBinaryCache* cache, uint32_t key_stages)
    {
        const rhi::DescriptorBindingDescription binding{ 0u, 0u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1u, key_stages, 0u };
        rhi::ShaderBinaryOptions options
        {
            std::span<const uint32_t>(k_ProbeComputeSpv),
            rhi::ShaderStageFlags::Compute,
            "main",
            std::span<rhi::PushConstantRange>{},
            std::span<rhi::DescriptorSetLayoutHandle>{ &setLayoutHandle, 1u }
        };
        options.LayoutBindings = std::span{ &binding, 1u };

        std::unique_ptr<rhi::ShaderProgram> program;
        const rhi::Result result = rhi::ShaderProgram::CreateFromBinary(device->Handle(), std::span{ &options, 1u }, cache, program);
        EXPECT_TRUE(result.IsSuccess());
        return program;
    }

    // Binds the program, dispatches it into a host-visible buffer, and compares every word with the CPU
    void dispatchAndCheck(const rhi::ShaderProgram& program)
    {
        constexpr VkDeviceSize k_Bytes = k_ValueCount * sizeof(uint32_t);
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDescriptorPool pool = VK_NULL_HANDLE;

        const VkBufferCreateInfo bufferInfo{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, k_Bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, nullptr };
        ASSERT_EQ(vkCreateBuffer(vkDevice, &bufferInfo, nullptr, &buffer), VK_SUCCESS);
        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(vkDevice, buffer, &requirements);
        const VkMemoryAllocateInfo allocInfo
        {
            VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            nullptr,
            requirements.size,
            device->GetMemoryTypeIndex(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)
        };
        ASSERT_EQ(vkAllocateMemory(vkDevice, &allocInfo, nullptr, &memory), VK_SUCCESS);
        ASSERT_EQ(vkBindBufferMemory(vkDevice, buffer, memory, 0), VK_SUCCESS);

        const VkDescriptorPoolSize poolSize{ VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1u };
        const VkDescriptorPoolCreateInfo poolInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, 1u, 1u, &poolSize };
        ASSERT_EQ(vkCreateDescriptorPool(vkDevice, &poolInfo, nullptr, &pool), VK_SUCCESS);

        VkDescriptorSet set = VK_NULL_HANDLE;
        const VkDescriptorSetAllocateInfo setInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, pool, 1u, &setLayout };
        ASSERT_EQ(vkAllocateDescriptorSets(vkDevice, &setInfo, &set), VK_SUCCESS);

        const VkDescriptorBufferInfo described{ buffer, 0, k_Bytes };
        const VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 0u, 0u, 1u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &described, nullptr };
        vkUpdateDescriptorSets(vkDevice, 1u, &write, 0u, nullptr);

        rhi::CommandPool commandPool(device->Handle(), rhi::CommandPool::Type::Graphics, device->GetQueueFamilyIndices().Graphics);
        ASSERT_TRUE(commandPool.AllocateCommandBuffers(1).IsSuccess());
        rhi::CommandBuffer cmd(commandPool.GetCommandBuffer(0));
        const VkCommandBuffer vkCmd = cmd.Handle().As<VkCommandBuffer>();

        ASSERT_TRUE(cmd.Begin().IsSuccess());
        ASSERT_TRUE(program.BindShaders(cmd.Handle()).IsSuccess());
        vkCmdBindDescriptorSets(vkCmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout, 0u, 1u, &set, 0u, nullptr);
        vkCmdDispatch(vkCmd, k_GroupCount, 1u, 1u);

        // the shader writes, then the host reads after the fence
        const VkMemoryBarrier toHost{ VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT };
        vkCmdPipelineBarrier(vkCmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1u, &toHost, 0u, nullptr, 0u, nullptr);
        ASSERT_TRUE(cmd.End().IsSuccess());

        rhi::Fence fence(device->Handle());
        const rhi::CommandBufferHandle cmdHandle = cmd.Handle();
        ASSERT_TRUE(rhi::QueueSubmit(device->GetGeneralQueue(), rhi::SubmitInfo{ {}, std::span{ &cmdHandle, 1 }, {} }, fence.Handle()).IsSuccess());
        ASSERT_TRUE(fence.Wait(k_TimeoutNs));

        void* mapped = nullptr;
        ASSERT_EQ(vkMapMemory(vkDevice, memory, 0, k_Bytes, 0, &mapped), VK_SUCCESS);
        std::array<uint32_t, k_ValueCount> values{};
        std::memcpy(values.data(), mapped, k_Bytes);
        vkUnmapMemory(vkDevice, memory);

        for (uint32_t index = 0u; index < k_ValueCount; ++index)
        {
            ASSERT_EQ(values[index], CpuHash(index)) << "word " << index;
        }

        vkDestroyDescriptorPool(vkDevice, pool, nullptr);
        vkDestroyBuffer(vkDevice, buffer, nullptr);
        vkFreeMemory(vkDevice, memory, nullptr);
    }

    // a first program, so that the folder holds one entry; returns its path
    [[nodiscard]] std::filesystem::path writeOneEntry()
    {
        rhi::ShaderBinaryCache cache(*device, folder);
        const std::unique_ptr<rhi::ShaderProgram> program = createProgram(&cache, VK_SHADER_STAGE_COMPUTE_BIT);
        EXPECT_EQ(cache.Counts().Writes, 1u);
        return onlyEntry();
    }

    [[nodiscard]] std::filesystem::path onlyEntry() const
    {
        std::vector<std::filesystem::path> entries;

        for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(folder))
        {
            entries.push_back(entry.path());
        }

        EXPECT_EQ(entries.size(), 1u);
        return entries.empty() ? std::filesystem::path{} : entries.front();
    }

    // a new cache object reads the entry as a restarted process would: it must reject it, and still make a program
    void expectRejectedThenWorking()
    {
        rhi::ShaderBinaryCache cache(*device, folder);
        const std::unique_ptr<rhi::ShaderProgram> program = createProgram(&cache, VK_SHADER_STAGE_COMPUTE_BIT);
        ASSERT_NE(program, nullptr);

        const rhi::ShaderBinaryCacheCounts counts = cache.Counts();
        EXPECT_EQ(counts.Hits, 0u);
        EXPECT_EQ(counts.Misses, 1u);
        EXPECT_EQ(counts.Rejected, 1u);
        EXPECT_EQ(counts.Writes, 1u);
        dispatchAndCheck(*program);

        // the miss wrote a good entry again
        rhi::ShaderBinaryCache again(*device, folder);
        const std::unique_ptr<rhi::ShaderProgram> hit = createProgram(&again, VK_SHADER_STAGE_COMPUTE_BIT);
        EXPECT_EQ(again.Counts().Hits, 1u);
    }

    std::unique_ptr<rhi::RhiSystem> rhiSystem;
    rhi::Device* device{ nullptr };
    VkDevice vkDevice{ VK_NULL_HANDLE };
    VkDescriptorSetLayout setLayout{ VK_NULL_HANDLE };
    rhi::DescriptorSetLayoutHandle setLayoutHandle;
    VkPipelineLayout pipelineLayout{ VK_NULL_HANDLE };
    std::filesystem::path folder;
};

TEST_F(ShaderBinaryCacheTest, MissWritesThenHitBindsAndDispatches)
{
    {
        rhi::ShaderBinaryCache cache(*device, folder);
        ASSERT_TRUE(std::filesystem::is_directory(folder));
        const std::unique_ptr<rhi::ShaderProgram> program = createProgram(&cache, VK_SHADER_STAGE_COMPUTE_BIT);
        ASSERT_NE(program, nullptr);

        const rhi::ShaderBinaryCacheCounts counts = cache.Counts();
        EXPECT_EQ(counts.Hits, 0u);
        EXPECT_EQ(counts.Misses, 1u);
        EXPECT_EQ(counts.Writes, 1u);
        dispatchAndCheck(*program);
    }

    const std::filesystem::path entry = onlyEntry();
    EXPECT_GT(std::filesystem::file_size(entry), 0u);

    rhi::ShaderBinaryCache cache(*device, folder);
    const std::unique_ptr<rhi::ShaderProgram> program = createProgram(&cache, VK_SHADER_STAGE_COMPUTE_BIT);
    ASSERT_NE(program, nullptr);

    const rhi::ShaderBinaryCacheCounts counts = cache.Counts();
    EXPECT_EQ(counts.Hits, 1u);
    EXPECT_EQ(counts.Misses, 0u);
    EXPECT_EQ(counts.Rejected, 0u);
    EXPECT_EQ(counts.Writes, 0u);
    dispatchAndCheck(*program);
}

TEST_F(ShaderBinaryCacheTest, CorruptedDataIsAMiss)
{
    const std::filesystem::path entry = writeOneEntry();
    std::vector<std::byte> bytes = ReadFile(entry);
    ASSERT_FALSE(bytes.empty());
    bytes.back() ^= std::byte{ 0x5a };

    {
        std::ofstream file(entry, std::ios::binary | std::ios::trunc);
        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }

    expectRejectedThenWorking();
}

TEST_F(ShaderBinaryCacheTest, TruncatedFileIsAMiss)
{
    const std::filesystem::path entry = writeOneEntry();
    std::filesystem::resize_file(entry, std::filesystem::file_size(entry) / 2u);
    expectRejectedThenWorking();
}

TEST_F(ShaderBinaryCacheTest, WrongBinaryUuidIsAMiss)
{
    const std::filesystem::path entry = writeOneEntry();
    std::vector<std::byte> bytes = ReadFile(entry);

    rhi::ShaderBinaryCache probe(*device, folder);
    const std::span<const uint8_t, 16> uuid = probe.BinaryUuid();
    const auto uuidBytes = std::as_bytes(uuid);
    const auto found = std::ranges::search(bytes, uuidBytes);
    ASSERT_FALSE(found.empty());
    found.front() ^= std::byte{ 0x01 };

    {
        std::ofstream file(entry, std::ios::binary | std::ios::trunc);
        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }

    expectRejectedThenWorking();
}

TEST_F(ShaderBinaryCacheTest, ChangedKeyInputIsAMiss)
{
    [[maybe_unused]] const std::filesystem::path entry = writeOneEntry();

    // the same SPIR-V with other layout bindings is another program: a plain miss, not a rejected entry
    rhi::ShaderBinaryCache cache(*device, folder);
    const std::unique_ptr<rhi::ShaderProgram> program = createProgram(&cache, VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT);
    ASSERT_NE(program, nullptr);

    const rhi::ShaderBinaryCacheCounts counts = cache.Counts();
    EXPECT_EQ(counts.Hits, 0u);
    EXPECT_EQ(counts.Misses, 1u);
    EXPECT_EQ(counts.Rejected, 0u);
    EXPECT_EQ(counts.Writes, 1u);
    dispatchAndCheck(*program);

    const auto entries = std::distance(std::filesystem::directory_iterator(folder), std::filesystem::directory_iterator{});
    EXPECT_EQ(entries, 2);
}
