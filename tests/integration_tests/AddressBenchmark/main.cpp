#include "CommandBuffer.hpp"
#include "CommandPool.hpp"
#include "Device.hpp"
#include "DeviceConfig.hpp"
#include "DeviceRequirements.hpp"
#include "Fence.hpp"
#include "HeadlessBoot.hpp"
#include "LoadedBundle.hpp"
#include "ManifestDescriptors.hpp"
#include "ModuleDescriptor.hpp"
#include "Queue.hpp"
#include "QueryPool.hpp"
#include "ResourceContext.hpp"
#include "RhiAssert.hpp"
#include "RhiSystem.hpp"
#include "ShaderLibrary.hpp"
#include "ShaderManifest.hpp"
#include "ShaderManifestIndex.hpp"
#include "ShaderProgram.hpp"
#include <vulkan/vulkan_core.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <format>
#include <iostream>
#include <memory>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Times one job three ways: through a bound buffer, through a buffer device address (Slang chooses the alignment of each
// access), and through an address with Aligned 16. The working set is in L1, in L2 or in VRAM. Each round records every
// case in one command buffer and starts at another case, so that clock changes reach every case alike. The ratio of a
// case is the median over the rounds of (its time / the time of the bound case in the same round).

namespace
{
    constexpr std::string_view k_ProfileName{ "spirv-modern-mutable" };
    constexpr std::string_view k_ModuleName{ "AddressBenchmark" };
    constexpr uint64_t k_TimeoutNs = 5'000'000'000ull;
    constexpr uint64_t k_InputBytes = 128ull * 1024ull * 1024ull;
    // the wave sums use fewer elements than this at every wave size of 8 or more, and the check reads all of them
    constexpr uint64_t k_CheckedBytes = 8ull * 1024ull * 1024ull;
    constexpr uint32_t k_GroupThreads = 128u;
    constexpr uint32_t k_LoadsPerThread = 32u;
    constexpr uint32_t k_SumGroups = 32768u;
    constexpr uint32_t k_CopyGroups = 65535u;
    constexpr int32_t k_WarmupRounds = 10;
    constexpr int32_t k_TimedRounds = 100;
    constexpr uint32_t k_OutputCount = static_cast<uint32_t>(k_InputBytes / 16u);

    struct Record
    {
        std::array<float, 4> Fields{};
        std::array<float, 2> Direction{};
        std::array<uint32_t, 2> Packed{};
        std::array<uint32_t, 4> Bits{};
    };

    static_assert(sizeof(Record) == 48u);

    enum class Job : uint8_t
    {
        Invalid = 0,
        SumScalars,
        SumVectors,
        SumRecords,
        CopyVectors,
    };

    struct ProgramSpec
    {
        std::string_view EntryPoint;
        std::string_view Access;
        Job Kind{ Job::Invalid };
        uint32_t Stride{ 0u };
        // the index of the bound program of the same job
        int32_t Baseline{ 0 };
    };

    constexpr std::array<ProgramSpec, 11> k_Programs
    {
        ProgramSpec{ "ScalarBoundCS", "bound", Job::SumScalars, 4u, 0 },
        ProgramSpec{ "ScalarPointerCS", "pointer", Job::SumScalars, 4u, 0 },
        ProgramSpec{ "VectorBoundCS", "bound", Job::SumVectors, 16u, 2 },
        ProgramSpec{ "VectorPointerCS", "pointer", Job::SumVectors, 16u, 2 },
        ProgramSpec{ "VectorAlignedCS", "pointer, aligned 16", Job::SumVectors, 16u, 2 },
        ProgramSpec{ "RecordBoundCS", "bound", Job::SumRecords, 48u, 5 },
        ProgramSpec{ "RecordPointerCS", "pointer", Job::SumRecords, 48u, 5 },
        ProgramSpec{ "RecordAlignedCS", "pointer, aligned 16", Job::SumRecords, 48u, 5 },
        ProgramSpec{ "CopyBoundCS", "bound", Job::CopyVectors, 16u, 8 },
        ProgramSpec{ "CopyPointerCS", "pointer", Job::CopyVectors, 16u, 8 },
        ProgramSpec{ "CopyAlignedCS", "pointer, aligned 16", Job::CopyVectors, 16u, 8 },
    };

    struct WorkingSet
    {
        std::string_view Name;
        uint64_t Bytes{ 0u };
    };

    constexpr std::array<WorkingSet, 3> k_WorkingSets
    {
        WorkingSet{ "64 KiB", 64ull * 1024ull },
        WorkingSet{ "16 MiB", 16ull * 1024ull * 1024ull },
        WorkingSet{ "128 MiB", k_InputBytes },
    };

    constexpr int32_t k_ProgramCount = static_cast<int32_t>(k_Programs.size());
    constexpr int32_t k_CaseCount = k_ProgramCount * static_cast<int32_t>(k_WorkingSets.size());

    constexpr bootstrap::BundleRequest k_Bundles[]
    {
        bootstrap::BundleRequest
        {
            .FileName = "ShaderLibrary.ldmanifest",
            .BuildTreePath = ADDRESS_BENCHMARK_MANIFEST,
            .Profile = k_ProfileName,
        },
    };

    // the passes are shader objects, and the timestamps reset from the host
    constexpr bootstrap::Need k_AppNeeds[]
    {
        bootstrap::Need
        {
            .Name = rhi::k_ShaderObjectFeature,
            .Kind = bootstrap::NeedKind::DeviceFeature,
            .Level = bootstrap::NeedLevel::Required,
        },
        bootstrap::Need
        {
            .Name = rhi::k_QueryPoolFeature,
            .Kind = bootstrap::NeedKind::DeviceFeature,
            .Level = bootstrap::NeedLevel::Required,
        },
    };

    struct PushData
    {
        uint32_t IndexMask{ 0u };
        uint32_t OutputMask{ 0u };
    };

    struct Bench
    {
        rhi::Device* Device{ nullptr };
        ResourceContext* Resources{ nullptr };
        const rhi::ShaderLibrary* Library{ nullptr };
        std::vector<float> Floats;
        std::vector<Record> Records;
        GraphicsResource FloatInput{};
        GraphicsResource RecordInput{};
        GraphicsResource Output{};
        GraphicsResource Addresses{};
        GraphicsResource Readback{};
        std::vector<std::unique_ptr<rhi::ManifestProgram>> Programs;
        std::vector<VkDescriptorSet> Sets;
        VkDescriptorPool DescriptorPool{ VK_NULL_HANDLE };
        std::unique_ptr<rhi::CommandPool> Pool;
        std::unique_ptr<rhi::QueryPool> Queries;
        std::unique_ptr<rhi::Fence> Fence;
        double TimestampPeriodNs{ 0.0 };
        uint64_t TimestampMask{ 0u };
    };

    void MakeInputs(Bench& bench);
    [[nodiscard]] std::optional<GraphicsResource> CreateBuffer(Bench& bench, ResourceDomain domain, BufferUsageBits usage, size_t size, std::span<const std::byte> data);
    [[nodiscard]] bool CreateBuffers(Bench& bench);
    [[nodiscard]] bool CreateAddressBlock(Bench& bench, const lodestone::ManifestIndex& index, lodestone::VariantKey variant);
    [[nodiscard]] bool CreatePrograms(Bench& bench);
    [[nodiscard]] bool ReadTimestampInfo(Bench& bench);
    [[nodiscard]] uint32_t ElementsOf(int32_t case_index) noexcept;
    [[nodiscard]] PushData PushDataOf(int32_t case_index) noexcept;
    void RecordCase(const Bench& bench, rhi::CommandBuffer& cmd, int32_t case_index);
    [[nodiscard]] bool SubmitAndWait(const Bench& bench, rhi::CommandBuffer& cmd);
    [[nodiscard]] bool RunRound(const Bench& bench, int32_t round, std::span<double> microseconds);
    [[nodiscard]] double ExpectedTotal(const Bench& bench, int32_t case_index);
    [[nodiscard]] bool CheckCase(const Bench& bench, int32_t case_index);
    [[nodiscard]] double Percentile(std::vector<double> samples, int32_t percent);
    void PrintResults(const std::vector<std::vector<double>>& rounds);
    [[nodiscard]] bool Run(Bench& bench);
    void TearDown(Bench& bench);
}

int main(int argc, char** argv)
{
    bool validation = false;

    for (int32_t argIndex = 1; argIndex < argc; ++argIndex)
    {
        validation = validation || std::string_view{ argv[argIndex] } == "--validation";
    }

    const bootstrap::DeviceConfig config
    {
        .ApiVersion = rhi::ApiVersion::Latest,
        .Validation = validation ? rhi::ValidationLayers::Full : rhi::ValidationLayers::None,
        .ApplicationName = "AddressBenchmark",
    };
    HeadlessBoot boot;

    if (!StartHeadlessBoot(boot, std::span{ argv, static_cast<size_t>(argc) }, k_Bundles, k_AppNeeds, config))
    {
        return 1;
    }

    const std::filesystem::path& bundlePath = boot.Content.Bundles().front().Path;
    rhi::ShaderLibraryResult<std::unique_ptr<rhi::ShaderLibrary>> library = rhi::ShaderLibrary::Open(bundlePath, k_ProfileName);

    if (!library.has_value())
    {
        std::cerr << std::format("AddressBenchmark: failed to open {}: {}\n", bundlePath.string(), rhi::ToString(library.error()));
        return 1;
    }

    Bench bench{};
    bench.Device = boot.Device.Rhi().GetDevice();
    bench.Resources = &boot.Gpu.Resources();
    bench.Library = library->get();

    const bool succeeded = Run(bench);

    TearDown(bench);
    return succeeded ? 0 : 1;
}

namespace
{
    // Small whole numbers, so that every sum is exact in a float.
    void MakeInputs(Bench& bench)
    {
        bench.Floats.resize(k_InputBytes / sizeof(float));

        for (size_t i = 0u; i < bench.Floats.size(); ++i)
        {
            bench.Floats[i] = static_cast<float>((static_cast<uint32_t>(i) * 2654435761u) >> 26u);
        }

        bench.Records.resize(std::bit_floor(k_InputBytes / sizeof(Record)));

        for (size_t i = 0u; i < bench.Records.size(); ++i)
        {
            const uint32_t hashed = static_cast<uint32_t>(i) * 2654435761u;
            const float value = static_cast<float>(hashed >> 26u);
            bench.Records[i] = Record
            {
                .Fields = { value, value + 1.0f, value + 2.0f, value + 3.0f },
                .Direction = { value + 4.0f, value + 5.0f },
                .Packed = { hashed & 0x3Fu, (hashed >> 6u) & 0x3Fu },
                .Bits = { (hashed >> 8u) & 0x3Fu, (hashed >> 10u) & 0x3Fu, (hashed >> 12u) & 0x3Fu, (hashed >> 14u) & 0x3Fu },
            };
        }
    }

    std::optional<GraphicsResource> CreateBuffer(Bench& bench, ResourceDomain domain, BufferUsageBits usage, size_t size, std::span<const std::byte> data)
    {
        const BufferCreateInfo info{ .Domain = domain, .Usage = usage, .Size = size };
        const RhiBufferResourceData initial{ data, 0u };
        const std::span<const RhiBufferResourceData> initialData = data.empty() ? std::span<const RhiBufferResourceData>{} : std::span{ &initial, 1u };
        rhi::ResourceFuture<GraphicsResource> buffer = bench.Resources->CreateBuffer(info, initialData);

        if (bench.Resources->Wait(buffer, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            std::cerr << "AddressBenchmark: a buffer was not created\n";
            return std::nullopt;
        }

        return buffer.Get();
    }

    bool CreateBuffers(Bench& bench)
    {
        const std::span<const std::byte> floats = std::as_bytes(std::span{ bench.Floats });
        const std::span<const std::byte> records = std::as_bytes(std::span{ bench.Records });
        const BufferUsageBits outputUsage = BufferUsageBits::ComputeShaderUAV | BufferUsageBits::TransferSource | BufferUsageBits::TransferDestination;
        const std::optional<GraphicsResource> floatInput = CreateBuffer(bench, ResourceDomain::GPUOnly, BufferUsageBits::ComputeShaderSRV, floats.size(), floats);
        const std::optional<GraphicsResource> recordInput = CreateBuffer(bench, ResourceDomain::GPUOnly, BufferUsageBits::ComputeShaderSRV, records.size(), records);
        const std::optional<GraphicsResource> output = CreateBuffer(bench, ResourceDomain::GPUOnly, outputUsage, k_InputBytes, {});
        const std::optional<GraphicsResource> readback = CreateBuffer(bench, ResourceDomain::GPUToCPU, BufferUsageBits::TransferDestination, k_CheckedBytes, {});

        if (!floatInput.has_value() || !recordInput.has_value() || !output.has_value() || !readback.has_value())
        {
            return false;
        }

        bench.FloatInput = *floatInput;
        bench.RecordInput = *recordInput;
        bench.Output = *output;
        bench.Readback = *readback;

        // the buffers do not name DeviceAddress usage: ResourceContext gives each storage buffer an address
        if (bench.FloatInput.DeviceAddress == 0u || bench.RecordInput.DeviceAddress == 0u || bench.Output.DeviceAddress == 0u)
        {
            std::cerr << "AddressBenchmark: a storage buffer has no device address\n";
            return false;
        }

        return true;
    }

    bool CreateAddressBlock(Bench& bench, const lodestone::ManifestIndex& index, lodestone::VariantKey variant)
    {
        const std::array<std::pair<std::string_view, uint64_t>, 4> addresses
        {
            std::pair{ std::string_view{ "Scalars" }, bench.FloatInput.DeviceAddress },
            std::pair{ std::string_view{ "Vectors" }, bench.FloatInput.DeviceAddress },
            std::pair{ std::string_view{ "Records" }, bench.RecordInput.DeviceAddress },
            std::pair{ std::string_view{ "Output" }, bench.Output.DeviceAddress },
        };
        const lodestone::manifest::EnvironmentView& environment = index.View();
        const lodestone::manifest::ManifestResult<uint32_t> entryPoint = environment.Module().FindEntryPointIndex("CopyPointerCS");
        const std::optional<lodestone::manifest::VariantView> variantView = environment.VariantByKey(variant);

        if (!entryPoint.has_value() || !variantView.has_value())
        {
            return false;
        }

        std::vector<std::byte> block;
        int32_t written = 0;

        for (const lodestone::manifest::ResolvedResource resource : variantView->EntryPoint(*entryPoint).Layout())
        {
            if (resource.Name() != "globalParams")
            {
                continue;
            }

            block.resize(static_cast<size_t>(resource.ByteSize()));

            for (const lodestone::manifest::UniformMemberView member : resource.Members())
            {
                const auto found = std::ranges::find(addresses, member.Name(), &std::pair<std::string_view, uint64_t>::first);

                if (found == addresses.end())
                {
                    continue;
                }

                std::memcpy(block.data() + member.Offset(), &found->second, sizeof(uint64_t));
                ++written;
            }
        }

        if (written != static_cast<int32_t>(addresses.size()))
        {
            std::cerr << std::format("AddressBenchmark: the manifest describes {} of 4 pointers\n", written);
            return false;
        }

        const std::optional<GraphicsResource> buffer = CreateBuffer(bench, ResourceDomain::GPUOnly, BufferUsageBits::ComputeShaderUBO, block.size(), block);

        if (!buffer.has_value())
        {
            return false;
        }

        bench.Addresses = *buffer;
        return true;
    }

    bool CreatePrograms(Bench& bench)
    {
        const VkDevice vkDevice = bench.Device->Handle().As<VkDevice>();
        const rhi::ShaderLibraryResult<const lodestone::ManifestIndex*> index = bench.Library->ModuleIndex(k_ModuleName);

        if (!index.has_value())
        {
            std::cerr << std::format("AddressBenchmark: module not found: {}\n", rhi::ToString(index.error()));
            return false;
        }

        constexpr std::array<VkDescriptorPoolSize, 2> k_PoolSizes
        {
            VkDescriptorPoolSize{ VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, k_Programs.size() },
            VkDescriptorPoolSize{ VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, k_Programs.size() * 2u },
        };
        const VkDescriptorPoolCreateInfo poolInfo
        {
            VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0u, k_Programs.size(), k_PoolSizes.size(), k_PoolSizes.data()
        };
        RhiAssert(rhi::Result(vkCreateDescriptorPool(vkDevice, &poolInfo, nullptr, &bench.DescriptorPool)));

        for (const ProgramSpec& spec : k_Programs)
        {
            const std::span<const std::string_view> entryPoints{ &spec.EntryPoint, 1u };
            const std::expected<lodestone::VariantKey, lodestone::QueryError> variant = (*index)->Query().SingleFor(entryPoints);

            if (!variant.has_value())
            {
                std::cerr << std::format("AddressBenchmark: no single variant of {}\n", spec.EntryPoint);
                return false;
            }

            if (bench.Addresses.VkHandle == 0u && !CreateAddressBlock(bench, **index, *variant))
            {
                return false;
            }

            rhi::ShaderLibraryResult<std::unique_ptr<rhi::ManifestProgram>> program =
                bench.Library->CreateProgram(bench.Device->Handle(), k_ModuleName, *variant, entryPoints);

            if (!program.has_value())
            {
                std::cerr << std::format("AddressBenchmark: {}: {}\n", spec.EntryPoint, rhi::ToString(program.error()));
                return false;
            }

            const std::span<const rhi::DescriptorSetLayoutHandle> layouts = (*program)->SetLayouts();
            const VkDescriptorSetLayout layout = layouts.front().As<VkDescriptorSetLayout>();
            const VkDescriptorSetAllocateInfo setInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, bench.DescriptorPool, 1u, &layout };
            VkDescriptorSet set = VK_NULL_HANDLE;
            RhiAssert(rhi::Result(vkAllocateDescriptorSets(vkDevice, &setInfo, &set)));

            const BoundResources resources
            {
                { "BoundScalars", BoundResource{ .Resource = bench.FloatInput } },
                { "BoundVectors", BoundResource{ .Resource = bench.FloatInput } },
                { "BoundRecords", BoundResource{ .Resource = bench.RecordInput } },
                { "BoundOutput", BoundResource{ .Resource = bench.Output } },
                { "globalParams", BoundResource{ .Resource = bench.Addresses } },
            };
            const std::optional<std::string> error = WriteManifestDescriptors(vkDevice, set, **index, *variant, entryPoints, resources);

            if (error.has_value())
            {
                std::cerr << std::format("AddressBenchmark: {}\n", *error);
                return false;
            }

            bench.Programs.push_back(std::move(*program));
            bench.Sets.push_back(set);
        }

        return true;
    }

    bool ReadTimestampInfo(Bench& bench)
    {
        const VkPhysicalDevice physicalDevice = bench.Device->GetPhysicalDevice().As<VkPhysicalDevice>();
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(physicalDevice, &properties);
        bench.TimestampPeriodNs = static_cast<double>(properties.limits.timestampPeriod);

        uint32_t familyCount = 0u;
        vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &familyCount, nullptr);
        std::vector<VkQueueFamilyProperties> families(familyCount);
        vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &familyCount, families.data());

        const uint32_t validBits = families[bench.Device->GetQueueFamilyIndices().Graphics].timestampValidBits;

        if (validBits == 0u)
        {
            std::cerr << "AddressBenchmark: the graphics queue family has no timestamp bits\n";
            return false;
        }

        bench.TimestampMask = validBits >= 64u ? ~0ull : ((1ull << validBits) - 1ull);
        std::println("AddressBenchmark: device {}, timestamp period {:.3f} ns", properties.deviceName, bench.TimestampPeriodNs);
        return true;
    }

    uint32_t ElementsOf(int32_t case_index) noexcept
    {
        const ProgramSpec& spec = k_Programs[case_index % k_ProgramCount];
        const WorkingSet& set = k_WorkingSets[case_index / k_ProgramCount];
        return static_cast<uint32_t>(std::bit_floor(set.Bytes / spec.Stride));
    }

    PushData PushDataOf(int32_t case_index) noexcept
    {
        const uint32_t indexMask = ElementsOf(case_index) - 1u;
        const bool copies = k_Programs[case_index % k_ProgramCount].Kind == Job::CopyVectors;

        // a copy writes the elements that it reads, so its output has the size of its working set
        return PushData{ indexMask, copies ? indexMask : k_OutputCount - 1u };
    }

    void RecordCase(const Bench& bench, rhi::CommandBuffer& cmd, int32_t case_index)
    {
        const int32_t programIndex = case_index % k_ProgramCount;
        const rhi::ManifestProgram& program = *bench.Programs[programIndex];
        const PushData push = PushDataOf(case_index);
        const rhi::DescriptorSetHandle set{ reinterpret_cast<uint64_t>(bench.Sets[programIndex]) };
        const bool copies = k_Programs[programIndex].Kind == Job::CopyVectors;

        RhiAssert(cmd.BindShaders(program.Program()));
        cmd.BindDescriptorSets(rhi::PipelineBindPoint::Compute, program.PipelineLayout(), 0u, std::span{ &set, 1u });
        cmd.PushConstants(program.PipelineLayout(), rhi::ShaderStageFlags::Compute, 0u, std::as_bytes(std::span{ &push, 1u }));
        cmd.Dispatch(copies ? k_CopyGroups : k_SumGroups, 1u, 1u);
    }

    bool SubmitAndWait(const Bench& bench, rhi::CommandBuffer& cmd)
    {
        bench.Fence->Reset();
        const rhi::CommandBufferHandle handle = cmd.Handle();
        RhiAssert(rhi::QueueSubmit(bench.Device->GetGraphicsQueue(0u), rhi::SubmitInfo{ {}, std::span{ &handle, 1u }, {} }, bench.Fence->Handle()));
        return bench.Fence->Wait(k_TimeoutNs);
    }

    bool RunRound(const Bench& bench, int32_t round, std::span<double> microseconds)
    {
        const rhi::GlobalBarrier betweenCases
        {
            rhi::PipelineStage::ComputeShader, rhi::Access::ShaderStorageWrite,
            rhi::PipelineStage::ComputeShader, rhi::Access::ShaderStorageRead | rhi::Access::ShaderStorageWrite
        };

        RhiAssert(bench.Pool->Reset());
        bench.Queries->Reset(0u, k_CaseCount * 2u);
        rhi::CommandBuffer cmd(bench.Pool->GetCommandBuffer(0u));
        RhiAssert(cmd.Begin());

        for (int32_t step = 0; step < k_CaseCount; ++step)
        {
            const int32_t caseIndex = (step + round) % k_CaseCount;
            const uint32_t firstQuery = static_cast<uint32_t>(caseIndex) * 2u;

            cmd.Barrier(rhi::DependencyInfo{ std::span{ &betweenCases, 1u }, {}, {} });
            cmd.WriteTimestamp(rhi::PipelineStage::AllCommands, bench.Queries->Handle(), firstQuery);
            RecordCase(bench, cmd, caseIndex);
            cmd.WriteTimestamp(rhi::PipelineStage::AllCommands, bench.Queries->Handle(), firstQuery + 1u);
        }

        RhiAssert(cmd.End());

        std::array<uint64_t, static_cast<size_t>(k_CaseCount) * 2u> stamps{};

        if (!SubmitAndWait(bench, cmd) || !bench.Queries->TryGetResults(0u, k_CaseCount * 2u, stamps))
        {
            std::cerr << std::format("AddressBenchmark: round {} did not finish\n", round);
            return false;
        }

        for (size_t caseIndex = 0u; caseIndex < microseconds.size(); ++caseIndex)
        {
            const uint64_t ticks = (stamps[caseIndex * 2u + 1u] - stamps[caseIndex * 2u]) & bench.TimestampMask;
            microseconds[caseIndex] = static_cast<double>(ticks) * bench.TimestampPeriodNs / 1000.0;
        }

        return true;
    }

    // The sum over all four components of every value that the case loads.
    double ExpectedTotal(const Bench& bench, int32_t case_index)
    {
        const Job job = k_Programs[case_index % k_ProgramCount].Kind;
        const uint32_t elements = ElementsOf(case_index);
        double total = 0.0;

        for (uint32_t i = 0u; i < elements; ++i)
        {
            if (job == Job::SumScalars)
            {
                total += 4.0 * bench.Floats[i];
                continue;
            }

            if (job == Job::SumVectors)
            {
                total += double{ bench.Floats[i * 4u] } + bench.Floats[i * 4u + 1u] + bench.Floats[i * 4u + 2u] + bench.Floats[i * 4u + 3u];
                continue;
            }

            const Record& record = bench.Records[i];

            for (size_t component = 0u; component < 4u; ++component)
            {
                total += double{ record.Fields[component] } + record.Bits[component];
            }

            total += double{ record.Direction[0] } + record.Direction[1] + record.Packed[0] + record.Packed[1];
        }

        // every count is a power of two, so each element is loaded equally often
        const double loads = double{ k_SumGroups } * k_GroupThreads * k_LoadsPerThread;
        return total * (loads / elements);
    }

    bool CheckCase(const Bench& bench, int32_t case_index)
    {
        const ProgramSpec& spec = k_Programs[case_index % k_ProgramCount];
        const std::string_view setName = k_WorkingSets[case_index / k_ProgramCount].Name;

        RhiAssert(bench.Pool->Reset());
        rhi::CommandBuffer cmd(bench.Pool->GetCommandBuffer(0u));
        RhiAssert(cmd.Begin());

        const rhi::GlobalBarrier toFill{ rhi::PipelineStage::ComputeShader, rhi::Access::ShaderStorageWrite, rhi::PipelineStage::AllTransfer, rhi::Access::TransferWrite };
        cmd.Barrier(rhi::DependencyInfo{ std::span{ &toFill, 1u }, {}, {} });
        vkCmdFillBuffer(cmd.Handle().As<VkCommandBuffer>(), reinterpret_cast<VkBuffer>(bench.Output.VkHandle), 0u, VK_WHOLE_SIZE, 0u);
        const rhi::GlobalBarrier toShader{ rhi::PipelineStage::AllTransfer, rhi::Access::TransferWrite, rhi::PipelineStage::ComputeShader, rhi::Access::ShaderStorageWrite };
        cmd.Barrier(rhi::DependencyInfo{ std::span{ &toShader, 1u }, {}, {} });
        RecordCase(bench, cmd, case_index);
        const rhi::GlobalBarrier toCopy{ rhi::PipelineStage::ComputeShader, rhi::Access::ShaderStorageWrite, rhi::PipelineStage::AllTransfer, rhi::Access::TransferRead };
        cmd.Barrier(rhi::DependencyInfo{ std::span{ &toCopy, 1u }, {}, {} });
        const rhi::BufferCopy region{ 0u, 0u, k_CheckedBytes };
        cmd.CopyBuffer(rhi::BufferHandle{ bench.Output.VkHandle }, rhi::BufferHandle{ bench.Readback.VkHandle }, std::span{ &region, 1u });
        const rhi::GlobalBarrier toHost{ rhi::PipelineStage::AllTransfer, rhi::Access::TransferWrite, rhi::PipelineStage::Host, rhi::Access::HostRead };
        cmd.Barrier(rhi::DependencyInfo{ std::span{ &toHost, 1u }, {}, {} });
        RhiAssert(cmd.End());

        if (!SubmitAndWait(bench, cmd))
        {
            return false;
        }

        rhi::ResourceFuture<void*> mapped = bench.Resources->MapBuffer(bench.Readback, k_CheckedBytes, 0u);

        if (bench.Resources->Wait(mapped, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            return false;
        }

        const std::span<const float> values{ static_cast<const float*>(mapped.Get()), k_CheckedBytes / sizeof(float) };
        bool matches = true;

        if (spec.Kind == Job::CopyVectors)
        {
            const size_t copied = std::min<size_t>(values.size(), size_t{ ElementsOf(case_index) } * 4u);
            matches = std::ranges::equal(values.first(copied), std::span{ bench.Floats }.first(copied));
        }
        else
        {
            double total = 0.0;

            for (const float value : values)
            {
                total += value;
            }

            const double expected = ExpectedTotal(bench, case_index);
            matches = total == expected;

            if (!matches)
            {
                std::cerr << std::format("AddressBenchmark: total {}, expected {}\n", total, expected);
            }
        }

        rhi::OperationFuture unmapped = bench.Resources->UnmapBuffer(bench.Readback, k_CheckedBytes, 0u);

        if (bench.Resources->Wait(unmapped, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            return false;
        }

        if (!matches)
        {
            std::cerr << std::format("AddressBenchmark: {} over {} gave a wrong result\n", spec.EntryPoint, setName);
        }

        return matches;
    }

    double Percentile(std::vector<double> samples, int32_t percent)
    {
        std::ranges::sort(samples);
        const size_t rank = (samples.size() * static_cast<size_t>(percent) + 99u) / 100u;
        return samples[rank - 1u];
    }

    void PrintResults(const std::vector<std::vector<double>>& rounds)
    {
        std::println("");
        std::println("{:<17} {:<9} {:<21} {:>11} {:>9} {:>17}", "entry point", "set", "access", "median us", "ratio", "ratio p10 to p90");

        for (int32_t caseIndex = 0; caseIndex < k_CaseCount; ++caseIndex)
        {
            const ProgramSpec& spec = k_Programs[caseIndex % k_ProgramCount];
            const int32_t setIndex = caseIndex / k_ProgramCount;
            const int32_t baseline = setIndex * k_ProgramCount + spec.Baseline;
            std::vector<double> times;
            std::vector<double> ratios;

            for (const std::vector<double>& round : rounds)
            {
                times.push_back(round[caseIndex]);
                ratios.push_back(round[caseIndex] / round[baseline]);
            }

            std::println("{:<17} {:<9} {:<21} {:>11.1f} {:>9.3f} {:>8.3f} {:>8.3f}",
                         spec.EntryPoint, k_WorkingSets[setIndex].Name, spec.Access, Percentile(times, 50),
                         Percentile(ratios, 50), Percentile(ratios, 10), Percentile(ratios, 90));
        }
    }

    bool Run(Bench& bench)
    {
        MakeInputs(bench);

        if (!ReadTimestampInfo(bench) || !CreateBuffers(bench) || !CreatePrograms(bench))
        {
            return false;
        }

        bench.Pool = std::make_unique<rhi::CommandPool>(bench.Device->Handle(), rhi::CommandPool::Type::Graphics, bench.Device->GetQueueFamilyIndices().Graphics);
        RhiAssert(bench.Pool->AllocateCommandBuffers(1u));
        bench.Queries = std::make_unique<rhi::QueryPool>(bench.Device->Handle(), rhi::QueryType::Timestamp, k_CaseCount * 2u);
        bench.Fence = std::make_unique<rhi::Fence>(bench.Device->Handle());

        for (int32_t caseIndex = 0; caseIndex < k_CaseCount; ++caseIndex)
        {
            if (!CheckCase(bench, caseIndex))
            {
                return false;
            }
        }

        std::println("every case matches the CPU");

        std::vector<std::vector<double>> rounds;

        for (int32_t round = 0; round < k_WarmupRounds + k_TimedRounds; ++round)
        {
            std::vector<double> microseconds(static_cast<size_t>(k_CaseCount));

            if (!RunRound(bench, round, microseconds))
            {
                return false;
            }

            if (round >= k_WarmupRounds)
            {
                rounds.push_back(std::move(microseconds));
            }
        }

        PrintResults(rounds);
        return true;
    }

    void TearDown(Bench& bench)
    {
        bench.Device->WaitDeviceIdle();
        bench.Programs.clear();
        vkDestroyDescriptorPool(bench.Device->Handle().As<VkDevice>(), bench.DescriptorPool, nullptr);

        for (const GraphicsResource& buffer : { bench.FloatInput, bench.RecordInput, bench.Output, bench.Addresses, bench.Readback })
        {
            if (buffer.VkHandle == 0u)
            {
                continue;
            }

            rhi::OperationFuture destroyed = bench.Resources->DestroyResource(buffer);

            if (bench.Resources->Wait(destroyed, k_TimeoutNs) != rhi::FutureState::Complete)
            {
                std::cerr << "AddressBenchmark: a buffer was not destroyed\n";
            }
        }
    }
}
