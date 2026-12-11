#include "CommandBuffer.hpp"
#include "CommandPool.hpp"
#include "Device.hpp"
#include "Fence.hpp"
#include "ManifestDescriptors.hpp"
#include "Queue.hpp"
#include "ResourceContext.hpp"
#include "RhiAssert.hpp"
#include "RhiSystem.hpp"
#include "ShaderBundle.hpp"
#include "ShaderLibrary.hpp"
#include "ShaderManifest.hpp"
#include "ShaderManifestIndex.hpp"
#include "ShaderProgram.hpp"
#include "BootResult.hpp"
#include "DeviceConfig.hpp"
#include "HeadlessBoot.hpp"
#include "LoadedBundle.hpp"
#include "ModuleDescriptor.hpp"
#include "SpineNeeds.hpp"
#include "geo/Healpix.hpp"
#include "geo/SphereShape.hpp"
#include <vulkan/vulkan_core.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <iostream>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

// Runs ddHealpix (HealpixKernels.slang) on the GPU and compares it with planet_geo's double precision map:
// - HealpixFaceOffset for vertices of patches at quadtree levels 0 to k_DeepestLevel, against the exact difference of
//   two double positions. The error must stay below k_OffsetTolerancePerWidth of the patch width, so that a vertex is
//   placed to within a millimetre in a 4 km patch on an Earth-sized body. Every third patch is a polar corner patch.
// - HealpixFaceToDirection, absolute, within k_DirectionTolerance.

namespace
{
    constexpr uint64_t k_TimeoutNs = 10'000'000'000ull;
    constexpr uint32_t k_DeepestLevel = 22u;
    constexpr uint32_t k_SamplesPerLevel = 1024u;
    constexpr uint32_t k_RandomSeed = 0x6E0B10Cu;
    constexpr double k_OffsetTolerancePerWidth = 1.0e-6;
    // GPU sin and cos have absolute error bounds; NVIDIA measured 9.3e-7, so 2e-6 leaves room for other vendors
    constexpr double k_DirectionTolerance = 2.0e-6;
    constexpr double k_EarthRadius_m = 6.371e6;
    constexpr std::string_view k_ModuleName{ "HealpixKernels" };
    constexpr std::array<std::string_view, 1> k_EntryPoints{ "HealpixCS" };
    constexpr std::array<std::string_view, 2> k_OutputNames{ "OffsetOut", "DirectionOut" };

    struct Sample
    {
        uint32_t Level;
        uint32_t Face;
        geo::HealpixFacePoint Vertex;
        math::Double3 RefPosition;
        std::array<float, 4> Coords;
    };

    struct GpuBuffers
    {
        rhi::ResourceFuture<GraphicsResource> FacesReply;
        rhi::ResourceFuture<GraphicsResource> CoordsReply;
        GraphicsResource Faces;
        GraphicsResource Coords;
        std::vector<GraphicsResource> Outputs;
        GraphicsResource Readback;
    };

    [[nodiscard]] std::vector<Sample> BuildSamples();
    [[nodiscard]] bool WaitUntilResourceIsKnown(const rhi::ResourceFuture<GraphicsResource>& future) noexcept;
    [[nodiscard]] std::optional<GpuBuffers> CreateBuffers(ResourceContext& resources, std::span<const uint32_t> faces, std::span<const float> coords);
    void DestroyBuffers(ResourceContext& resources, const GpuBuffers& buffers);
    [[nodiscard]] bool RecordAndSubmit(rhi::Device& device, const rhi::ManifestProgram& program, VkDescriptorSet descriptor_set, const GpuBuffers& buffers, uint32_t sample_count);
    [[nodiscard]] int32_t CompareOutputs(std::span<const Sample> samples, std::span<const float> gpu_outputs);
    [[nodiscard]] int32_t RunAll(rhi::RhiSystem& rhi_system, ResourceContext& resources, const rhi::ShaderLibrary& library);
}

namespace
{
    constexpr bootstrap::BundleRequest k_Bundles[]
    {
        bootstrap::BundleRequest
        {
            .FileName = "ShaderLibrary.ldmanifest",
            .BuildTreePath = PLANET_GEO_GPU_TEST_MANIFEST,
            .Profile = rhi::k_SpirvProfileName,
        },
    };
}

int main(int argc, char* argv[])
{
    const bootstrap::DeviceConfig config
    {
        .ApiVersion = rhi::ApiVersion::Latest,
        .Validation = rhi::ValidationLayers::Full,
        .ApplicationName = "PlanetGeoGpuTest",
    };
    HeadlessBoot boot;

    if (!StartHeadlessBoot(boot, std::span{ argv, static_cast<size_t>(argc) }, k_Bundles, bootstrap::ShaderObjectNeeds(), config))
    {
        return 1;
    }

    const std::filesystem::path& bundlePath = boot.Content.Bundles().front().Path;
    rhi::ShaderLibraryResult<std::unique_ptr<rhi::ShaderLibrary>> library = rhi::ShaderLibrary::Open(bundlePath, rhi::k_SpirvProfileName);

    if (!library.has_value())
    {
        std::cerr << std::format("Failed to open {}: {}\n", bundlePath.string(), rhi::ToString(library.error()));
        return 1;
    }

    int32_t failures = 0;

    {
        ResourceContext& resources = boot.Gpu.Resources();

        failures = RunAll(boot.Device.Rhi(), resources, **library);
    }

    if (failures != 0)
    {
        std::cerr << std::format("PlanetGeoGpuTest: {} failure(s)\n", failures);
        return 1;
    }

    std::cout << "PlanetGeoGpuTest: ddHealpix matches planet_geo\n";
    return 0;
}

namespace
{
    std::vector<Sample> BuildSamples()
    {
        const geo::SphereShape unitSphere(1.0);
        std::mt19937_64 random(k_RandomSeed);
        std::uniform_real_distribution<double> unit(0.0, 1.0);
        std::vector<Sample> samples;
        samples.reserve(static_cast<size_t>(k_DeepestLevel + 1u) * k_SamplesPerLevel);

        for (uint32_t level = 0u; level <= k_DeepestLevel; ++level)
        {
            const uint32_t side = 1u << level;

            for (uint32_t i = 0u; i < k_SamplesPerLevel; ++i)
            {
                geo::PatchAddress patch
                {
                    .Root = static_cast<uint32_t>(random() % geo::k_HealpixFaceCount),
                    .Level = level,
                    .X = static_cast<uint32_t>(random() % side),
                    .Y = static_cast<uint32_t>(random() % side),
                };

                // every third patch touches a pole: the x = y = 1 corner of a north face, or x = y = 0 of a south face
                if (i % 3u == 0u)
                {
                    patch.Root = (i % 2u == 0u) ? patch.Root % 4u : 8u + (patch.Root % 4u);
                    patch.X = (patch.Root < 4u) ? side - 1u : 0u;
                    patch.Y = patch.X;
                }

                const double du = unit(random);
                const double dv = unit(random);
                const geo::SpherePatchReference reference = unitSphere.PatchReference(patch);
                const double size = 1.0 / static_cast<double>(side);
                const float deltaX = reference.CenterFromRef.x + static_cast<float>((du - 0.5) * size);
                const float deltaY = reference.CenterFromRef.y + static_cast<float>((dv - 0.5) * size);

                // the exact vertex is the rounded reference plus the float delta, as the GPU sees it
                const geo::HealpixFacePoint exactVertex
                {
                    .Face = patch.Root,
                    .X = static_cast<double>(reference.RefXY.x) + static_cast<double>(deltaX),
                    .Y = static_cast<double>(reference.RefXY.y) + static_cast<double>(deltaY),
                };

                samples.push_back(Sample
                {
                    .Level = level,
                    .Face = patch.Root,
                    .Vertex = exactVertex,
                    .RefPosition = reference.Position,
                    .Coords = { reference.RefXY.x, reference.RefXY.y, deltaX, deltaY },
                });
            }
        }

        return samples;
    }

    bool WaitUntilResourceIsKnown(const rhi::ResourceFuture<GraphicsResource>& future) noexcept
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);

        while (std::chrono::steady_clock::now() < deadline)
        {
            const rhi::FutureState status = future.State();

            if (status == rhi::FutureState::Created || status == rhi::FutureState::Complete)
            {
                return true;
            }

            if (status == rhi::FutureState::Failed)
            {
                return false;
            }

            std::this_thread::yield();
        }

        return false;
    }

    std::optional<GpuBuffers> CreateBuffers(ResourceContext& resources, std::span<const uint32_t> faces, std::span<const float> coords)
    {
        GpuBuffers buffers{};

        const RhiBufferResourceData facesData{ std::as_bytes(faces), 0u };
        BufferCreateInfo facesInfo{};
        facesInfo.Domain = ResourceDomain::GPUOnly;
        facesInfo.Usage = BufferUsageBits::ComputeShaderSRV;
        facesInfo.Size = faces.size_bytes();
        buffers.FacesReply = resources.CreateBuffer(facesInfo, std::span{ &facesData, 1u });

        const RhiBufferResourceData coordsData{ std::as_bytes(coords), 0u };
        BufferCreateInfo coordsInfo{};
        coordsInfo.Domain = ResourceDomain::GPUOnly;
        coordsInfo.Usage = BufferUsageBits::ComputeShaderSRV;
        coordsInfo.Size = coords.size_bytes();
        buffers.CoordsReply = resources.CreateBuffer(coordsInfo, std::span{ &coordsData, 1u });

        BufferCreateInfo outputInfo{};
        outputInfo.Domain = ResourceDomain::GPUOnly;
        outputInfo.Usage = BufferUsageBits::ComputeShaderUAV | BufferUsageBits::TransferSource;
        outputInfo.Size = coords.size_bytes();
        std::vector<rhi::ResourceFuture<GraphicsResource>> outputReplies;

        for (size_t outputIndex = 0; outputIndex < k_OutputNames.size(); ++outputIndex)
        {
            outputReplies.push_back(resources.CreateBuffer(outputInfo, {}));
        }

        BufferCreateInfo readbackInfo{};
        readbackInfo.Domain = ResourceDomain::GPUToCPU;
        readbackInfo.Usage = BufferUsageBits::TransferDestination;
        readbackInfo.Size = coords.size_bytes() * k_OutputNames.size();
        rhi::ResourceFuture<GraphicsResource> readbackReply = resources.CreateBuffer(readbackInfo, {});

        bool created = WaitUntilResourceIsKnown(buffers.FacesReply) && WaitUntilResourceIsKnown(buffers.CoordsReply);
        created = created && resources.Wait(readbackReply, k_TimeoutNs) == rhi::FutureState::Complete;

        for (const rhi::ResourceFuture<GraphicsResource>& reply : outputReplies)
        {
            created = created && resources.Wait(reply, k_TimeoutNs) == rhi::FutureState::Complete;
        }

        if (!created)
        {
            return std::nullopt;
        }

        buffers.Faces = buffers.FacesReply.Get();
        buffers.Coords = buffers.CoordsReply.Get();
        buffers.Readback = readbackReply.Get();

        for (const rhi::ResourceFuture<GraphicsResource>& reply : outputReplies)
        {
            buffers.Outputs.push_back(reply.Get());
        }

        return buffers;
    }

    void DestroyBuffers(ResourceContext& resources, const GpuBuffers& buffers)
    {
        std::vector<GraphicsResource> all{ buffers.Faces, buffers.Coords, buffers.Readback };
        all.insert(all.end(), buffers.Outputs.begin(), buffers.Outputs.end());

        for (const GraphicsResource& resource : all)
        {
            if (resource)
            {
                (void)resources.Wait(resources.DestroyResource(resource), k_TimeoutNs);
            }
        }
    }

    bool RecordAndSubmit(rhi::Device& device, const rhi::ManifestProgram& program, VkDescriptorSet descriptor_set, const GpuBuffers& buffers, uint32_t sample_count)
    {
        const uint64_t outputBytes = uint64_t{ sample_count } * 4u * sizeof(float);

        rhi::CommandPool commandPool(device.Handle(), rhi::CommandPool::Type::Compute, device.GetQueueFamilyIndices().Graphics);
        RhiAssert(commandPool.AllocateCommandBuffers(1));
        rhi::CommandBuffer commandBuffer(commandPool.GetCommandBuffer(0));
        RhiAssert(commandBuffer.Begin());
        RhiAssert(commandBuffer.BindShaders(program.Program()));

        const rhi::DescriptorSetHandle descriptorSetHandle{ reinterpret_cast<uint64_t>(descriptor_set) };
        commandBuffer.BindDescriptorSets(rhi::PipelineBindPoint::Compute, program.PipelineLayout(), 0, std::span{ &descriptorSetHandle, 1 });

        const uint32_t workgroupX = program.Workgroup()[0];
        commandBuffer.Dispatch((sample_count + workgroupX - 1u) / workgroupX, 1, 1);

        const rhi::GlobalBarrier toCopy{ rhi::PipelineStage::ComputeShader, rhi::Access::ShaderStorageWrite, rhi::PipelineStage::Copy, rhi::Access::TransferRead };
        commandBuffer.Barrier(rhi::DependencyInfo{ std::span{ &toCopy, 1 }, {}, {} });

        for (size_t outputIndex = 0; outputIndex < buffers.Outputs.size(); ++outputIndex)
        {
            const rhi::BufferCopy region{ 0u, outputIndex * outputBytes, outputBytes };
            commandBuffer.CopyBuffer(rhi::BufferHandle{ buffers.Outputs[outputIndex].VkHandle }, rhi::BufferHandle{ buffers.Readback.VkHandle }, std::span{ &region, 1 });
        }

        const rhi::GlobalBarrier toHost{ rhi::PipelineStage::Copy, rhi::Access::TransferWrite, rhi::PipelineStage::Host, rhi::Access::HostRead };
        commandBuffer.Barrier(rhi::DependencyInfo{ std::span{ &toHost, 1 }, {}, {} });
        RhiAssert(commandBuffer.End());

        // both uploads run on the transfer queue; the dispatch waits for the later ticket of the two
        const rhi::SemaphoreSubmitInfo uploadWaits[2]
        {
            { buffers.FacesReply.Completion().Semaphore, buffers.FacesReply.Completion().Value, rhi::PipelineStage::ComputeShader },
            { buffers.CoordsReply.Completion().Semaphore, buffers.CoordsReply.Completion().Value, rhi::PipelineStage::ComputeShader },
        };
        const rhi::CommandBufferHandle commandBufferHandle = commandBuffer.Handle();
        rhi::Fence fence(device.Handle());
        RhiAssert(rhi::QueueSubmit(device.GetGeneralQueue(), rhi::SubmitInfo{ std::span{ uploadWaits }, std::span{ &commandBufferHandle, 1 }, {} }, fence.Handle()));

        return fence.Wait();
    }

    int32_t CompareOutputs(std::span<const Sample> samples, std::span<const float> gpu_outputs)
    {
        const size_t count = samples.size();
        const std::span<const float> offsets = gpu_outputs.subspan(0u, count * 4u);
        const std::span<const float> directions = gpu_outputs.subspan(count * 4u, count * 4u);
        std::array<double, k_DeepestLevel + 1u> worstPerWidth{};
        double worstDirection = 0.0;
        bool finite = true;

        for (size_t i = 0u; i < count; ++i)
        {
            const Sample& sample = samples[i];
            const math::Double3 exactVertex = geo::HealpixFaceToDirection(sample.Vertex);
            const math::Double3 exactOffset = exactVertex - sample.RefPosition;
            const math::Double3 gpuOffset(offsets[i * 4u], offsets[(i * 4u) + 1u], offsets[(i * 4u) + 2u]);
            const math::Double3 gpuDirection(directions[i * 4u], directions[(i * 4u) + 1u], directions[(i * 4u) + 2u]);
            const double patchWidth = 1.0 / static_cast<double>(uint64_t{ 1 } << sample.Level);
            const double perWidth = (gpuOffset - exactOffset).Length() / patchWidth;
            const double directionError = (gpuDirection - exactVertex).Length();
            finite = finite && std::isfinite(perWidth) && std::isfinite(directionError);

            // a NaN never compares greater, so the negated tests keep it
            if (!(perWidth <= worstPerWidth[sample.Level]))
            {
                worstPerWidth[sample.Level] = perWidth;
            }

            if (!(directionError <= worstDirection))
            {
                worstDirection = directionError;
            }
        }

        int32_t failures = finite ? 0 : 1;

        for (uint32_t level = 0u; level <= k_DeepestLevel; ++level)
        {
            const double patchWidth_m = k_EarthRadius_m / static_cast<double>(uint64_t{ 1 } << level);
            const bool passed = worstPerWidth[level] <= k_OffsetTolerancePerWidth;
            (passed ? std::cout : std::cerr) << std::format("[{}] offset, level {:2}: {:.2e} of the patch width ({:.4f} mm in a {:.3f} km patch at Earth radius)\n",
                passed ? "pass" : "FAIL", level, worstPerWidth[level], worstPerWidth[level] * patchWidth_m * 1000.0, patchWidth_m / 1000.0);
            failures += passed ? 0 : 1;
        }

        const bool directionPassed = worstDirection <= k_DirectionTolerance;
        (directionPassed ? std::cout : std::cerr) << std::format("[{}] absolute direction: largest error {:.2e}, tolerance {:.0e}\n",
            directionPassed ? "pass" : "FAIL", worstDirection, k_DirectionTolerance);

        if (!finite)
        {
            std::cerr << "[FAIL] non-finite output\n";
        }

        return failures + (directionPassed ? 0 : 1);
    }

    int32_t RunAll(rhi::RhiSystem& rhi_system, ResourceContext& resources, const rhi::ShaderLibrary& library)
    {
        rhi::Device& device = *rhi_system.GetDevice();
        const VkDevice vkDevice = device.Handle().As<VkDevice>();

        rhi::ShaderLibraryResult<const lodestone::ManifestIndex*> index = library.ModuleIndex(k_ModuleName);

        if (!index.has_value())
        {
            std::cerr << std::format("module {} not found: {}\n", k_ModuleName, rhi::ToString(index.error()));
            return 1;
        }

        std::expected<lodestone::VariantKey, lodestone::QueryError> variant = (*index)->Query().SingleFor(k_EntryPoints);

        if (!variant.has_value())
        {
            std::cerr << std::format("variant query failed, code {}, axis '{}'\n", static_cast<int>(variant.error().Code), variant.error().AxisName);
            return 1;
        }

        rhi::ShaderLibraryResult<std::unique_ptr<rhi::ManifestProgram>> program = library.CreateProgram(device.Handle(), k_ModuleName, *variant, k_EntryPoints);

        if (!program.has_value())
        {
            std::cerr << std::format("program creation failed: {}\n", rhi::ToString(program.error()));
            return 1;
        }

        const std::vector<Sample> samples = BuildSamples();
        const uint32_t sampleCount = static_cast<uint32_t>(samples.size());
        std::vector<uint32_t> faces;
        std::vector<float> coords;
        faces.reserve(samples.size() * 4u);
        coords.reserve(samples.size() * 4u);

        for (const Sample& sample : samples)
        {
            faces.insert(faces.end(), { sample.Face, 0u, 0u, 0u });
            coords.insert(coords.end(), sample.Coords.begin(), sample.Coords.end());
        }

        std::optional<GpuBuffers> buffers = CreateBuffers(resources, faces, coords);

        if (!buffers.has_value())
        {
            std::cerr << "ResourceContext did not create the buffers\n";
            return 1;
        }

        // two storage buffers in, two out
        const VkDescriptorPoolSize poolSize{ VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4u };
        const VkDescriptorPoolCreateInfo poolInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, 1, 1, &poolSize };
        VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
        RhiAssert(rhi::Result(vkCreateDescriptorPool(vkDevice, &poolInfo, nullptr, &descriptorPool)));

        std::span<const rhi::DescriptorSetLayoutHandle> setLayouts = (*program)->SetLayouts();
        const VkDescriptorSetLayout setLayout = setLayouts[0].As<VkDescriptorSetLayout>();
        const VkDescriptorSetAllocateInfo setInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, descriptorPool, 1, &setLayout };
        VkDescriptorSet descriptorSet = VK_NULL_HANDLE;
        RhiAssert(rhi::Result(vkAllocateDescriptorSets(vkDevice, &setInfo, &descriptorSet)));

        BoundResources bound;
        bound.emplace("Faces", BoundResource{ buffers->Faces });
        bound.emplace("Coords", BoundResource{ buffers->Coords });

        for (size_t outputIndex = 0; outputIndex < k_OutputNames.size(); ++outputIndex)
        {
            bound.emplace(k_OutputNames[outputIndex], BoundResource{ buffers->Outputs[outputIndex] });
        }

        int32_t failures = 0;

        if (std::optional<std::string> error = WriteManifestDescriptors(vkDevice, descriptorSet, **index, *variant, k_EntryPoints, bound); error.has_value())
        {
            std::cerr << std::format("WriteManifestDescriptors: {}\n", *error);
            failures = 1;
        }
        else if (!RecordAndSubmit(device, **program, descriptorSet, *buffers, sampleCount))
        {
            std::cerr << "the dispatch did not finish\n";
            failures = 1;
        }
        else
        {
            const uint64_t readbackBytes = coords.size() * sizeof(float) * k_OutputNames.size();
            rhi::ResourceFuture<void*> mapReply = resources.MapBuffer(buffers->Readback, readbackBytes, 0u);

            if (resources.Wait(mapReply, k_TimeoutNs) != rhi::FutureState::Complete)
            {
                std::cerr << "MapBuffer failed on the readback buffer\n";
                failures = 1;
            }
            else
            {
                const std::span<const float> gpuOutputs{ static_cast<const float*>(mapReply.Get()), coords.size() * k_OutputNames.size() };
                failures = CompareOutputs(samples, gpuOutputs);

                if (resources.Wait(resources.UnmapBuffer(buffers->Readback, readbackBytes, 0u), k_TimeoutNs) != rhi::FutureState::Complete)
                {
                    std::cerr << "UnmapBuffer failed\n";
                    ++failures;
                }
            }
        }

        vkDestroyDescriptorPool(vkDevice, descriptorPool, nullptr);
        DestroyBuffers(resources, *buffers);

        return failures;
    }
}
