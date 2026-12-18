#include "ErosionGraph.hpp"
#include "ErosionIo.hpp"
#include "ErosionOptions.hpp"
#include "ErosionTypes.hpp"
#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "Device.hpp"
#include "DeviceConfig.hpp"
#include "DeviceFilter.hpp"
#include "GraphBuilder.hpp"
#include "HeadlessBoot.hpp"
#include "LoadedBundle.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomGraph.hpp"
#include "ResourceContext.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiFlags.hpp"
#include "RhiHandle.hpp"
#include "RhiSystem.hpp"
#include "ShaderBundle.hpp"
#include "SpineNeeds.hpp"
#include "process/CrashReport.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <iostream>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace
{
    constexpr int32_t k_FrameSlots = 2;

    struct SimBuffers
    {
        GraphicsResource Uniforms;
        GraphicsResource StrataModel;
        GraphicsResource UpliftRate;
        GraphicsResource KMult;
        GraphicsResource Precip;
        GraphicsResource OceanBase;
        GraphicsResource EdgeInflow;
        GraphicsResource BedrockH;
        GraphicsResource SedimentH;
        GraphicsResource IceH;
        GraphicsResource WearH;
        GraphicsResource SedProvenance;
        GraphicsResource TransportDist;
        GraphicsResource WaterH;
        GraphicsResource DrainArea;
        GraphicsResource RockLayer;
        GraphicsResource Readback;
    };

    void PrintDiagnostics(const loom::CollectingSink& sink);
    [[nodiscard]] bool CreateAndSupplyBufferBytes(ResourceContext& resources,
                                                  loom::Graph& graph,
                                                  loom::ResourceKey<loom::Buffer> key,
                                                  std::span<const std::byte> initial_bytes,
                                                  BufferUsageBits usage,
                                                  ResourceDomain domain,
                                                  std::string_view name,
                                                  GraphicsResource& out_handle);
    [[nodiscard]] bool CreateReadbackBuffer(ResourceContext& resources,
                                            uint64_t byte_size,
                                            std::string_view name,
                                            GraphicsResource& out_handle);
    [[nodiscard]] bool TickStepGroup(loom::Graph& graph, ResourceContext& resources);
    [[nodiscard]] bool ReadbackBytes(ResourceContext& resources,
                                     const loom::Graph& graph,
                                     GraphicsResource src,
                                     GraphicsResource staging,
                                     std::span<std::byte> dst);
    void DestroyBuffers(ResourceContext& resources, const SimBuffers& bufs);
}

int main(int argc, char** argv)
{
    using namespace planet::erosion;
    foundation::process::InstallCrashReport();

    const std::span<char* const> arguments{ argv, static_cast<size_t>(argc) };
    RunOptions options = DefaultOptions();

    if (!ParseOptions(arguments, options))
    {
        return 1;
    }

    PatchData patch{};

    if (!LoadPatchDirectory(options.PatchDir, options.StrataModelPath, patch))
    {
        return 1;
    }

    const int32_t cellCount = patch.Width * patch.Height;

    HeadlessBoot boot{};
    bootstrap::DeviceConfig deviceConfig{};
    deviceConfig.Validation = options.ValidationFull ? rhi::ValidationLayers::Full : rhi::ValidationLayers::None;
    deviceConfig.ApplicationName = "PlanetErosionPatch";

    constexpr bootstrap::BundleRequest k_Bundles[]
    {
        bootstrap::BundleRequest
        {
            .FileName = "ShaderLibrary.ldmanifest",
            .BuildTreePath = PLANET_EROSION_MANIFEST,
            .Profile = rhi::k_SpirvProfileName,
        },
    };

    if (!StartHeadlessBoot(boot, std::span{ argv, 1u }, k_Bundles, bootstrap::ShaderObjectNeeds(), deviceConfig))
    {
        return 1;
    }

    const GraphConfig graphCfg
    {
        .Width = patch.Width,
        .Height = patch.Height,
        .CellCount = cellCount,
        .AreaSolver = options.AreaSolver,
        .FillPasses = options.FillPasses,
        .AreaPasses = options.AreaPasses,
    };

    loom::GraphBuilder builder{ "ErosionPatch", "planet_erosion_shaders" };
    BuildGraph(builder, graphCfg);

    loom::CollectingSink sink{};
    const rhi::Device& device = *boot.Device.Rhi().GetDevice();
    const bootstrap::DeviceFilter filter = boot.Device.Filter();
    const loom::CompileInputs compileInputs
    {
        .Bundle = boot.Content.Bundles().front().Bundle,
        .Supports = filter.Supports,
        .SupportsUser = filter.User,
        .ShaderLimits = loom::ShaderLimitsOf(device),
        .Limits = loom::LayoutLimitsOf(device),
    };

    std::optional<loom::CompiledGraph> compiled = loom::Compile(builder, compileInputs, sink);

    if (!compiled.has_value())
    {
        std::cerr << "PlanetErosionPatch: loom::Compile failed\n";
        PrintDiagnostics(sink);
        return 1;
    }

    ResourceContext& resources = boot.Gpu.Resources();
    const loom::RealizeInputs realizeInputs
    {
        .Resources = resources,
        .Device = device,
        .FrameSlots = k_FrameSlots,
        .Timestamps = loom::PassTimestamps::Off,
        .Aliasing = loom::MemoryAliasing::On,
        .Sink = sink,
        .FrameTargets = {},
        .TargetSettleSeconds = 0.0,
        .Debug = loom::LoomDebugModes{},
    };

    loom::RealizeResult realized = loom::Graph::Realize(std::move(*compiled), realizeInputs);

    if (!realized.has_value())
    {
        std::cerr << "PlanetErosionPatch: loom::Graph::Realize failed\n";
        PrintDiagnostics(sink);
        return 1;
    }

    std::unique_ptr<loom::Graph> graph = std::move(*realized);

    uint32_t flags = 0u;

    if (patch.HasStrata)
    {
        flags |= k_FlagUseStrata;
    }

    if (options.AreaSolver == AreaMode::Exact)
    {
        flags |= k_FlagExactArea;
    }

    const double degToRad = std::numbers::pi / 180.0;
    const UniformsHost uniforms
    {
        .Width = static_cast<uint32_t>(patch.Width),
        .Height = static_cast<uint32_t>(patch.Height),
        .CellCount = static_cast<uint32_t>(cellCount),
        .Flags = flags,
        .DxM = static_cast<float>(patch.DxM),
        .InvDxM = static_cast<float>(1.0 / patch.DxM),
        .CellAreaM2 = static_cast<float>(patch.DxM * patch.DxM),
        .DtYr = static_cast<float>(options.DtYr),
        .BaseK = static_cast<float>(options.BaseK),
        .StreamM = static_cast<float>(options.StreamM),
        .StreamN = static_cast<float>(options.StreamN),
        .BaseDiffusivity = static_cast<float>(options.BaseDiffusivity),
        .DefaultTalusTan = static_cast<float>(std::tan(options.DefaultTalusDeg * degToRad)),
        .DefaultScreeTan = static_cast<float>(std::tan(options.DefaultScreeDeg * degToRad)),
        .TalusRelax = static_cast<float>(options.TalusRelax),
        .DepositionG = static_cast<float>(options.DepositionG),
        .FillEpsM = static_cast<float>(options.FillEpsM),
        .SeaLevelOffsetM = static_cast<float>(options.SeaLevelOffsetM),
        .UpliftScale = static_cast<float>(options.UpliftScale),
        .PrecipScale = static_cast<float>(options.PrecipScale),
        .OriginXM = static_cast<float>(patch.OriginXM),
        .OriginYM = static_cast<float>(patch.OriginYM),
        .FillLdsIters = static_cast<uint32_t>(options.FillLdsIters),
        .AreaLdsIters = static_cast<uint32_t>(options.AreaLdsIters),
    };

    const std::vector<float> zeroFloats(static_cast<size_t>(cellCount), 0.0f);
    const std::vector<uint32_t> zeroUints(static_cast<size_t>(cellCount), 0u);
    const std::vector<uint32_t> zeroProv(static_cast<size_t>(cellCount) * 4u, 0u);
    std::vector<float> initArea(static_cast<size_t>(cellCount), 0.0f);

    for (size_t i = 0u; i < static_cast<size_t>(cellCount); ++i)
    {
        if (patch.OceanBase[i] <= k_LandSentinel * 0.5f)
        {
            initArea[i] = uniforms.CellAreaM2 + patch.EdgeInflow[i];
        }
    }

    constexpr BufferUsageBits k_GpuUav = BufferUsageBits::ComputeShaderUAV | BufferUsageBits::TransferSource;
    SimBuffers bufs{};
    const bool uploaded =
        CreateAndSupplyBufferBytes(resources, *graph, Keys::Uniforms,
                                   std::as_bytes(std::span{ &uniforms, 1u }),
                                   BufferUsageBits::ComputeShaderUBO, ResourceDomain::CPUToGPU, "Erosion.Uniforms", bufs.Uniforms) &&
        CreateAndSupplyBufferBytes(resources, *graph, Keys::StrataModel,
                                   std::as_bytes(std::span{ &patch.StrataGpu, 1u }),
                                   k_GpuUav, ResourceDomain::GPUOnly, "Erosion.StrataModel", bufs.StrataModel) &&
        CreateAndSupplyBufferBytes(resources, *graph, Keys::UpliftRate,
                                   std::as_bytes(std::span{ patch.UpliftRate }),
                                   k_GpuUav, ResourceDomain::GPUOnly, "Erosion.UpliftRate", bufs.UpliftRate) &&
        CreateAndSupplyBufferBytes(resources, *graph, Keys::KMult,
                                   std::as_bytes(std::span{ patch.KMult }),
                                   k_GpuUav, ResourceDomain::GPUOnly, "Erosion.KMult", bufs.KMult) &&
        CreateAndSupplyBufferBytes(resources, *graph, Keys::Precip,
                                   std::as_bytes(std::span{ patch.Precip }),
                                   k_GpuUav, ResourceDomain::GPUOnly, "Erosion.Precip", bufs.Precip) &&
        CreateAndSupplyBufferBytes(resources, *graph, Keys::OceanBase,
                                   std::as_bytes(std::span{ patch.OceanBase }),
                                   k_GpuUav, ResourceDomain::GPUOnly, "Erosion.OceanBase", bufs.OceanBase) &&
        CreateAndSupplyBufferBytes(resources, *graph, Keys::EdgeInflow,
                                   std::as_bytes(std::span{ patch.EdgeInflow }),
                                   k_GpuUav, ResourceDomain::GPUOnly, "Erosion.EdgeInflow", bufs.EdgeInflow) &&
        CreateAndSupplyBufferBytes(resources, *graph, Keys::BedrockH,
                                   std::as_bytes(std::span{ patch.StartH }),
                                   k_GpuUav, ResourceDomain::GPUOnly, "Erosion.BedrockH", bufs.BedrockH) &&
        CreateAndSupplyBufferBytes(resources, *graph, Keys::SedimentH,
                                   std::as_bytes(std::span{ zeroFloats }),
                                   k_GpuUav, ResourceDomain::GPUOnly, "Erosion.SedimentH", bufs.SedimentH) &&
        CreateAndSupplyBufferBytes(resources, *graph, Keys::IceH,
                                   std::as_bytes(std::span{ zeroFloats }),
                                   k_GpuUav, ResourceDomain::GPUOnly, "Erosion.IceH", bufs.IceH) &&
        CreateAndSupplyBufferBytes(resources, *graph, Keys::WearH,
                                   std::as_bytes(std::span{ zeroFloats }),
                                   k_GpuUav, ResourceDomain::GPUOnly, "Erosion.WearH", bufs.WearH) &&
        CreateAndSupplyBufferBytes(resources, *graph, Keys::SedProvenance,
                                   std::as_bytes(std::span{ zeroProv }),
                                   k_GpuUav, ResourceDomain::GPUOnly, "Erosion.SedProvenance", bufs.SedProvenance) &&
        CreateAndSupplyBufferBytes(resources, *graph, Keys::TransportDist,
                                   std::as_bytes(std::span{ zeroFloats }),
                                   k_GpuUav, ResourceDomain::GPUOnly, "Erosion.TransportDist", bufs.TransportDist) &&
        CreateAndSupplyBufferBytes(resources, *graph, Keys::WaterH,
                                   std::as_bytes(std::span{ patch.StartH }),
                                   k_GpuUav, ResourceDomain::GPUOnly, "Erosion.WaterH", bufs.WaterH) &&
        CreateAndSupplyBufferBytes(resources, *graph, Keys::DrainArea,
                                   std::as_bytes(std::span{ initArea }),
                                   k_GpuUav, ResourceDomain::GPUOnly, "Erosion.DrainArea", bufs.DrainArea) &&
        CreateAndSupplyBufferBytes(resources, *graph, Keys::RockLayer,
                                   std::as_bytes(std::span{ zeroUints }),
                                   k_GpuUav, ResourceDomain::GPUOnly, "Erosion.RockLayer", bufs.RockLayer) &&
        CreateReadbackBuffer(resources, static_cast<uint64_t>(cellCount) * sizeof(float), "Erosion.Readback", bufs.Readback);

    if (!uploaded)
    {
        std::cerr << "PlanetErosionPatch: buffer upload failed\n";
        graph.reset();
        DestroyBuffers(resources, bufs);
        return 1;
    }

    const auto readyDeadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);

    while (!graph->Ready() && std::chrono::steady_clock::now() < readyDeadline)
    {
        const ConsumerTimelineValue pending{ graph->Timeline(), graph->PendingValue() };
        resources.Tick(std::span{ &pending, 1u });
        (void)graph->Tick(std::chrono::duration<double>{ 1.0 / 60.0 });
        std::this_thread::yield();
    }

    if (!graph->Ready())
    {
        std::cerr << "PlanetErosionPatch: graph did not become ready\n";
        graph.reset();
        DestroyBuffers(resources, bufs);
        return 1;
    }

    const auto t0 = std::chrono::steady_clock::now();

    for (int32_t step = 0; step < options.Steps; ++step)
    {
        if (!TickStepGroup(*graph, resources))
        {
            graph.reset();
            DestroyBuffers(resources, bufs);
            return 1;
        }
    }

    // Readback final state (implicitly waits on the last submitted step via graph.LastSubmit()).
    std::vector<float> bedrockOut(static_cast<size_t>(cellCount), 0.0f);
    std::vector<float> sedimentOut(static_cast<size_t>(cellCount), 0.0f);
    std::vector<float> areaOut(static_cast<size_t>(cellCount), 0.0f);
    std::vector<float> wearOut(static_cast<size_t>(cellCount), 0.0f);
    std::vector<uint32_t> layerOut(static_cast<size_t>(cellCount), 0u);

    const bool readOk =
        ReadbackBytes(resources, *graph, bufs.BedrockH, bufs.Readback, std::as_writable_bytes(std::span{ bedrockOut })) &&
        ReadbackBytes(resources, *graph, bufs.SedimentH, bufs.Readback, std::as_writable_bytes(std::span{ sedimentOut })) &&
        ReadbackBytes(resources, *graph, bufs.DrainArea, bufs.Readback, std::as_writable_bytes(std::span{ areaOut })) &&
        ReadbackBytes(resources, *graph, bufs.WearH, bufs.Readback, std::as_writable_bytes(std::span{ wearOut })) &&
        ReadbackBytes(resources, *graph, bufs.RockLayer, bufs.Readback, std::as_writable_bytes(std::span{ layerOut }));

    const auto t1 = std::chrono::steady_clock::now();
    const double wallSec = std::chrono::duration<double>(t1 - t0).count();

    if (!readOk)
    {
        std::cerr << "PlanetErosionPatch: readback failed\n";
        DestroyBuffers(resources, bufs);
        return 1;
    }

    std::vector<float> heightOut(static_cast<size_t>(cellCount), 0.0f);
    double landSum = 0.0;
    double landMax = -1.0e30;
    double sedMax = 0.0;
    double wearMax = 0.0;
    int64_t landCount = 0;

    for (size_t i = 0u; i < static_cast<size_t>(cellCount); ++i)
    {
        const float h = bedrockOut[i] + sedimentOut[i];
        heightOut[i] = h;

        if (patch.OceanBase[i] <= k_LandSentinel * 0.5f)
        {
            landSum += static_cast<double>(h);
            landMax = std::max(landMax, static_cast<double>(h));
            sedMax = std::max(sedMax, static_cast<double>(sedimentOut[i]));
            wearMax = std::max(wearMax, static_cast<double>(wearOut[i]));
            ++landCount;
        }
    }

    std::error_code ec;
    std::filesystem::create_directories(options.OutputDir, ec);

    const bool wroteOk =
        WriteNpyFloat2D(options.OutputDir / "height_m.npy", patch.Height, patch.Width, heightOut) &&
        WriteNpyFloat2D(options.OutputDir / "bedrock_m.npy", patch.Height, patch.Width, bedrockOut) &&
        WriteNpyFloat2D(options.OutputDir / "sediment_m.npy", patch.Height, patch.Width, sedimentOut) &&
        WriteNpyFloat2D(options.OutputDir / "area_m2.npy", patch.Height, patch.Width, areaOut) &&
        WriteNpyFloat2D(options.OutputDir / "wear_m.npy", patch.Height, patch.Width, wearOut) &&
        WriteNpyUint2D(options.OutputDir / "rock_layer.npy", patch.Height, patch.Width, layerOut) &&
        WriteRunJson(options.OutputDir / "run.json", options, patch, wallSec);

    const double meanLand = (landCount > 0) ? (landSum / static_cast<double>(landCount)) : 0.0;
    std::cout << std::format(
        "PlanetErosionPatch: {}x{} {} steps ({:.2f} My, area={}) in {:.3f} s ({:.2f} ms/step) | "
        "land mean={:.1f} m max={:.1f} m | sed_max={:.1f} m wear_max={:.1f} m\n",
        patch.Width,
        patch.Height,
        options.Steps,
        static_cast<double>(options.Steps) * options.DtYr * 1.0e-6,
        (options.AreaSolver == AreaMode::Exact) ? "exact" : "jacobi",
        wallSec,
        (wallSec * 1000.0) / static_cast<double>(options.Steps),
        meanLand,
        landMax,
        sedMax,
        wearMax);

    graph.reset();
    DestroyBuffers(resources, bufs);
    return wroteOk ? 0 : 1;
}

namespace
{
    void PrintDiagnostics(const loom::CollectingSink& sink)
    {
        for (const loom::Diagnostic& diagnostic : sink.Diagnostics())
        {
            std::cerr << std::format("  {} {}: {} (pass '{}', resource '{}')\n",
                                     loom::ToString(diagnostic.Code),
                                     loom::ToString(diagnostic.Severity),
                                     loom::SummaryOf(diagnostic.Code),
                                     diagnostic.Pass.Name,
                                     diagnostic.Resource.Name);
        }
    }

    bool CreateAndSupplyBufferBytes(ResourceContext& resources,
                                    loom::Graph& graph,
                                    loom::ResourceKey<loom::Buffer> key,
                                    std::span<const std::byte> initial_bytes,
                                    BufferUsageBits usage,
                                    ResourceDomain domain,
                                    std::string_view name,
                                    GraphicsResource& out_handle)
    {
        const RhiBufferResourceData init{ initial_bytes, 0u };
        BufferCreateInfo info{};
        info.Domain = domain;
        info.Usage = usage;
        info.Size = initial_bytes.size();
        info.Name = name;

        rhi::ResourceFuture<GraphicsResource> reply = resources.CreateBuffer(info, std::span{ &init, 1u });

        if (resources.Wait(reply, planet::erosion::k_TimeoutNs) != rhi::FutureState::Complete)
        {
            return false;
        }

        out_handle = reply.Get();
        graph.Supply(key, std::move(reply));
        return true;
    }

    bool CreateReadbackBuffer(ResourceContext& resources,
                              uint64_t byte_size,
                              std::string_view name,
                              GraphicsResource& out_handle)
    {
        BufferCreateInfo info{};
        info.Domain = ResourceDomain::GPUToCPU;
        info.Usage = BufferUsageBits::TransferDestination;
        info.Size = byte_size;
        info.Name = name;

        rhi::ResourceFuture<GraphicsResource> reply = resources.CreateBuffer(info, {});

        if (resources.Wait(reply, planet::erosion::k_TimeoutNs) != rhi::FutureState::Complete)
        {
            return false;
        }

        out_handle = reply.Get();
        return true;
    }

    bool TickStepGroup(loom::Graph& graph, ResourceContext& resources)
    {
        const std::optional<std::span<const int32_t>> triggerSet = graph.Compiled().TriggerSetOf(planet::erosion::Keys::StepGroup.ToRef());
        const int32_t expectedRan = triggerSet.has_value() ? static_cast<int32_t>(triggerSet->size()) : 0;

        if (!graph.Trigger(planet::erosion::Keys::StepGroup))
        {
            std::cerr << "PlanetErosionPatch: Trigger(StepGroup) failed\n";
            return false;
        }

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(planet::erosion::k_TimeoutNs);

        while (std::chrono::steady_clock::now() < deadline)
        {
            const ConsumerTimelineValue pending{ graph.Timeline(), graph.PendingValue() };
            resources.Tick(std::span{ &pending, 1u });

            const loom::TickResult result = graph.Tick(std::chrono::duration<double>{ 1.0 / 60.0 });

            switch (result.Status)
            {
            case loom::TickStatus::Submitted:
                if (result.Ran != expectedRan)
                {
                    std::cerr << std::format("PlanetErosionPatch: expected {} passes, ran {}\n{}\n",
                                             expectedRan,
                                             result.Ran,
                                             graph.ExplainLastTick());
                    return false;
                }

                return true;
            case loom::TickStatus::NoFrameSlot:
                if (!graph.WaitForFrameSlot(std::chrono::nanoseconds(planet::erosion::k_TimeoutNs)))
                {
                    std::cerr << "PlanetErosionPatch: frame slot timeout\n";
                    return false;
                }

                break;
            case loom::TickStatus::NothingToRun:
                std::this_thread::yield();
                break;
            case loom::TickStatus::Invalid:
                [[fallthrough]];
            case loom::TickStatus::TargetNotReady:
                [[fallthrough]];
            case loom::TickStatus::Failed:
                std::cerr << "PlanetErosionPatch: Tick failed\n";
                return false;
            }
        }

        std::cerr << "PlanetErosionPatch: Tick timed out\n";
        return false;
    }

    bool ReadbackBytes(ResourceContext& resources,
                       const loom::Graph& graph,
                       GraphicsResource src,
                       GraphicsResource staging,
                       std::span<std::byte> dst)
    {
        const rhi::GpuWait last = graph.LastSubmit();
        const rhi::TransferWait afterGraph{ last.Semaphore, last.Value };
        rhi::OperationFuture copyReply = resources.CopyBufferContents(src, staging, std::span{ &afterGraph, 1u });
        rhi::ResourceFuture<void*> mapReply = resources.MapBuffer(staging, dst.size_bytes(), 0u);

        if (resources.Wait(copyReply, planet::erosion::k_TimeoutNs) != rhi::FutureState::Complete ||
            resources.Wait(mapReply, planet::erosion::k_TimeoutNs) != rhi::FutureState::Complete)
        {
            return false;
        }

        std::memcpy(dst.data(), mapReply.Get(), dst.size_bytes());
        rhi::OperationFuture unmapReply = resources.UnmapBuffer(staging, dst.size_bytes(), 0u);
        return resources.Wait(unmapReply, planet::erosion::k_TimeoutNs) == rhi::FutureState::Complete;
    }

    void DestroyBuffers(ResourceContext& resources, const SimBuffers& bufs)
    {
        const GraphicsResource handles[]
        {
            bufs.Uniforms,
            bufs.StrataModel,
            bufs.UpliftRate,
            bufs.KMult,
            bufs.Precip,
            bufs.OceanBase,
            bufs.EdgeInflow,
            bufs.BedrockH,
            bufs.SedimentH,
            bufs.IceH,
            bufs.WearH,
            bufs.SedProvenance,
            bufs.TransportDist,
            bufs.WaterH,
            bufs.DrainArea,
            bufs.RockLayer,
            bufs.Readback,
        };

        for (const GraphicsResource h : handles)
        {
            if (h)
            {
                rhi::OperationFuture reply = resources.DestroyResource(h);
                (void)resources.Wait(reply, planet::erosion::k_TimeoutNs);
            }
        }
    }
}
