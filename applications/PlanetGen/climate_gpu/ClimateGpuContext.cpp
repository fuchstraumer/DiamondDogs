#include "ClimateGpuContext.hpp"
#include "ClimateGpuGraph.hpp"
#include "ClimateGpuMoisture.hpp"
#include "ClimateGpuOps.hpp"
#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "Device.hpp"
#include "DeviceConfig.hpp"
#include "DeviceFilter.hpp"
#include "DeviceRequirements.hpp"
#include "GpuBicgStabRunner.hpp"
#include "GraphBuilder.hpp"
#include "HeadlessBoot.hpp"
#include "LoadedBundle.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomGraph.hpp"
#include "ResourceContext.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiFlags.hpp"
#include "RhiResult.hpp"
#include "RhiSystem.hpp"
#include "RhiTypes.hpp"
#include "ShaderBundle.hpp"
#include "SpineNeeds.hpp"
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <iostream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace planet::climate::gpu
{
namespace
{
    constexpr uint64_t k_TimeoutNs = 30'000'000'000ull;
    constexpr int32_t k_FrameSlots = 1;

    bool WaitAndDestroy(ResourceContext& resources, GraphicsResource& handle) noexcept;
    bool CreateHostUavBuffer(ResourceContext& resources,
                             loom::Graph& graph,
                             loom::ResourceKey<loom::Buffer> key,
                             uint64_t byte_size,
                             std::string_view name,
                             bool transfer_source,
                             GraphicsResource& out_handle);
    bool CreateHostUniformBuffer(ResourceContext& resources,
                                 loom::Graph& graph,
                                 loom::ResourceKey<loom::Buffer> key,
                                 const ClimateGpuUniforms& initial,
                                 std::string_view name,
                                 GraphicsResource& out_handle);
    bool CreateReadbackBuffer(ResourceContext& resources,
                              uint64_t byte_size,
                              std::string_view name,
                              GraphicsResource& out_handle);
    void PrintDiagnostics(const loom::CollectingSink& sink);
}

ClimateGpuContext::ClimateGpuContext() noexcept = default;

ClimateGpuContext::~ClimateGpuContext()
{
    Shutdown();
}

bool ClimateGpuContext::Initialize(const ClimateGpuContextConfig& config)
{
    Shutdown();

    bootstrap::DeviceConfig deviceConfig{};
    deviceConfig.Validation = (config.Validation == ClimateGpuValidation::Full)
        ? rhi::ValidationLayers::Full
        : rhi::ValidationLayers::None;

    constexpr bootstrap::BundleRequest k_Bundles[]
    {
        bootstrap::BundleRequest
        {
            .FileName = "ShaderLibrary.ldmanifest",
            .BuildTreePath = PLANET_CLIMATE_MANIFEST,
            .Profile = rhi::k_SpirvProfileName,
        },
    };

    const std::span<const bootstrap::Need> spineNeeds = bootstrap::ShaderObjectNeeds();

    boot = std::make_unique<HeadlessBoot>();

    if (!StartHeadlessBoot(*boot, config.CommandLineArgs, k_Bundles, spineNeeds, deviceConfig))
    {
        std::cerr << "PlanetClimate GPU: StartHeadlessBoot failed\n";
        return false;
    }

    const ClimateGpuGraphConfig graphCfg = MakeClimateGpuGraphConfig(config.Order,
                                                                     config.PreSweeps,
                                                                     config.PostSweeps,
                                                                     config.CycleKind,
                                                                     config.WCycleStartLevel,
                                                                     true,
                                                                     true);

    loom::GraphBuilder builder{ "ClimateSphere", "planet_climate_shaders" };
    BuildClimateSolverGraph(builder, graphCfg, layout);

    loom::CollectingSink sink{};
    const rhi::Device& device = *boot->Device.Rhi().GetDevice();
    const bootstrap::DeviceFilter filter = boot->Device.Filter();
    const loom::CompileInputs compileInputs
    {
        .Bundle = boot->Content.Bundles().front().Bundle,
        .Supports = filter.Supports,
        .SupportsUser = filter.User,
        .ShaderLimits = loom::ShaderLimitsOf(device),
        .Limits = loom::LayoutLimitsOf(device),
    };

    std::optional<loom::CompiledGraph> compiled = loom::Compile(builder, compileInputs, sink);

    if (!compiled.has_value())
    {
        std::cerr << "PlanetClimate GPU: loom::Compile failed\n";
        PrintDiagnostics(sink);
        return false;
    }

    ResourceContext& resources = boot->Gpu.Resources();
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
        .Debug = loom::LoomDebugModes
        {
            .FullBarriers = false,
            .HostFence = false,
            .Poison = false,
            .PoisonImports = false,
            .PoisonWord = loom::k_DebugPoisonWord,
        },
    };

    loom::RealizeResult realized = loom::Graph::Realize(std::move(*compiled), realizeInputs);

    if (!realized.has_value())
    {
        std::cerr << "PlanetClimate GPU: loom::Graph::Realize failed\n";
        PrintDiagnostics(sink);
        return false;
    }

    graph = std::move(*realized);

    if (!createBuffers())
    {
        PrintDiagnostics(sink);
        Shutdown();
        return false;
    }

    const auto readyDeadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);

    while (!graph->Ready() && std::chrono::steady_clock::now() < readyDeadline)
    {
        std::this_thread::yield();
    }

    if (!graph->Ready())
    {
        std::cerr << "PlanetClimate GPU: graph did not become ready\n";
        Shutdown();
        return false;
    }

    initialized = true;
    return true;
}

void ClimateGpuContext::Shutdown() noexcept
{
    if (boot != nullptr)
    {
        ResourceContext& resources = boot->Gpu.Resources();

        if (graph != nullptr)
        {
            const rhi::GpuWait finalWait = graph->LastSubmit();

            if (finalWait.Semaphore.Get() != 0u)
            {
                const ConsumerTimelineValue pending{ graph->Timeline(), graph->PendingValue() };
                resources.Tick(std::span{ &pending, 1u });
                [[maybe_unused]] const bool waited =
                    graph->WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs));
            }

            graph.reset();
        }

        destroyBuffers();
    }
    else
    {
        graph.reset();
    }

    boot.reset();
    initialized = false;
}

bool ClimateGpuContext::IsReady() const noexcept
{
    return initialized && graph != nullptr;
}

const ClimateGpuGraphLayout& ClimateGpuContext::Layout() const noexcept
{
    return layout;
}

const ClimateScalarGpuBuffers& ClimateGpuContext::ScalarBuffers() const noexcept
{
    return scalarBuffers;
}

const ClimateBlock2GpuBuffers& ClimateGpuContext::Block2Buffers() const noexcept
{
    return block2Buffers;
}

const ClimateMoistureGpuBuffers& ClimateGpuContext::MoistureBuffers() const noexcept
{
    return moistureBuffers;
}

loom::Graph& ClimateGpuContext::Graph() noexcept
{
    return *graph;
}

ResourceContext& ClimateGpuContext::Resources() noexcept
{
    return boot->Gpu.Resources();
}

bool ClimateGpuContext::UploadBytes(GraphicsResource dst, std::span<const std::byte> src)
{
    ResourceContext& resources = boot->Gpu.Resources();
    rhi::ResourceFuture<void*> mapReply = resources.MapBuffer(dst, src.size_bytes(), 0u);

    if (resources.Wait(mapReply, k_TimeoutNs) != rhi::FutureState::Complete)
    {
        std::cerr << "PlanetClimate GPU: host buffer map failed\n";
        return false;
    }

    std::memcpy(mapReply.Get(), src.data(), src.size_bytes());
    rhi::OperationFuture unmapReply = resources.UnmapBuffer(dst, src.size_bytes(), 0u);
    return resources.Wait(unmapReply, k_TimeoutNs) == rhi::FutureState::Complete;
}

bool ClimateGpuContext::UploadFloats(GraphicsResource dst, std::span<const float> src)
{
    return UploadBytes(dst, std::as_bytes(src));
}

bool ClimateGpuContext::UploadUints(GraphicsResource dst, std::span<const uint32_t> src)
{
    return UploadBytes(dst, std::as_bytes(src));
}

bool ClimateGpuContext::UploadUniform(GraphicsResource dst, const ClimateGpuUniforms& uniform)
{
    const std::span<const std::byte> bytes{ reinterpret_cast<const std::byte*>(&uniform), sizeof(uniform) };
    return UploadBytes(dst, bytes);
}

bool ClimateGpuContext::ReadbackFloats(GraphicsResource src,
                                       GraphicsResource staging,
                                       std::span<float> dst)
{
    ResourceContext& resources = boot->Gpu.Resources();
    const rhi::GpuWait last = graph->LastSubmit();
    const rhi::TransferWait afterGraph{ last.Semaphore, last.Value };
    rhi::OperationFuture copyReply = resources.CopyBufferContents(src, staging, std::span{ &afterGraph, 1u });
    rhi::ResourceFuture<void*> mapReply = resources.MapBuffer(staging, dst.size_bytes(), 0u);

    if (resources.Wait(copyReply, k_TimeoutNs) != rhi::FutureState::Complete ||
        resources.Wait(mapReply, k_TimeoutNs) != rhi::FutureState::Complete)
    {
        std::cerr << "PlanetClimate GPU: readback copy or map failed\n";
        return false;
    }

    std::memcpy(dst.data(), mapReply.Get(), dst.size_bytes());
    rhi::OperationFuture unmapReply = resources.UnmapBuffer(staging, dst.size_bytes(), 0u);
    return resources.Wait(unmapReply, k_TimeoutNs) == rhi::FutureState::Complete;
}

bool ClimateGpuContext::TickGroup(loom::PassGroupKey group)
{
    return planet::solver::TickLoomPassGroup(*graph, boot->Gpu.Resources(), group, k_TimeoutNs);
}

bool ClimateGpuContext::WaitForGpu()
{
    if (graph == nullptr || boot == nullptr)
    {
        return true;
    }

    const rhi::GpuWait finalWait = graph->LastSubmit();

    if (finalWait.Semaphore.Get() == 0u)
    {
        return true;
    }

    ResourceContext& resources = boot->Gpu.Resources();
    const ConsumerTimelineValue pending{ graph->Timeline(), graph->PendingValue() };
    resources.Tick(std::span{ &pending, 1u });
    return graph->WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs));
}

bool ClimateGpuContext::createBuffers()
{
    ResourceContext& resources = boot->Gpu.Resources();
    const ClimateGpuGraphConfig& cfg = layout.Config;
    const uint64_t fineCells = static_cast<uint64_t>(cfg.LevelCells[0]);
    const uint64_t fineF1Bytes = fineCells * sizeof(float);
    const uint64_t fineF2Bytes = fineF1Bytes * 2u;
    const uint64_t fineF4Bytes = fineF1Bytes * 4u;
    const uint64_t fineU1Bytes = fineCells * sizeof(uint32_t);
    const uint64_t fineU4Bytes = fineU1Bytes * 4u;
    const uint64_t scalarBytes = static_cast<uint64_t>(planet::solver::k_BicgScalarCount) * sizeof(float);

    scalarBuffers.Uniforms.resize(static_cast<size_t>(cfg.LevelCount));

    for (int32_t level = 0; level < cfg.LevelCount; ++level)
    {
        const ClimateGpuUniforms init = MakeClimateLevelUniforms(cfg, level, 8, 0u, 1.0f, 0.8f);
        const std::string name = std::format("Climate.S.L{}.Uniforms", level);

        if (!CreateHostUniformBuffer(resources,
                                     *graph,
                                     layout.ScalarLevels[static_cast<size_t>(level)].SolverUniforms,
                                     init,
                                     name,
                                     scalarBuffers.Uniforms[static_cast<size_t>(level)]))
        {
            return false;
        }
    }

    const ClimateScalarLevelKeys& s0 = layout.ScalarLevels[0];

    if (!CreateHostUavBuffer(resources, *graph, s0.Diag, fineF1Bytes, "Climate.S.Diag", false, scalarBuffers.Diag)
        || !CreateHostUavBuffer(resources, *graph, s0.Nbr03, fineU4Bytes, "Climate.S.Nbr03", false, scalarBuffers.Nbr03)
        || !CreateHostUavBuffer(resources, *graph, s0.Nbr47, fineU4Bytes, "Climate.S.Nbr47", false, scalarBuffers.Nbr47)
        || !CreateHostUavBuffer(resources, *graph, s0.Off03, fineF4Bytes, "Climate.S.Off03", false, scalarBuffers.Off03)
        || !CreateHostUavBuffer(resources, *graph, s0.Off47, fineF4Bytes, "Climate.S.Off47", false, scalarBuffers.Off47)
        || !CreateHostUavBuffer(resources, *graph, s0.ActiveMask, fineU1Bytes, "Climate.S.ActiveMask", false, scalarBuffers.ActiveMask)
        || !CreateHostUavBuffer(resources, *graph, ClimateScalarOuterXKey, fineF2Bytes, "Climate.S.OuterX", true, scalarBuffers.OuterX)
        || !CreateHostUavBuffer(resources, *graph, ClimateScalarOuterBKey, fineF1Bytes, "Climate.S.OuterB", false, scalarBuffers.OuterB)
        || !CreateHostUavBuffer(resources, *graph, ClimateScalarBicgScalarsKey, scalarBytes, "Climate.S.BicgScalars", true, scalarBuffers.BicgScalars)
        || !CreateReadbackBuffer(resources, fineF2Bytes, "Climate.S.OuterX.Readback", scalarBuffers.OuterXReadback)
        || !CreateReadbackBuffer(resources, scalarBytes, "Climate.S.Scalars.Readback", scalarBuffers.ScalarsReadback))
    {
        return false;
    }

    block2Buffers.Uniforms.resize(static_cast<size_t>(cfg.LevelCount));

    for (int32_t level = 0; level < cfg.LevelCount; ++level)
    {
        const ClimateGpuUniforms init = MakeClimateLevelUniforms(cfg, level, 8, 0u, 0.5f, 0.8f);
        const std::string name = std::format("Climate.B.L{}.Uniforms", level);

        if (!CreateHostUniformBuffer(resources,
                                     *graph,
                                     layout.Block2Levels[static_cast<size_t>(level)].SolverUniforms,
                                     init,
                                     name,
                                     block2Buffers.Uniforms[static_cast<size_t>(level)]))
        {
            return false;
        }
    }

    const ClimateBlock2LevelKeys& b0 = layout.Block2Levels[0];
    const bool block2Ok = CreateHostUavBuffer(resources, *graph, b0.Diag, fineF4Bytes, "Climate.B.Diag", false, block2Buffers.Diag)
        && CreateHostUavBuffer(resources, *graph, b0.Nbr03, fineU4Bytes, "Climate.B.Nbr03", false, block2Buffers.Nbr03)
        && CreateHostUavBuffer(resources, *graph, b0.Nbr47, fineU4Bytes, "Climate.B.Nbr47", false, block2Buffers.Nbr47)
        && CreateHostUavBuffer(resources, *graph, b0.Off00_03, fineF4Bytes, "Climate.B.Off00_03", false, block2Buffers.Off00_03)
        && CreateHostUavBuffer(resources, *graph, b0.Off00_47, fineF4Bytes, "Climate.B.Off00_47", false, block2Buffers.Off00_47)
        && CreateHostUavBuffer(resources, *graph, b0.Off11_03, fineF4Bytes, "Climate.B.Off11_03", false, block2Buffers.Off11_03)
        && CreateHostUavBuffer(resources, *graph, b0.Off11_47, fineF4Bytes, "Climate.B.Off11_47", false, block2Buffers.Off11_47)
        && CreateHostUavBuffer(resources, *graph, ClimateBlock2OuterXKey, fineF4Bytes, "Climate.B.OuterX", true, block2Buffers.OuterX)
        && CreateHostUavBuffer(resources, *graph, ClimateBlock2OuterBKey, fineF2Bytes, "Climate.B.OuterB", false, block2Buffers.OuterB)
        && CreateHostUavBuffer(resources, *graph, ClimateBlock2BicgScalarsKey, scalarBytes, "Climate.B.BicgScalars", true, block2Buffers.BicgScalars)
        && CreateReadbackBuffer(resources, fineF4Bytes, "Climate.B.OuterX.Readback", block2Buffers.OuterXReadback)
        && CreateReadbackBuffer(resources, scalarBytes, "Climate.B.Scalars.Readback", block2Buffers.ScalarsReadback);

    if (!block2Ok)
    {
        return false;
    }

    const uint64_t monthlyF1Bytes = fineF1Bytes * static_cast<uint64_t>(k_LfpmMonthCount);
    const uint64_t statsBytes = static_cast<uint64_t>(k_LfpmGlobalStatsCount) * sizeof(float);
    const LfpmGpuUniforms zeroLfpmUniforms{};
    const std::span<const std::byte> lfpmUniformBytes
    {
        reinterpret_cast<const std::byte*>(&zeroLfpmUniforms),
        sizeof(zeroLfpmUniforms),
    };
    const RhiBufferResourceData lfpmInit{ lfpmUniformBytes, 0u };
    BufferCreateInfo lfpmUboInfo{};
    lfpmUboInfo.Domain = ResourceDomain::CPUToGPU;
    lfpmUboInfo.Usage = BufferUsageBits::ComputeShaderUBO;
    lfpmUboInfo.Size = sizeof(LfpmGpuUniforms);
    lfpmUboInfo.Name = "Climate.Moisture.LfpmUniforms";
    rhi::ResourceFuture<GraphicsResource> lfpmUboReply =
        resources.CreateBuffer(lfpmUboInfo, std::span{ &lfpmInit, 1u });

    if (resources.Wait(lfpmUboReply, k_TimeoutNs) != rhi::FutureState::Complete)
    {
        return false;
    }

    moistureBuffers.Uniforms = lfpmUboReply.Get();
    graph->Supply(LfpmUniformsKey, std::move(lfpmUboReply));

    return CreateHostUavBuffer(resources, *graph, LfpmDirSinLatKey, fineF4Bytes, "Climate.Moisture.DirSinLat", false, moistureBuffers.DirSinLat)
        && CreateHostUavBuffer(resources, *graph, LfpmEastElevKey, fineF4Bytes, "Climate.Moisture.EastElev", false, moistureBuffers.EastElev)
        && CreateHostUavBuffer(resources, *graph, LfpmNorthMaskKey, fineF4Bytes, "Climate.Moisture.NorthMask", false, moistureBuffers.NorthMask)
        && CreateHostUavBuffer(resources, *graph, LfpmEdgeNbrKey, fineU4Bytes, "Climate.Moisture.EdgeNbr", false, moistureBuffers.EdgeNbr)
        && CreateHostUavBuffer(resources, *graph, LfpmEdgeLenMKey, fineF4Bytes, "Climate.Moisture.EdgeLenM", false, moistureBuffers.EdgeLenM)
        && CreateHostUavBuffer(resources, *graph, LfpmEdgeDistMKey, fineF4Bytes, "Climate.Moisture.EdgeDistM", false, moistureBuffers.EdgeDistM)
        && CreateHostUavBuffer(resources, *graph, LfpmLapNbr03Key, fineU4Bytes, "Climate.Moisture.LapNbr03", false, moistureBuffers.LapNbr03)
        && CreateHostUavBuffer(resources, *graph, LfpmLapNbr47Key, fineU4Bytes, "Climate.Moisture.LapNbr47", false, moistureBuffers.LapNbr47)
        && CreateHostUavBuffer(resources, *graph, LfpmLapGeom03Key, fineF4Bytes, "Climate.Moisture.LapGeom03", false, moistureBuffers.LapGeom03)
        && CreateHostUavBuffer(resources, *graph, LfpmLapGeom47Key, fineF4Bytes, "Climate.Moisture.LapGeom47", false, moistureBuffers.LapGeom47)
        && CreateHostUavBuffer(resources, *graph, MonthlyTempCKey, monthlyF1Bytes, "Climate.Thermal.MonthlyTempC", false, moistureBuffers.MonthlyTempC)
        && CreateHostUavBuffer(resources, *graph, MonthlyWindEastKey, monthlyF1Bytes, "Climate.Winds.MonthlyWindEast", false, moistureBuffers.MonthlyWindEast)
        && CreateHostUavBuffer(resources, *graph, MonthlyWindNorthKey, monthlyF1Bytes, "Climate.Winds.MonthlyWindNorth", false, moistureBuffers.MonthlyWindNorth)
        && CreateHostUavBuffer(resources, *graph, MonthlyPrecipMSKey, monthlyF1Bytes, "Climate.Moisture.MonthlyPrecipMS", true, moistureBuffers.MonthlyPrecipMS)
        && CreateHostUavBuffer(resources, *graph, MonthlyPrecipMYrKey, monthlyF1Bytes, "Climate.Moisture.MonthlyPrecipMYr", true, moistureBuffers.MonthlyPrecipMYr)
        && CreateHostUavBuffer(resources, *graph, MonthlyEvapMSKey, monthlyF1Bytes, "Climate.Moisture.MonthlyEvapMS", true, moistureBuffers.MonthlyEvapMS)
        && CreateHostUavBuffer(resources, *graph, MonthlyVapourFluxKey, monthlyF1Bytes, "Climate.Moisture.MonthlyVapourFlux", true, moistureBuffers.MonthlyVapourFlux)
        && CreateHostUavBuffer(resources, *graph, MonthlyCloudFluxKey, monthlyF1Bytes, "Climate.Moisture.MonthlyCloudFlux", true, moistureBuffers.MonthlyCloudFlux)
        && CreateHostUavBuffer(resources, *graph, PrecipAnnualMYrKey, fineF1Bytes, "Climate.Moisture.PrecipAnnualMYr", true, moistureBuffers.PrecipAnnualMYr)
        && CreateHostUavBuffer(resources, *graph, EvapAnnualMYrKey, fineF1Bytes, "Climate.Moisture.EvapAnnualMYr", true, moistureBuffers.EvapAnnualMYr)
        && CreateHostUavBuffer(resources, *graph, PetAnnualMYrKey, fineF1Bytes, "Climate.Moisture.PetAnnualMYr", true, moistureBuffers.PetAnnualMYr)
        && CreateHostUavBuffer(resources, *graph, FloodRainShareKey, fineF1Bytes, "Climate.Moisture.FloodRainShare", true, moistureBuffers.FloodRainShare)
        && CreateHostUavBuffer(resources, *graph, SeasonalityIndexKey, fineF1Bytes, "Climate.Moisture.SeasonalityIndex", true, moistureBuffers.SeasonalityIndex)
        && CreateHostUavBuffer(resources, *graph, AridityIndexKey, fineF1Bytes, "Climate.Moisture.AridityIndex", true, moistureBuffers.AridityIndex)
        && CreateHostUavBuffer(resources, *graph, LfpmGlobalStatsKey, statsBytes, "Climate.Moisture.GlobalStats", true, moistureBuffers.GlobalStats)
        && CreateReadbackBuffer(resources, monthlyF1Bytes, "Climate.Moisture.Monthly.Readback", moistureBuffers.MonthlyReadback)
        && CreateReadbackBuffer(resources, fineF1Bytes, "Climate.Moisture.Annual.Readback", moistureBuffers.AnnualReadback)
        && CreateReadbackBuffer(resources, statsBytes, "Climate.Moisture.Stats.Readback", moistureBuffers.StatsReadback);
}

void ClimateGpuContext::destroyBuffers() noexcept
{
    ResourceContext& resources = boot->Gpu.Resources();

    for (GraphicsResource& h : scalarBuffers.Uniforms)
    {
        (void)WaitAndDestroy(resources, h);
    }

    (void)WaitAndDestroy(resources, scalarBuffers.Diag);
    (void)WaitAndDestroy(resources, scalarBuffers.Nbr03);
    (void)WaitAndDestroy(resources, scalarBuffers.Nbr47);
    (void)WaitAndDestroy(resources, scalarBuffers.Off03);
    (void)WaitAndDestroy(resources, scalarBuffers.Off47);
    (void)WaitAndDestroy(resources, scalarBuffers.ActiveMask);
    (void)WaitAndDestroy(resources, scalarBuffers.OuterX);
    (void)WaitAndDestroy(resources, scalarBuffers.OuterB);
    (void)WaitAndDestroy(resources, scalarBuffers.BicgScalars);
    (void)WaitAndDestroy(resources, scalarBuffers.OuterXReadback);
    (void)WaitAndDestroy(resources, scalarBuffers.ScalarsReadback);

    for (GraphicsResource& h : block2Buffers.Uniforms)
    {
        (void)WaitAndDestroy(resources, h);
    }

    (void)WaitAndDestroy(resources, block2Buffers.Diag);
    (void)WaitAndDestroy(resources, block2Buffers.Nbr03);
    (void)WaitAndDestroy(resources, block2Buffers.Nbr47);
    (void)WaitAndDestroy(resources, block2Buffers.Off00_03);
    (void)WaitAndDestroy(resources, block2Buffers.Off00_47);
    (void)WaitAndDestroy(resources, block2Buffers.Off11_03);
    (void)WaitAndDestroy(resources, block2Buffers.Off11_47);
    (void)WaitAndDestroy(resources, block2Buffers.OuterX);
    (void)WaitAndDestroy(resources, block2Buffers.OuterB);
    (void)WaitAndDestroy(resources, block2Buffers.BicgScalars);
    (void)WaitAndDestroy(resources, block2Buffers.OuterXReadback);
    (void)WaitAndDestroy(resources, block2Buffers.ScalarsReadback);

    (void)WaitAndDestroy(resources, moistureBuffers.Uniforms);
    (void)WaitAndDestroy(resources, moistureBuffers.DirSinLat);
    (void)WaitAndDestroy(resources, moistureBuffers.EastElev);
    (void)WaitAndDestroy(resources, moistureBuffers.NorthMask);
    (void)WaitAndDestroy(resources, moistureBuffers.EdgeNbr);
    (void)WaitAndDestroy(resources, moistureBuffers.EdgeLenM);
    (void)WaitAndDestroy(resources, moistureBuffers.EdgeDistM);
    (void)WaitAndDestroy(resources, moistureBuffers.LapNbr03);
    (void)WaitAndDestroy(resources, moistureBuffers.LapNbr47);
    (void)WaitAndDestroy(resources, moistureBuffers.LapGeom03);
    (void)WaitAndDestroy(resources, moistureBuffers.LapGeom47);
    (void)WaitAndDestroy(resources, moistureBuffers.MonthlyTempC);
    (void)WaitAndDestroy(resources, moistureBuffers.MonthlyWindEast);
    (void)WaitAndDestroy(resources, moistureBuffers.MonthlyWindNorth);
    (void)WaitAndDestroy(resources, moistureBuffers.MonthlyPrecipMS);
    (void)WaitAndDestroy(resources, moistureBuffers.MonthlyPrecipMYr);
    (void)WaitAndDestroy(resources, moistureBuffers.MonthlyEvapMS);
    (void)WaitAndDestroy(resources, moistureBuffers.MonthlyVapourFlux);
    (void)WaitAndDestroy(resources, moistureBuffers.MonthlyCloudFlux);
    (void)WaitAndDestroy(resources, moistureBuffers.PrecipAnnualMYr);
    (void)WaitAndDestroy(resources, moistureBuffers.EvapAnnualMYr);
    (void)WaitAndDestroy(resources, moistureBuffers.PetAnnualMYr);
    (void)WaitAndDestroy(resources, moistureBuffers.FloodRainShare);
    (void)WaitAndDestroy(resources, moistureBuffers.SeasonalityIndex);
    (void)WaitAndDestroy(resources, moistureBuffers.AridityIndex);
    (void)WaitAndDestroy(resources, moistureBuffers.GlobalStats);
    (void)WaitAndDestroy(resources, moistureBuffers.MonthlyReadback);
    (void)WaitAndDestroy(resources, moistureBuffers.AnnualReadback);
    (void)WaitAndDestroy(resources, moistureBuffers.StatsReadback);
}

namespace
{
    bool WaitAndDestroy(ResourceContext& resources, GraphicsResource& handle) noexcept
    {
        if (!handle)
        {
            return true;
        }

        const GraphicsResource toDestroy = handle;
        handle = GraphicsResource{};
        rhi::OperationFuture reply = resources.DestroyResource(toDestroy);
        return resources.Wait(reply, k_TimeoutNs) == rhi::FutureState::Complete;
    }

    bool CreateHostUavBuffer(ResourceContext& resources,
                             loom::Graph& graph,
                             loom::ResourceKey<loom::Buffer> key,
                             uint64_t byte_size,
                             std::string_view name,
                             bool transfer_source,
                             GraphicsResource& out_handle)
    {
        std::vector<std::byte> zeros(static_cast<size_t>(byte_size), std::byte{ 0 });
        const RhiBufferResourceData init{ zeros, 0u };
        BufferCreateInfo info{};
        info.Domain = ResourceDomain::CPUToGPU;
        info.Usage = transfer_source
            ? (BufferUsageBits::ComputeShaderUAV | BufferUsageBits::TransferSource)
            : BufferUsageBits::ComputeShaderUAV;
        info.Size = byte_size;
        info.Name = name;

        rhi::ResourceFuture<GraphicsResource> reply = resources.CreateBuffer(info, std::span{ &init, 1u });

        if (resources.Wait(reply, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            std::cerr << std::format("PlanetClimate GPU: CreateBuffer('{}') failed\n", name);
            return false;
        }

        out_handle = reply.Get();
        graph.Supply(key, std::move(reply));
        return true;
    }

    bool CreateHostUniformBuffer(ResourceContext& resources,
                                 loom::Graph& graph,
                                 loom::ResourceKey<loom::Buffer> key,
                                 const ClimateGpuUniforms& initial,
                                 std::string_view name,
                                 GraphicsResource& out_handle)
    {
        const std::span<const std::byte> bytes{ reinterpret_cast<const std::byte*>(&initial), sizeof(initial) };
        const RhiBufferResourceData init{ bytes, 0u };
        BufferCreateInfo info{};
        info.Domain = ResourceDomain::CPUToGPU;
        info.Usage = BufferUsageBits::ComputeShaderUBO;
        info.Size = sizeof(initial);
        info.Name = name;

        rhi::ResourceFuture<GraphicsResource> reply = resources.CreateBuffer(info, std::span{ &init, 1u });

        if (resources.Wait(reply, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            std::cerr << std::format("PlanetClimate GPU: CreateUniformBuffer('{}') failed\n", name);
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

        if (resources.Wait(reply, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            std::cerr << std::format("PlanetClimate GPU: CreateReadbackBuffer('{}') failed\n", name);
            return false;
        }

        out_handle = reply.Get();
        return true;
    }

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
}
}
