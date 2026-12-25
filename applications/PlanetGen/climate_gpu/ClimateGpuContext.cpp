#include "ClimateGpuContext.hpp"
#include "ClimateGpuEnergyWinds.hpp"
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
    constexpr int32_t k_FrameSlots = 4;

    bool WaitAndDestroy(ResourceContext& resources, GraphicsResource& handle) noexcept;
    bool CreateHostUavBuffer(ResourceContext& resources,
                             loom::Graph& graph,
                             loom::ResourceKey<loom::Buffer> key,
                             uint64_t byte_size,
                             std::string_view name,
                             bool transfer_source,
                             GraphicsResource& out_handle);
    bool CreateGpuUavBuffer(ResourceContext& resources,
                            loom::Graph& graph,
                            loom::ResourceKey<loom::Buffer> key,
                            uint64_t byte_size,
                            std::string_view name,
                            GraphicsResource& out_handle);
    bool CreateHostRawUniformBuffer(ResourceContext& resources,
                                    loom::Graph& graph,
                                    loom::ResourceKey<loom::Buffer> key,
                                    std::span<const std::byte> initial,
                                    std::string_view name,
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
                boot->Device.Rhi().GetDevice()->WaitDeviceIdle();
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

const ClimateEnergyWindsGpuBuffers& ClimateGpuContext::EnergyWindsBuffers() const noexcept
{
    return ewBuffers;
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

bool ClimateGpuContext::UploadInts(GraphicsResource dst, std::span<const int32_t> src)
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
    boot->Device.Rhi().GetDevice()->WaitDeviceIdle();
    return true;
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
    // L0 solver kernels compute canonical HEALPix neighbors in ALU; keep 16-byte placeholders to satisfy bindings.
    const uint64_t dummyU4Bytes = static_cast<uint64_t>(sizeof(uint32_t) * 4u);

    if (!CreateHostUavBuffer(resources, *graph, s0.Diag, fineF1Bytes, "Climate.S.Diag", false, scalarBuffers.Diag)
        || !CreateHostUavBuffer(resources, *graph, s0.Nbr03, dummyU4Bytes, "Climate.S.Nbr03", false, scalarBuffers.Nbr03)
        || !CreateHostUavBuffer(resources, *graph, s0.Nbr47, dummyU4Bytes, "Climate.S.Nbr47", false, scalarBuffers.Nbr47)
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
        && CreateHostUavBuffer(resources, *graph, b0.Nbr03, dummyU4Bytes, "Climate.B.Nbr03", false, block2Buffers.Nbr03)
        && CreateHostUavBuffer(resources, *graph, b0.Nbr47, dummyU4Bytes, "Climate.B.Nbr47", false, block2Buffers.Nbr47)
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

    const uint64_t ringCount = static_cast<uint64_t>(4 * (1 << static_cast<int32_t>(cfg.Order)) - 1);
    const uint64_t ringF1Bytes = ringCount * sizeof(float);
    const uint64_t ringTableBytes = ringCount * static_cast<uint64_t>(k_EwMonthCount) * sizeof(float);
    const uint64_t ringStartBytes = (ringCount + 1u) * sizeof(uint32_t);
    const uint64_t lonBinStartBytes = static_cast<uint64_t>(k_EwLonBinCount + 1) * sizeof(uint32_t);
    const uint64_t windScalarsBytes = static_cast<uint64_t>(k_EwWindScalarsCount) * sizeof(float);
    const uint64_t monthlyF1Bytes = fineF1Bytes * static_cast<uint64_t>(k_LfpmMonthCount);

    const ClimateEnergyWindsUniforms zeroEwUniforms{};
    const std::span<const std::byte> ewUniformBytes
    {
        reinterpret_cast<const std::byte*>(&zeroEwUniforms),
        sizeof(zeroEwUniforms),
    };

    const bool ewOk = CreateHostRawUniformBuffer(resources, *graph, EwUniformsKey, ewUniformBytes, "Climate.EnergyWinds.Uniforms", ewBuffers.Uniforms)
        && CreateHostUavBuffer(resources, *graph, EwCellDirSinLatKey, fineF4Bytes, "Climate.EW.CellDirSinLat", false, ewBuffers.CellDirSinLat)
        && CreateHostUavBuffer(resources, *graph, EwCellBasisEastKey, fineF4Bytes, "Climate.EW.CellBasisEast", false, ewBuffers.CellBasisEast)
        && CreateHostUavBuffer(resources, *graph, EwCellBasisNorthKey, fineF4Bytes, "Climate.EW.CellBasisNorth", false, ewBuffers.CellBasisNorth)
        && CreateHostUavBuffer(resources, *graph, EwCellRingIdxKey, fineU1Bytes, "Climate.EW.CellRingIdx", false, ewBuffers.CellRingIdx)
        && CreateHostUavBuffer(resources, *graph, EwCellMaskFlagsKey, fineU1Bytes, "Climate.EW.CellMaskFlags", false, ewBuffers.CellMaskFlags)
        && CreateHostUavBuffer(resources, *graph, EwSurfacePropsKey, fineF2Bytes, "Climate.EW.SurfaceProps", false, ewBuffers.SurfaceProps)
        && CreateHostUavBuffer(resources, *graph, EwEdgeNbrKey, fineU4Bytes, "Climate.EW.EdgeNbr", false, ewBuffers.EdgeNbr)
        && CreateHostUavBuffer(resources, *graph, EwEdgeLenMKey, fineF4Bytes, "Climate.EW.EdgeLenM", false, ewBuffers.EdgeLenM)
        && CreateHostUavBuffer(resources, *graph, EwEdgeDistMKey, fineF4Bytes, "Climate.EW.EdgeDistM", false, ewBuffers.EdgeDistM)
        && CreateHostUavBuffer(resources, *graph, EwEdgeGeomKey, fineF4Bytes, "Climate.EW.EdgeGeom", false, ewBuffers.EdgeGeom)
        && CreateHostUavBuffer(resources, *graph, EwEdgeNormXKey, fineF4Bytes, "Climate.EW.EdgeNormX", false, ewBuffers.EdgeNormX)
        && CreateHostUavBuffer(resources, *graph, EwEdgeNormYKey, fineF4Bytes, "Climate.EW.EdgeNormY", false, ewBuffers.EdgeNormY)
        && CreateHostUavBuffer(resources, *graph, EwEdgeNormZKey, fineF4Bytes, "Climate.EW.EdgeNormZ", false, ewBuffers.EdgeNormZ)
        && CreateHostUavBuffer(resources, *graph, EwLapNbr03Key, fineU4Bytes, "Climate.EW.LapNbr03", false, ewBuffers.LapNbr03)
        && CreateHostUavBuffer(resources, *graph, EwLapNbr47Key, fineU4Bytes, "Climate.EW.LapNbr47", false, ewBuffers.LapNbr47)
        && CreateHostUavBuffer(resources, *graph, EwLapGeom03Key, fineF4Bytes, "Climate.EW.LapGeom03", false, ewBuffers.LapGeom03)
        && CreateHostUavBuffer(resources, *graph, EwLapGeom47Key, fineF4Bytes, "Climate.EW.LapGeom47", false, ewBuffers.LapGeom47)
        && CreateHostUavBuffer(resources, *graph, EwRingW0Key, ringTableBytes, "Climate.EW.RingW0", false, ewBuffers.RingW0)
        && CreateHostUavBuffer(resources, *graph, EwRingW1ReKey, ringTableBytes, "Climate.EW.RingW1Re", false, ewBuffers.RingW1Re)
        && CreateHostUavBuffer(resources, *graph, EwRingW1ImKey, ringTableBytes, "Climate.EW.RingW1Im", false, ewBuffers.RingW1Im)
        && CreateHostUavBuffer(resources, *graph, EwRingW2ReKey, ringTableBytes, "Climate.EW.RingW2Re", false, ewBuffers.RingW2Re)
        && CreateHostUavBuffer(resources, *graph, EwRingW2ImKey, ringTableBytes, "Climate.EW.RingW2Im", false, ewBuffers.RingW2Im)
        && CreateHostUavBuffer(resources, *graph, EwTidalQKey, fineF1Bytes, "Climate.EW.TidalQ", false, ewBuffers.TidalQ)
        && CreateHostUavBuffer(resources, *graph, EwRingStartKey, ringStartBytes, "Climate.EW.RingStart", false, ewBuffers.RingStart)
        && CreateHostUavBuffer(resources, *graph, EwRingCellsKey, fineU1Bytes, "Climate.EW.RingCells", false, ewBuffers.RingCells)
        && CreateHostUavBuffer(resources, *graph, EwRingSinLatKey, ringF1Bytes, "Climate.EW.RingSinLat", false, ewBuffers.RingSinLat)
        && CreateHostUavBuffer(resources, *graph, EwLonBinStartKey, lonBinStartBytes, "Climate.EW.LonBinStart", false, ewBuffers.LonBinStart)
        && CreateHostUavBuffer(resources, *graph, EwLonBinCellsKey, fineU1Bytes, "Climate.EW.LonBinCells", false, ewBuffers.LonBinCells)
        && CreateHostUavBuffer(resources, *graph, EwCellLonFracLatKey, fineF2Bytes, "Climate.EW.CellLonFracLat", false, ewBuffers.CellLonFracLat)
        && CreateGpuUavBuffer(resources, *graph, EwT0Key, fineF1Bytes, "Climate.EW.T0", ewBuffers.EwT0)
        && CreateGpuUavBuffer(resources, *graph, EwWindStressKey, fineF2Bytes, "Climate.EW.WindStress", ewBuffers.EwWindStress)
        && CreateGpuUavBuffer(resources, *graph, EwAnnualWindKey, fineF2Bytes, "Climate.EW.AnnualWind", ewBuffers.EwAnnualWind)
        && CreateGpuUavBuffer(resources, *graph, EwAnnualSurfaceTauKey, fineF2Bytes, "Climate.EW.AnnualSurfaceTau", ewBuffers.EwAnnualSurfaceTau)
        && CreateGpuUavBuffer(resources, *graph, EwWindScalarsKey, windScalarsBytes, "Climate.EW.WindScalars", ewBuffers.EwWindScalars)
        && CreateGpuUavBuffer(resources, *graph, EwItczMonthlyKey, monthlyF1Bytes, "Climate.EW.ItczMonthly", ewBuffers.EwItczMonthly)
        && CreateGpuUavBuffer(resources, *graph, SeaIceFracKey, fineF1Bytes, "Climate.EW.SeaIceFrac", ewBuffers.SeaIceFrac)
        && CreateGpuUavBuffer(resources, *graph, UpwellingMDayKey, fineF1Bytes, "Climate.EW.UpwellingMDay", ewBuffers.UpwellingMDay)
        && CreateGpuUavBuffer(resources, *graph, EwOceanDeepTKey, fineF1Bytes, "Climate.EW.OceanDeepT", ewBuffers.OceanDeepT)
        && CreateGpuUavBuffer(resources, *graph, EwOceanHeatFluxKey, fineF1Bytes, "Climate.EW.OceanHeatFlux", ewBuffers.OceanHeatFlux)
        && CreateGpuUavBuffer(resources, *graph, EwOceanStatsKey, 32u, "Climate.EW.OceanStats", ewBuffers.OceanStats)
        && CreateGpuUavBuffer(resources, *graph, EwCloudFracKey, fineF1Bytes, "Climate.EW.CloudFracMean", ewBuffers.CloudFracMean)
        && CreateGpuUavBuffer(resources, *graph, EwOlrMeanKey, fineF1Bytes, "Climate.EW.OlrMeanWM2", ewBuffers.OlrMeanWM2)
        && CreateGpuUavBuffer(resources, *graph, TempMeanCKey, fineF1Bytes, "Climate.EW.TempMeanC", ewBuffers.TempMeanC)
        && CreateGpuUavBuffer(resources, *graph, TempAmpCKey, fineF1Bytes, "Climate.EW.TempAmpC", ewBuffers.TempAmpC)
        && CreateReadbackBuffer(resources, windScalarsBytes, "Climate.EW.WindScalars.Readback", ewBuffers.WindScalarsReadback)
        && CreateReadbackBuffer(resources, 32u, "Climate.EW.OceanStats.Readback", ewBuffers.OceanStatsReadback)
        && CreateReadbackBuffer(resources, fineF2Bytes, "Climate.EW.CellF2.Readback", ewBuffers.CellF2Readback);

    if (!ewOk)
    {
        return false;
    }

    const uint64_t statsBytes = static_cast<uint64_t>(k_LfpmGlobalStatsCount) * sizeof(float);
    const LfpmGpuUniforms zeroLfpmUniforms{};
    const std::span<const std::byte> lfpmUniformBytes
    {
        reinterpret_cast<const std::byte*>(&zeroLfpmUniforms),
        sizeof(zeroLfpmUniforms),
    };

    if (!CreateHostRawUniformBuffer(resources, *graph, LfpmUniformsKey, lfpmUniformBytes, "Climate.Moisture.LfpmUniforms", moistureBuffers.Uniforms))
    {
        return false;
    }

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
        && CreateHostUavBuffer(resources, *graph, LfpmRingQMonthlyKey, ringTableBytes, "Climate.Moisture.RingQMonthly", false, moistureBuffers.RingQMonthly)
        && CreateHostUavBuffer(resources, *graph, MonthlyTempCKey, monthlyF1Bytes, "Climate.Thermal.MonthlyTempC", true, moistureBuffers.MonthlyTempC)
        && CreateHostUavBuffer(resources, *graph, MonthlyWindEastKey, monthlyF1Bytes, "Climate.Winds.MonthlyWindEast", true, moistureBuffers.MonthlyWindEast)
        && CreateHostUavBuffer(resources, *graph, MonthlyWindNorthKey, monthlyF1Bytes, "Climate.Winds.MonthlyWindNorth", true, moistureBuffers.MonthlyWindNorth)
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

    (void)WaitAndDestroy(resources, ewBuffers.Uniforms);
    (void)WaitAndDestroy(resources, ewBuffers.CellDirSinLat);
    (void)WaitAndDestroy(resources, ewBuffers.CellBasisEast);
    (void)WaitAndDestroy(resources, ewBuffers.CellBasisNorth);
    (void)WaitAndDestroy(resources, ewBuffers.CellRingIdx);
    (void)WaitAndDestroy(resources, ewBuffers.CellMaskFlags);
    (void)WaitAndDestroy(resources, ewBuffers.SurfaceProps);
    (void)WaitAndDestroy(resources, ewBuffers.EdgeNbr);
    (void)WaitAndDestroy(resources, ewBuffers.EdgeLenM);
    (void)WaitAndDestroy(resources, ewBuffers.EdgeDistM);
    (void)WaitAndDestroy(resources, ewBuffers.EdgeGeom);
    (void)WaitAndDestroy(resources, ewBuffers.EdgeNormX);
    (void)WaitAndDestroy(resources, ewBuffers.EdgeNormY);
    (void)WaitAndDestroy(resources, ewBuffers.EdgeNormZ);
    (void)WaitAndDestroy(resources, ewBuffers.LapNbr03);
    (void)WaitAndDestroy(resources, ewBuffers.LapNbr47);
    (void)WaitAndDestroy(resources, ewBuffers.LapGeom03);
    (void)WaitAndDestroy(resources, ewBuffers.LapGeom47);
    (void)WaitAndDestroy(resources, ewBuffers.RingW0);
    (void)WaitAndDestroy(resources, ewBuffers.RingW1Re);
    (void)WaitAndDestroy(resources, ewBuffers.RingW1Im);
    (void)WaitAndDestroy(resources, ewBuffers.RingW2Re);
    (void)WaitAndDestroy(resources, ewBuffers.RingW2Im);
    (void)WaitAndDestroy(resources, ewBuffers.TidalQ);
    (void)WaitAndDestroy(resources, ewBuffers.RingStart);
    (void)WaitAndDestroy(resources, ewBuffers.RingCells);
    (void)WaitAndDestroy(resources, ewBuffers.RingSinLat);
    (void)WaitAndDestroy(resources, ewBuffers.LonBinStart);
    (void)WaitAndDestroy(resources, ewBuffers.LonBinCells);
    (void)WaitAndDestroy(resources, ewBuffers.CellLonFracLat);
    (void)WaitAndDestroy(resources, ewBuffers.EwT0);
    (void)WaitAndDestroy(resources, ewBuffers.EwWindStress);
    (void)WaitAndDestroy(resources, ewBuffers.EwAnnualWind);
    (void)WaitAndDestroy(resources, ewBuffers.EwAnnualSurfaceTau);
    (void)WaitAndDestroy(resources, ewBuffers.EwWindScalars);
    (void)WaitAndDestroy(resources, ewBuffers.EwItczMonthly);
    (void)WaitAndDestroy(resources, ewBuffers.SeaIceFrac);
    (void)WaitAndDestroy(resources, ewBuffers.UpwellingMDay);
    (void)WaitAndDestroy(resources, ewBuffers.OceanDeepT);
    (void)WaitAndDestroy(resources, ewBuffers.OceanHeatFlux);
    (void)WaitAndDestroy(resources, ewBuffers.OceanStats);
    (void)WaitAndDestroy(resources, ewBuffers.CloudFracMean);
    (void)WaitAndDestroy(resources, ewBuffers.OlrMeanWM2);
    (void)WaitAndDestroy(resources, ewBuffers.TempMeanC);
    (void)WaitAndDestroy(resources, ewBuffers.TempAmpC);
    (void)WaitAndDestroy(resources, ewBuffers.WindScalarsReadback);
    (void)WaitAndDestroy(resources, ewBuffers.OceanStatsReadback);
    (void)WaitAndDestroy(resources, ewBuffers.CellF2Readback);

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
    (void)WaitAndDestroy(resources, moistureBuffers.RingQMonthly);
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
        BufferCreateInfo info{};
        info.Domain = ResourceDomain::CPUToGPU;
        info.Usage = transfer_source
            ? (BufferUsageBits::ComputeShaderUAV | BufferUsageBits::TransferSource | BufferUsageBits::TransferDestination)
            : (BufferUsageBits::ComputeShaderUAV | BufferUsageBits::TransferDestination);
        info.Size = byte_size;
        info.Name = name;

        rhi::ResourceFuture<GraphicsResource> reply = resources.CreateBuffer(info, {});

        if (resources.Wait(reply, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            std::cerr << std::format("PlanetClimate GPU: CreateBuffer('{}') failed\n", name);
            return false;
        }

        // the GPU writes the zeros: initial data would pass through two CPU copies
        const rhi::OperationFuture filled = resources.FillBuffer(reply.Get(), 0u, 0u, static_cast<size_t>(byte_size), {});

        if (resources.Wait(filled, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            std::cerr << std::format("PlanetClimate GPU: FillBuffer('{}') failed\n", name);
            return false;
        }

        out_handle = reply.Get();
        graph.Supply(key, std::move(reply));
        return true;
    }

    bool CreateGpuUavBuffer(ResourceContext& resources,
                            loom::Graph& graph,
                            loom::ResourceKey<loom::Buffer> key,
                            uint64_t byte_size,
                            std::string_view name,
                            GraphicsResource& out_handle)
    {
        BufferCreateInfo info{};
        info.Domain = ResourceDomain::GPUOnly;
        info.Usage = BufferUsageBits::ComputeShaderUAV | BufferUsageBits::TransferSource;
        info.Size = byte_size;
        info.Name = name;

        rhi::ResourceFuture<GraphicsResource> reply = resources.CreateBuffer(info, {});

        if (resources.Wait(reply, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            std::cerr << std::format("PlanetClimate GPU: CreateGpuUavBuffer('{}') failed\n", name);
            return false;
        }

        out_handle = reply.Get();
        graph.Supply(key, std::move(reply));
        return true;
    }

    bool CreateHostRawUniformBuffer(ResourceContext& resources,
                                    loom::Graph& graph,
                                    loom::ResourceKey<loom::Buffer> key,
                                    std::span<const std::byte> initial,
                                    std::string_view name,
                                    GraphicsResource& out_handle)
    {
        const RhiBufferResourceData init{ initial, 0u };
        BufferCreateInfo info{};
        info.Domain = ResourceDomain::CPUToGPU;
        info.Usage = BufferUsageBits::ComputeShaderUBO;
        info.Size = initial.size_bytes();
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

    bool CreateHostUniformBuffer(ResourceContext& resources,
                                 loom::Graph& graph,
                                 loom::ResourceKey<loom::Buffer> key,
                                 const ClimateGpuUniforms& initial,
                                 std::string_view name,
                                 GraphicsResource& out_handle)
    {
        const std::span<const std::byte> bytes{ reinterpret_cast<const std::byte*>(&initial), sizeof(initial) };
        return CreateHostRawUniformBuffer(resources, graph, key, bytes, name, out_handle);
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
