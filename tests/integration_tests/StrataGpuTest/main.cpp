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
#include "geo/Strata.hpp"
#include <vulkan/vulkan_core.h>
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

// Runs ddStrata (StrataKernels.slang) on the GPU and compares it with geo::EvaluateStrata in double, for four models:
// sine folds with a basement, chevron folds, folds with warp, plunge and faults, and faults alone. The CPU reads the
// same float inputs as the GPU (the models are rounded to float first).
// - The layer index agrees wherever the point is more than k_ContactMargin_m from a contact and k_FaultMargin_m from
//   a fault plane; nearer, float rounding can put it on the other side. The datum and the depth agree within
//   k_DatumTolerance_m away from fault planes. At most k_MaxSkippedFraction of the points are skipped.
// - The noise agrees within k_NoiseTolerance.
// - The bedding normal agrees within k_NormalTolerance, except at chevron hinges, where the slope jumps: a point
//   whose CPU normal changes by more than k_HingeJump within k_HingeProbe_m is skipped.
// --dump=<folder> writes the inputs and both outputs, for the numpy twin's check (scripts/erosion/strata_check.py).

namespace
{
    constexpr uint64_t k_TimeoutNs = 10'000'000'000ull;
    constexpr uint32_t k_PointsPerModel = 8192u;
    constexpr uint32_t k_RandomSeed = 0x57A7Au;
    constexpr double k_HalfExtent_m = 100'000.0;
    constexpr double k_LowestZ_m = -2000.0;
    constexpr double k_HighestZ_m = 3000.0;
    // float steps of a 100 km position are 8 mm; the steepest limbs multiply that by about 3, and sin of a large
    // angle adds a few more centimetres
    constexpr double k_DatumTolerance_m = 0.25;
    // 4x the largest datum error seen (4 cm)
    constexpr double k_ContactMargin_m = 0.15;
    constexpr double k_FaultMargin_m = 0.15;
    constexpr double k_MaxSkippedFraction = 0.02;
    constexpr double k_NoiseTolerance = 1.0e-5;
    // the noise input is u * k_NoiseScale on both sides, multiplied in float, so both see the same float
    constexpr float k_NoiseScale = 0.001f;
    // the slope is A k cos(angle); a float angle is good to about 3e-5 rad at 100 km, and slopes reach 3
    constexpr double k_NormalTolerance = 1.0e-3;
    constexpr double k_HingeProbe_m = 0.5;
    constexpr double k_HingeJump = 1.0e-2;
    // per point in the dump: datum, depth, layer, noise, normal x, y, z, 0
    constexpr size_t k_DumpStride = 8u;
    constexpr std::string_view k_ModuleName{ "StrataKernels" };
    constexpr std::array<std::string_view, 1> k_EntryPoints{ "StrataCS" };
    constexpr std::array<std::string_view, 3> k_OutputNames{ "SampleOut", "NoiseOut", "NormalOut" };
    constexpr std::string_view k_DumpPrefix{ "--dump=" };

    struct Model
    {
        geo::StrataParams Params;
        geo::StrataStack Stack;
    };

    struct GpuBuffers
    {
        rhi::ResourceFuture<GraphicsResource> ModelsReply;
        rhi::ResourceFuture<GraphicsResource> PointsReply;
        GraphicsResource Models;
        GraphicsResource Points;
        std::vector<GraphicsResource> Outputs;
        GraphicsResource Readback;
    };

    [[nodiscard]] std::vector<Model> BuildModels();
    [[nodiscard]] Model RoundToFloat(const Model& model);
    [[nodiscard]] std::vector<float> BuildPoints(uint32_t model_count);
    [[nodiscard]] bool WaitUntilResourceIsKnown(const rhi::ResourceFuture<GraphicsResource>& future) noexcept;
    [[nodiscard]] std::optional<GpuBuffers> CreateBuffers(ResourceContext& resources, std::span<const geo::StrataGpuModel> models, std::span<const float> points);
    void DestroyBuffers(ResourceContext& resources, const GpuBuffers& buffers);
    [[nodiscard]] bool RecordAndSubmit(rhi::Device& device, const rhi::ManifestProgram& program, VkDescriptorSet descriptor_set, const GpuBuffers& buffers, uint32_t point_count);
    [[nodiscard]] bool IsAtHinge(const Model& model, std::array<double, 2> u, const geo::StrataSample& reference);
    [[nodiscard]] int32_t CompareOutputs(std::span<const Model> models, std::span<const float> points, std::span<const float> gpu_outputs, const std::optional<std::filesystem::path>& dump_folder);
    void WriteDump(const std::filesystem::path& folder, std::span<const Model> models, std::span<const float> points, std::span<const double> cpu, std::span<const float> gpu);
    [[nodiscard]] int32_t RunAll(rhi::RhiSystem& rhi_system, ResourceContext& resources, const rhi::ShaderLibrary& library, const std::optional<std::filesystem::path>& dump_folder);
}

namespace
{
    constexpr bootstrap::BundleRequest k_Bundles[]
    {
        bootstrap::BundleRequest
        {
            .FileName = "ShaderLibrary.ldmanifest",
            .BuildTreePath = STRATA_GPU_TEST_MANIFEST,
            .Profile = rhi::k_SpirvProfileName,
        },
    };
}

int main(int argc, char* argv[])
{
    std::optional<std::filesystem::path> dumpFolder;

    for (int i = 1; i < argc; ++i)
    {
        const std::string_view argument{ argv[i] };

        if (argument.starts_with(k_DumpPrefix))
        {
            dumpFolder = std::filesystem::path{ argument.substr(k_DumpPrefix.size()) };
        }
    }

    const bootstrap::DeviceConfig config
    {
        .ApiVersion = rhi::ApiVersion::Latest,
        .Validation = rhi::ValidationLayers::Full,
        .ApplicationName = "StrataGpuTest",
    };
    HeadlessBoot boot;

    // the boot reads only the program name; --dump is this test's own argument
    if (!StartHeadlessBoot(boot, std::span{ argv, 1u }, k_Bundles, bootstrap::ShaderObjectNeeds(), config))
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

        failures = RunAll(boot.Device.Rhi(), resources, **library, dumpFolder);
    }

    if (failures != 0)
    {
        std::cerr << std::format("StrataGpuTest: {} failure(s)\n", failures);
        return 1;
    }

    std::cout << "StrataGpuTest: ddStrata matches planet_geo\n";
    return 0;
}

namespace
{
    std::vector<Model> BuildModels()
    {
        // a layered flood-basalt stack: thick flows, thin soft interbeds, then sandstone and limestone
        geo::StrataStack stack{};
        stack.Layers[0] = { .Thickness_m = 40.0, .Erodibility = 0.4, .TalusAngle_deg = 58.0, .Family = geo::RockFamily::MaficVolcanic, .Color = { 0.18f, 0.16f, 0.15f } };
        stack.Layers[1] = { .Thickness_m = 8.0, .Erodibility = 2.5, .TalusAngle_deg = 30.0, .Family = geo::RockFamily::ShaleSlate, .Color = { 0.45f, 0.25f, 0.18f } };
        stack.Layers[2] = { .Thickness_m = 25.0, .Erodibility = 0.9, .TalusAngle_deg = 36.0, .Family = geo::RockFamily::Sandstone, .Color = { 0.70f, 0.52f, 0.36f } };
        stack.Layers[3] = { .Thickness_m = 15.0, .Erodibility = 0.7, .TalusAngle_deg = 38.0, .Family = geo::RockFamily::Limestone, .Color = { 0.80f, 0.78f, 0.70f } };
        stack.LayerCount = 4u;
        stack.HasBasement = true;
        stack.BasementDepth_m = 2500.0;
        stack.Basement = { .Thickness_m = 0.0, .Erodibility = 0.3, .TalusAngle_deg = 42.0, .Family = geo::RockFamily::Granitic, .Color = { 0.60f, 0.52f, 0.50f } };

        geo::StrataStack noBasement = stack;
        noBasement.HasBasement = false;

        const geo::StrataParams sine
        {
            .FoldAxis = { 0.6, 0.8 },
            .Dip = { 0.01, -0.005 },
            .Datum_m = 500.0,
            .Shortening = 0.5,
            .Wavelength_m = 3000.0,
            .Sharpness = 0.0,
            .Phase_rad = 0.3,
            .WarpAmplitude_m = 0.0,
            .WarpWavelength_m = 0.0,
            .PlungeVariation = 0.0,
            .PlungeWavelength_m = 0.0,
            .FaultNormal = { 1.0, 0.0 },
            .FaultSpacing_m = 0.0,
            .FaultThrow_m = 0.0,
            .Seed = 41u,
        };

        geo::StrataParams chevron = sine;
        chevron.FoldAxis = { 1.0, 0.0 };
        chevron.Shortening = 0.7;
        chevron.Wavelength_m = 1200.0;
        chevron.Sharpness = 1.0;
        chevron.Seed = 7u;

        geo::StrataParams everything = sine;
        everything.Shortening = 0.35;
        everything.Wavelength_m = 2500.0;
        everything.Sharpness = 0.5;
        everything.WarpAmplitude_m = 400.0;
        everything.WarpWavelength_m = 8000.0;
        everything.PlungeVariation = 0.6;
        everything.PlungeWavelength_m = 20000.0;
        everything.FaultNormal = { 0.8, -0.6 };
        everything.FaultSpacing_m = 2500.0;
        everything.FaultThrow_m = 150.0;
        everything.Seed = 0xC0FFEEu;

        geo::StrataParams faultsOnly = sine;
        faultsOnly.Shortening = 1.0;
        faultsOnly.FaultSpacing_m = 900.0;
        faultsOnly.FaultThrow_m = 60.0;
        faultsOnly.Seed = 0u;

        return
        {
            RoundToFloat(Model{ .Params = sine, .Stack = stack }),
            RoundToFloat(Model{ .Params = chevron, .Stack = noBasement }),
            RoundToFloat(Model{ .Params = everything, .Stack = stack }),
            RoundToFloat(Model{ .Params = faultsOnly, .Stack = noBasement }),
        };
    }

    Model RoundToFloat(const Model& model)
    {
        const auto round = [](double value) { return static_cast<double>(static_cast<float>(value)); };
        Model rounded = model;
        geo::StrataParams& p = rounded.Params;
        p.FoldAxis = { round(p.FoldAxis[0]), round(p.FoldAxis[1]) };
        p.Dip = { round(p.Dip[0]), round(p.Dip[1]) };
        p.Datum_m = round(p.Datum_m);
        p.Shortening = round(p.Shortening);
        p.Wavelength_m = round(p.Wavelength_m);
        p.Sharpness = round(p.Sharpness);
        p.Phase_rad = round(p.Phase_rad);
        p.WarpAmplitude_m = round(p.WarpAmplitude_m);
        p.WarpWavelength_m = round(p.WarpWavelength_m);
        p.PlungeVariation = round(p.PlungeVariation);
        p.PlungeWavelength_m = round(p.PlungeWavelength_m);
        p.FaultNormal = { round(p.FaultNormal[0]), round(p.FaultNormal[1]) };
        p.FaultSpacing_m = round(p.FaultSpacing_m);
        p.FaultThrow_m = round(p.FaultThrow_m);
        rounded.Stack.BasementDepth_m = round(rounded.Stack.BasementDepth_m);

        for (geo::StrataLayer& layer : rounded.Stack.Layers)
        {
            layer.Thickness_m = round(layer.Thickness_m);
        }

        return rounded;
    }

    std::vector<float> BuildPoints(uint32_t model_count)
    {
        std::mt19937_64 random(k_RandomSeed);
        std::uniform_real_distribution<double> horizontal(-k_HalfExtent_m, k_HalfExtent_m);
        std::uniform_real_distribution<double> vertical(k_LowestZ_m, k_HighestZ_m);
        std::vector<float> points;
        points.reserve(static_cast<size_t>(model_count) * k_PointsPerModel * 4u);

        for (uint32_t model = 0u; model < model_count; ++model)
        {
            for (uint32_t i = 0u; i < k_PointsPerModel; ++i)
            {
                const float x = static_cast<float>(horizontal(random));
                const float y = static_cast<float>(horizontal(random));
                const float z = static_cast<float>(vertical(random));
                points.insert(points.end(), { x, y, z, std::bit_cast<float>(model) });
            }
        }

        return points;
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

    std::optional<GpuBuffers> CreateBuffers(ResourceContext& resources, std::span<const geo::StrataGpuModel> models, std::span<const float> points)
    {
        GpuBuffers buffers{};

        const RhiBufferResourceData modelsData{ std::as_bytes(models), 0u };
        BufferCreateInfo modelsInfo{};
        modelsInfo.Domain = ResourceDomain::GPUOnly;
        modelsInfo.Usage = BufferUsageBits::ComputeShaderSRV;
        modelsInfo.Size = models.size_bytes();
        buffers.ModelsReply = resources.CreateBuffer(modelsInfo, std::span{ &modelsData, 1u });

        const RhiBufferResourceData pointsData{ std::as_bytes(points), 0u };
        BufferCreateInfo pointsInfo{};
        pointsInfo.Domain = ResourceDomain::GPUOnly;
        pointsInfo.Usage = BufferUsageBits::ComputeShaderSRV;
        pointsInfo.Size = points.size_bytes();
        buffers.PointsReply = resources.CreateBuffer(pointsInfo, std::span{ &pointsData, 1u });

        BufferCreateInfo outputInfo{};
        outputInfo.Domain = ResourceDomain::GPUOnly;
        outputInfo.Usage = BufferUsageBits::ComputeShaderUAV | BufferUsageBits::TransferSource;
        outputInfo.Size = points.size_bytes();
        std::vector<rhi::ResourceFuture<GraphicsResource>> outputReplies;

        for (size_t outputIndex = 0; outputIndex < k_OutputNames.size(); ++outputIndex)
        {
            outputReplies.push_back(resources.CreateBuffer(outputInfo, {}));
        }

        BufferCreateInfo readbackInfo{};
        readbackInfo.Domain = ResourceDomain::GPUToCPU;
        readbackInfo.Usage = BufferUsageBits::TransferDestination;
        readbackInfo.Size = points.size_bytes() * k_OutputNames.size();
        rhi::ResourceFuture<GraphicsResource> readbackReply = resources.CreateBuffer(readbackInfo, {});

        bool created = WaitUntilResourceIsKnown(buffers.ModelsReply) && WaitUntilResourceIsKnown(buffers.PointsReply);
        created = created && resources.Wait(readbackReply, k_TimeoutNs) == rhi::FutureState::Complete;

        for (const rhi::ResourceFuture<GraphicsResource>& reply : outputReplies)
        {
            created = created && resources.Wait(reply, k_TimeoutNs) == rhi::FutureState::Complete;
        }

        if (!created)
        {
            return std::nullopt;
        }

        buffers.Models = buffers.ModelsReply.Get();
        buffers.Points = buffers.PointsReply.Get();
        buffers.Readback = readbackReply.Get();

        for (const rhi::ResourceFuture<GraphicsResource>& reply : outputReplies)
        {
            buffers.Outputs.push_back(reply.Get());
        }

        return buffers;
    }

    void DestroyBuffers(ResourceContext& resources, const GpuBuffers& buffers)
    {
        std::vector<GraphicsResource> all{ buffers.Models, buffers.Points, buffers.Readback };
        all.insert(all.end(), buffers.Outputs.begin(), buffers.Outputs.end());

        for (const GraphicsResource& resource : all)
        {
            if (resource)
            {
                (void)resources.Wait(resources.DestroyResource(resource), k_TimeoutNs);
            }
        }
    }

    bool RecordAndSubmit(rhi::Device& device, const rhi::ManifestProgram& program, VkDescriptorSet descriptor_set, const GpuBuffers& buffers, uint32_t point_count)
    {
        const uint64_t outputBytes = uint64_t{ point_count } * 4u * sizeof(float);

        rhi::CommandPool commandPool(device.Handle(), rhi::CommandPool::Type::Compute, device.GetQueueFamilyIndices().Graphics);
        RhiAssert(commandPool.AllocateCommandBuffers(1));
        rhi::CommandBuffer commandBuffer(commandPool.GetCommandBuffer(0));
        RhiAssert(commandBuffer.Begin());
        RhiAssert(commandBuffer.BindShaders(program.Program()));

        const rhi::DescriptorSetHandle descriptorSetHandle{ reinterpret_cast<uint64_t>(descriptor_set) };
        commandBuffer.BindDescriptorSets(rhi::PipelineBindPoint::Compute, program.PipelineLayout(), 0, std::span{ &descriptorSetHandle, 1 });

        const uint32_t workgroupX = program.Workgroup()[0];
        commandBuffer.Dispatch((point_count + workgroupX - 1u) / workgroupX, 1, 1);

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
            { buffers.ModelsReply.Completion().Semaphore, buffers.ModelsReply.Completion().Value, rhi::PipelineStage::ComputeShader },
            { buffers.PointsReply.Completion().Semaphore, buffers.PointsReply.Completion().Value, rhi::PipelineStage::ComputeShader },
        };
        const rhi::CommandBufferHandle commandBufferHandle = commandBuffer.Handle();
        rhi::Fence fence(device.Handle());
        RhiAssert(rhi::QueueSubmit(device.GetGeneralQueue(), rhi::SubmitInfo{ std::span{ uploadWaits }, std::span{ &commandBufferHandle, 1 }, {} }, fence.Handle()));

        return fence.Wait();
    }

    bool IsAtHinge(const Model& model, std::array<double, 2> u, const geo::StrataSample& reference)
    {
        const std::array<std::array<double, 2>, 4> probes
        {{
            { u[0] + k_HingeProbe_m, u[1] }, { u[0] - k_HingeProbe_m, u[1] }, { u[0], u[1] + k_HingeProbe_m }, { u[0], u[1] - k_HingeProbe_m },
        }};

        for (const std::array<double, 2>& probe : probes)
        {
            const geo::StrataSample near = geo::EvaluateStrata(model.Params, model.Stack, probe, 0.0);

            for (size_t axis = 0u; axis < 3u; ++axis)
            {
                if (std::abs(near.BeddingNormal[axis] - reference.BeddingNormal[axis]) > k_HingeJump)
                {
                    return true;
                }
            }
        }

        return false;
    }

    int32_t CompareOutputs(std::span<const Model> models, std::span<const float> points, std::span<const float> gpu_outputs, const std::optional<std::filesystem::path>& dump_folder)
    {
        const size_t count = points.size() / 4u;
        const std::span<const float> gpuSamples = gpu_outputs.subspan(0u, count * 4u);
        const std::span<const float> gpuNoise = gpu_outputs.subspan(count * 4u, count * 4u);
        const std::span<const float> gpuNormals = gpu_outputs.subspan(count * 8u, count * 4u);
        std::vector<double> worstDatum(models.size(), 0.0);
        std::vector<double> worstNoise(models.size(), 0.0);
        std::vector<double> worstNormal(models.size(), 0.0);
        std::vector<uint32_t> layerMismatches(models.size(), 0u);
        std::vector<uint32_t> skipped(models.size(), 0u);
        std::vector<uint32_t> hinges(models.size(), 0u);
        std::vector<double> cpu(count * k_DumpStride, 0.0);
        std::vector<float> gpu(count * k_DumpStride, 0.0f);
        bool finite = true;

        for (size_t i = 0u; i < count; ++i)
        {
            const uint32_t modelIndex = std::bit_cast<uint32_t>(points[(i * 4u) + 3u]);
            const Model& model = models[modelIndex];
            const std::array<double, 2> u{ points[i * 4u], points[(i * 4u) + 1u] };
            const double z = points[(i * 4u) + 2u];
            const geo::StrataSample reference = geo::EvaluateStrata(model.Params, model.Stack, u, z);
            const float noiseX = points[i * 4u] * k_NoiseScale;
            const float noiseY = points[(i * 4u) + 1u] * k_NoiseScale;
            const double referenceNoise = geo::StrataNoise(noiseX, noiseY, model.Params.Seed);

            const double gpuDatum = gpuSamples[i * 4u];
            const double gpuDepth = gpuSamples[(i * 4u) + 1u];
            const uint32_t gpuLayer = std::bit_cast<uint32_t>(gpuSamples[(i * 4u) + 2u]);
            const double noise = gpuNoise[i * 4u];
            const std::array<double, 3> gpuNormal{ gpuNormals[i * 4u], gpuNormals[(i * 4u) + 1u], gpuNormals[(i * 4u) + 2u] };

            // next to a fault plane the throw jumps, so the datum is compared only away from the planes
            const bool nearFault = reference.FaultDistance_m < k_FaultMargin_m;
            const bool nearEdge = nearFault || reference.ContactDistance_m < k_ContactMargin_m;
            const bool atHinge = IsAtHinge(model, u, reference);
            const double datumError = nearFault ? 0.0 : std::max(std::abs(gpuDatum - reference.DatumElevation_m), std::abs(gpuDepth - reference.Depth_m));
            const double noiseError = std::abs(noise - referenceNoise);
            double normalError = 0.0;

            for (size_t axis = 0u; axis < 3u && !atHinge; ++axis)
            {
                normalError = std::max(normalError, std::abs(gpuNormal[axis] - reference.BeddingNormal[axis]));
            }

            finite = finite && std::isfinite(gpuDatum) && std::isfinite(gpuDepth) && std::isfinite(noiseError) && std::isfinite(gpuNormal[0] + gpuNormal[1] + gpuNormal[2]);

            // a NaN never compares greater, so the negated tests keep it
            if (!(datumError <= worstDatum[modelIndex]))
            {
                worstDatum[modelIndex] = datumError;
            }

            if (!(noiseError <= worstNoise[modelIndex]))
            {
                worstNoise[modelIndex] = noiseError;
            }

            if (!(normalError <= worstNormal[modelIndex]))
            {
                worstNormal[modelIndex] = normalError;
            }

            hinges[modelIndex] += atHinge ? 1u : 0u;

            if (nearEdge)
            {
                ++skipped[modelIndex];
            }
            else if (gpuLayer != reference.Layer)
            {
                ++layerMismatches[modelIndex];
            }

            double* const cpuRow = cpu.data() + (i * k_DumpStride);
            float* const gpuRow = gpu.data() + (i * k_DumpStride);
            cpuRow[0] = reference.DatumElevation_m;
            cpuRow[1] = reference.Depth_m;
            cpuRow[2] = static_cast<double>(reference.Layer);
            cpuRow[3] = referenceNoise;
            gpuRow[0] = static_cast<float>(gpuDatum);
            gpuRow[1] = static_cast<float>(gpuDepth);
            gpuRow[2] = static_cast<float>(gpuLayer);
            gpuRow[3] = static_cast<float>(noise);

            for (size_t axis = 0u; axis < 3u; ++axis)
            {
                cpuRow[4u + axis] = reference.BeddingNormal[axis];
                gpuRow[4u + axis] = static_cast<float>(gpuNormal[axis]);
            }
        }

        int32_t failures = finite ? 0 : 1;

        for (size_t model = 0u; model < models.size(); ++model)
        {
            const double skippedFraction = static_cast<double>(skipped[model]) / static_cast<double>(k_PointsPerModel);
            const double hingeFraction = static_cast<double>(hinges[model]) / static_cast<double>(k_PointsPerModel);
            const bool valuesPassed = worstDatum[model] <= k_DatumTolerance_m && worstNoise[model] <= k_NoiseTolerance && layerMismatches[model] == 0u;
            const bool passed = valuesPassed && worstNormal[model] <= k_NormalTolerance && skippedFraction <= k_MaxSkippedFraction && hingeFraction <= k_MaxSkippedFraction;
            (passed ? std::cout : std::cerr) << std::format("[{}] model {}: datum and depth within {:.4f} m, noise within {:.2e}, normal within {:.2e}, {} layer mismatches, {:.2f}% next to a contact or fault, {:.2f}% at a hinge\n",
                passed ? "pass" : "FAIL", model, worstDatum[model], worstNoise[model], worstNormal[model], layerMismatches[model], 100.0 * skippedFraction, 100.0 * hingeFraction);
            failures += passed ? 0 : 1;
        }

        if (!finite)
        {
            std::cerr << "[FAIL] non-finite output\n";
        }

        if (dump_folder.has_value())
        {
            WriteDump(*dump_folder, models, points, cpu, gpu);
        }

        return failures;
    }

    void WriteDump(const std::filesystem::path& folder, std::span<const Model> models, std::span<const float> points, std::span<const double> cpu, std::span<const float> gpu)
    {
        std::filesystem::create_directories(folder);
        std::ofstream json(folder / "strata_models.json");
        json << "[\n";

        for (size_t index = 0u; index < models.size(); ++index)
        {
            const geo::StrataParams& p = models[index].Params;
            const geo::StrataStack& s = models[index].Stack;
            json << std::format("  {{\"fold_axis\": [{}, {}], \"dip\": [{}, {}], \"datum_m\": {}, \"shortening\": {}, \"wavelength_m\": {}, \"sharpness\": {}, \"phase_rad\": {}, ",
                p.FoldAxis[0], p.FoldAxis[1], p.Dip[0], p.Dip[1], p.Datum_m, p.Shortening, p.Wavelength_m, p.Sharpness, p.Phase_rad);
            json << std::format("\"warp_amplitude_m\": {}, \"warp_wavelength_m\": {}, \"plunge_variation\": {}, \"plunge_wavelength_m\": {}, \"fault_normal\": [{}, {}], \"fault_spacing_m\": {}, \"fault_throw_m\": {}, \"seed\": {}, ",
                p.WarpAmplitude_m, p.WarpWavelength_m, p.PlungeVariation, p.PlungeWavelength_m, p.FaultNormal[0], p.FaultNormal[1], p.FaultSpacing_m, p.FaultThrow_m, p.Seed);
            json << std::format("\"has_basement\": {}, \"basement_depth_m\": {}, \"thickness_m\": [", s.HasBasement ? "true" : "false", s.BasementDepth_m);

            for (uint32_t layer = 0u; layer < s.LayerCount; ++layer)
            {
                json << std::format("{}{}", (layer == 0u) ? "" : ", ", s.Layers[layer].Thickness_m);
            }

            json << std::format("]}}{}\n", (index + 1u == models.size()) ? "" : ",");
        }

        json << "]\n";

        // points: N x 4 (u.x, u.y, z, model index as uint bits); cpu and gpu: N x k_DumpStride
        std::ofstream pointsFile(folder / "strata_points.f32", std::ios::binary);
        pointsFile.write(reinterpret_cast<const char*>(points.data()), static_cast<std::streamsize>(points.size_bytes()));
        std::ofstream cpuFile(folder / "strata_cpu.f64", std::ios::binary);
        cpuFile.write(reinterpret_cast<const char*>(cpu.data()), static_cast<std::streamsize>(cpu.size_bytes()));
        std::ofstream gpuFile(folder / "strata_gpu.f32", std::ios::binary);
        gpuFile.write(reinterpret_cast<const char*>(gpu.data()), static_cast<std::streamsize>(gpu.size_bytes()));
        std::cout << std::format("wrote {}\n", folder.string());
    }

    int32_t RunAll(rhi::RhiSystem& rhi_system, ResourceContext& resources, const rhi::ShaderLibrary& library, const std::optional<std::filesystem::path>& dump_folder)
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

        const std::vector<Model> models = BuildModels();
        std::vector<geo::StrataGpuModel> packed;

        for (const Model& model : models)
        {
            packed.push_back(geo::PackStrataGpu(model.Params, model.Stack));
        }

        const std::vector<float> points = BuildPoints(static_cast<uint32_t>(models.size()));
        const uint32_t pointCount = static_cast<uint32_t>(points.size() / 4u);
        std::optional<GpuBuffers> buffers = CreateBuffers(resources, packed, points);

        if (!buffers.has_value())
        {
            std::cerr << "ResourceContext did not create the buffers\n";
            return 1;
        }

        // two storage buffers in, three out
        const VkDescriptorPoolSize poolSize{ VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 5u };
        const VkDescriptorPoolCreateInfo poolInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, 1, 1, &poolSize };
        VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
        RhiAssert(rhi::Result(vkCreateDescriptorPool(vkDevice, &poolInfo, nullptr, &descriptorPool)));

        std::span<const rhi::DescriptorSetLayoutHandle> setLayouts = (*program)->SetLayouts();
        const VkDescriptorSetLayout setLayout = setLayouts[0].As<VkDescriptorSetLayout>();
        const VkDescriptorSetAllocateInfo setInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, descriptorPool, 1, &setLayout };
        VkDescriptorSet descriptorSet = VK_NULL_HANDLE;
        RhiAssert(rhi::Result(vkAllocateDescriptorSets(vkDevice, &setInfo, &descriptorSet)));

        BoundResources bound;
        bound.emplace("Models", BoundResource{ buffers->Models });
        bound.emplace("Points", BoundResource{ buffers->Points });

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
        else if (!RecordAndSubmit(device, **program, descriptorSet, *buffers, pointCount))
        {
            std::cerr << "the dispatch did not finish\n";
            failures = 1;
        }
        else
        {
            const uint64_t readbackBytes = points.size() * sizeof(float) * k_OutputNames.size();
            rhi::ResourceFuture<void*> mapReply = resources.MapBuffer(buffers->Readback, readbackBytes, 0u);

            if (resources.Wait(mapReply, k_TimeoutNs) != rhi::FutureState::Complete)
            {
                std::cerr << "MapBuffer failed on the readback buffer\n";
                failures = 1;
            }
            else
            {
                const std::span<const float> gpuOutputs{ static_cast<const float*>(mapReply.Get()), points.size() * k_OutputNames.size() };
                failures = CompareOutputs(models, points, gpuOutputs, dump_folder);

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
