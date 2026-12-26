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
                             GraphicsResource& out_handle,
                             std::vector<GraphicsResource>& owned);
    bool CreateGpuUavBuffer(ResourceContext& resources,
                            loom::Graph& graph,
                            loom::ResourceKey<loom::Buffer> key,
                            uint64_t byte_size,
                            std::string_view name,
                            GraphicsResource& out_handle,
                            std::vector<GraphicsResource>& owned);
    bool CreateHostRawUniformBuffer(ResourceContext& resources,
                                    loom::Graph& graph,
                                    loom::ResourceKey<loom::Buffer> key,
                                    std::span<const std::byte> initial,
                                    std::string_view name,
                                    GraphicsResource& out_handle,
                                    std::vector<GraphicsResource>& owned);
    bool CreateHostUniformBuffer(ResourceContext& resources,
                                 loom::Graph& graph,
                                 loom::ResourceKey<loom::Buffer> key,
                                 const ClimateGpuUniforms& initial,
                                 std::string_view name,
                                 GraphicsResource& out_handle,
                                 std::vector<GraphicsResource>& owned);
    bool CreateReadbackBuffer(ResourceContext& resources,
                              uint64_t byte_size,
                              std::string_view name,
                              GraphicsResource& out_handle,
                              std::vector<GraphicsResource>& owned);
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

    constexpr std::string_view k_BdaProfileName{ "spirv-modern-mutable" };
    const std::string_view profileName = (config.Profile == ClimateGpuProfile::DeviceAddress)
        ? k_BdaProfileName
        : rhi::k_SpirvProfileName;

    const bootstrap::BundleRequest k_Bundles[]
    {
        bootstrap::BundleRequest
        {
            .FileName = "ShaderLibrary.ldmanifest",
            .BuildTreePath = PLANET_CLIMATE_MANIFEST,
            .Profile = profileName,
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
    ownedResources.clear();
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
                                     scalarBuffers.Uniforms[static_cast<size_t>(level)],
                                     ownedResources))
        {
            return false;
        }
    }

    const ClimateScalarLevelKeys& s0 = layout.ScalarLevels[0];
    // L0 solver kernels compute canonical HEALPix neighbors in ALU; keep 16-byte placeholders to satisfy bindings.
    const uint64_t dummyU4Bytes = static_cast<uint64_t>(sizeof(uint32_t) * 4u);

    if (!CreateHostUavBuffer(resources, *graph, s0.Diag, fineF1Bytes, "Climate.S.Diag", false, scalarBuffers.Diag, ownedResources)
        || !CreateHostUavBuffer(resources, *graph, s0.Nbr03, dummyU4Bytes, "Climate.S.Nbr03", false, scalarBuffers.Nbr03, ownedResources)
        || !CreateHostUavBuffer(resources, *graph, s0.Nbr47, dummyU4Bytes, "Climate.S.Nbr47", false, scalarBuffers.Nbr47, ownedResources)
        || !CreateHostUavBuffer(resources, *graph, s0.Off03, fineF4Bytes, "Climate.S.Off03", false, scalarBuffers.Off03, ownedResources)
        || !CreateHostUavBuffer(resources, *graph, s0.Off47, fineF4Bytes, "Climate.S.Off47", false, scalarBuffers.Off47, ownedResources)
        || !CreateHostUavBuffer(resources, *graph, s0.ActiveMask, fineU1Bytes, "Climate.S.ActiveMask", false, scalarBuffers.ActiveMask, ownedResources)
        || !CreateHostUavBuffer(resources, *graph, ClimateScalarOuterXKey, fineF2Bytes, "Climate.S.OuterX", true, scalarBuffers.OuterX, ownedResources)
        || !CreateHostUavBuffer(resources, *graph, ClimateScalarOuterBKey, fineF1Bytes, "Climate.S.OuterB", false, scalarBuffers.OuterB, ownedResources)
        || !CreateHostUavBuffer(resources, *graph, ClimateScalarBicgScalarsKey, scalarBytes, "Climate.S.BicgScalars", true, scalarBuffers.BicgScalars, ownedResources)
        || !CreateReadbackBuffer(resources, fineF2Bytes, "Climate.S.OuterX.Readback", scalarBuffers.OuterXReadback, ownedResources)
        || !CreateReadbackBuffer(resources, scalarBytes, "Climate.S.Scalars.Readback", scalarBuffers.ScalarsReadback, ownedResources))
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
                                     block2Buffers.Uniforms[static_cast<size_t>(level)],
                                     ownedResources))
        {
            return false;
        }
    }

    const ClimateBlock2LevelKeys& b0 = layout.Block2Levels[0];
    const bool block2Ok = CreateHostUavBuffer(resources, *graph, b0.Diag, fineF4Bytes, "Climate.B.Diag", false, block2Buffers.Diag, ownedResources)
        && CreateHostUavBuffer(resources, *graph, b0.Nbr03, dummyU4Bytes, "Climate.B.Nbr03", false, block2Buffers.Nbr03, ownedResources)
        && CreateHostUavBuffer(resources, *graph, b0.Nbr47, dummyU4Bytes, "Climate.B.Nbr47", false, block2Buffers.Nbr47, ownedResources)
        && CreateHostUavBuffer(resources, *graph, b0.Off00_03, fineF4Bytes, "Climate.B.Off00_03", false, block2Buffers.Off00_03, ownedResources)
        && CreateHostUavBuffer(resources, *graph, b0.Off00_47, fineF4Bytes, "Climate.B.Off00_47", false, block2Buffers.Off00_47, ownedResources)
        && CreateHostUavBuffer(resources, *graph, b0.Off11_03, fineF4Bytes, "Climate.B.Off11_03", false, block2Buffers.Off11_03, ownedResources)
        && CreateHostUavBuffer(resources, *graph, b0.Off11_47, fineF4Bytes, "Climate.B.Off11_47", false, block2Buffers.Off11_47, ownedResources)
        && CreateHostUavBuffer(resources, *graph, ClimateBlock2OuterXKey, fineF4Bytes, "Climate.B.OuterX", true, block2Buffers.OuterX, ownedResources)
        && CreateHostUavBuffer(resources, *graph, ClimateBlock2OuterBKey, fineF2Bytes, "Climate.B.OuterB", false, block2Buffers.OuterB, ownedResources)
        && CreateHostUavBuffer(resources, *graph, ClimateBlock2BicgScalarsKey, scalarBytes, "Climate.B.BicgScalars", true, block2Buffers.BicgScalars, ownedResources)
        && CreateReadbackBuffer(resources, fineF4Bytes, "Climate.B.OuterX.Readback", block2Buffers.OuterXReadback, ownedResources)
        && CreateReadbackBuffer(resources, scalarBytes, "Climate.B.Scalars.Readback", block2Buffers.ScalarsReadback, ownedResources);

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

    const bool ewOk = CreateHostRawUniformBuffer(resources, *graph, EwUniformsKey, ewUniformBytes, "Climate.EnergyWinds.Uniforms", ewBuffers.Uniforms, ownedResources)
        && CreateHostUavBuffer(resources, *graph, EwCellDirSinLatKey, fineF4Bytes, "Climate.EW.CellDirSinLat", false, ewBuffers.CellDirSinLat, ownedResources)
        && CreateHostUavBuffer(resources, *graph, EwCellBasisEastKey, fineF4Bytes, "Climate.EW.CellBasisEast", false, ewBuffers.CellBasisEast, ownedResources)
        && CreateHostUavBuffer(resources, *graph, EwCellBasisNorthKey, fineF4Bytes, "Climate.EW.CellBasisNorth", false, ewBuffers.CellBasisNorth, ownedResources)
        && CreateHostUavBuffer(resources, *graph, EwCellRingIdxKey, fineU1Bytes, "Climate.EW.CellRingIdx", false, ewBuffers.CellRingIdx, ownedResources)
        && CreateHostUavBuffer(resources, *graph, EwCellMaskFlagsKey, fineU1Bytes, "Climate.EW.CellMaskFlags", false, ewBuffers.CellMaskFlags, ownedResources)
        && CreateHostUavBuffer(resources, *graph, EwSurfacePropsKey, fineF2Bytes, "Climate.EW.SurfaceProps", false, ewBuffers.SurfaceProps, ownedResources)
        && CreateHostUavBuffer(resources, *graph, EwEdgeNbrKey, fineU4Bytes, "Climate.EW.EdgeNbr", false, ewBuffers.EdgeNbr, ownedResources)
        && CreateHostUavBuffer(resources, *graph, EwEdgeLenMKey, fineF4Bytes, "Climate.EW.EdgeLenM", false, ewBuffers.EdgeLenM, ownedResources)
        && CreateHostUavBuffer(resources, *graph, EwEdgeDistMKey, fineF4Bytes, "Climate.EW.EdgeDistM", false, ewBuffers.EdgeDistM, ownedResources)
        && CreateHostUavBuffer(resources, *graph, EwEdgeGeomKey, fineF4Bytes, "Climate.EW.EdgeGeom", false, ewBuffers.EdgeGeom, ownedResources)
        && CreateHostUavBuffer(resources, *graph, EwEdgeNormXKey, fineF4Bytes, "Climate.EW.EdgeNormX", false, ewBuffers.EdgeNormX, ownedResources)
        && CreateHostUavBuffer(resources, *graph, EwEdgeNormYKey, fineF4Bytes, "Climate.EW.EdgeNormY", false, ewBuffers.EdgeNormY, ownedResources)
        && CreateHostUavBuffer(resources, *graph, EwEdgeNormZKey, fineF4Bytes, "Climate.EW.EdgeNormZ", false, ewBuffers.EdgeNormZ, ownedResources)
        && CreateHostUavBuffer(resources, *graph, EwLapNbr03Key, fineU4Bytes, "Climate.EW.LapNbr03", false, ewBuffers.LapNbr03, ownedResources)
        && CreateHostUavBuffer(resources, *graph, EwLapNbr47Key, fineU4Bytes, "Climate.EW.LapNbr47", false, ewBuffers.LapNbr47, ownedResources)
        && CreateHostUavBuffer(resources, *graph, EwLapGeom03Key, fineF4Bytes, "Climate.EW.LapGeom03", false, ewBuffers.LapGeom03, ownedResources)
        && CreateHostUavBuffer(resources, *graph, EwLapGeom47Key, fineF4Bytes, "Climate.EW.LapGeom47", false, ewBuffers.LapGeom47, ownedResources)
        && CreateHostUavBuffer(resources, *graph, EwRingW0Key, ringTableBytes, "Climate.EW.RingW0", false, ewBuffers.RingW0, ownedResources)
        && CreateHostUavBuffer(resources, *graph, EwRingW1ReKey, ringTableBytes, "Climate.EW.RingW1Re", false, ewBuffers.RingW1Re, ownedResources)
        && CreateHostUavBuffer(resources, *graph, EwRingW1ImKey, ringTableBytes, "Climate.EW.RingW1Im", false, ewBuffers.RingW1Im, ownedResources)
        && CreateHostUavBuffer(resources, *graph, EwRingW2ReKey, ringTableBytes, "Climate.EW.RingW2Re", false, ewBuffers.RingW2Re, ownedResources)
        && CreateHostUavBuffer(resources, *graph, EwRingW2ImKey, ringTableBytes, "Climate.EW.RingW2Im", false, ewBuffers.RingW2Im, ownedResources)
        && CreateHostUavBuffer(resources, *graph, EwTidalQKey, fineF1Bytes, "Climate.EW.TidalQ", false, ewBuffers.TidalQ, ownedResources)
        && CreateHostUavBuffer(resources, *graph, EwRingStartKey, ringStartBytes, "Climate.EW.RingStart", false, ewBuffers.RingStart, ownedResources)
        && CreateHostUavBuffer(resources, *graph, EwRingCellsKey, fineU1Bytes, "Climate.EW.RingCells", false, ewBuffers.RingCells, ownedResources)
        && CreateHostUavBuffer(resources, *graph, EwRingSinLatKey, ringF1Bytes, "Climate.EW.RingSinLat", false, ewBuffers.RingSinLat, ownedResources)
        && CreateHostUavBuffer(resources, *graph, EwLonBinStartKey, lonBinStartBytes, "Climate.EW.LonBinStart", false, ewBuffers.LonBinStart, ownedResources)
        && CreateHostUavBuffer(resources, *graph, EwLonBinCellsKey, fineU1Bytes, "Climate.EW.LonBinCells", false, ewBuffers.LonBinCells, ownedResources)
        && CreateHostUavBuffer(resources, *graph, EwCellLonFracLatKey, fineF2Bytes, "Climate.EW.CellLonFracLat", false, ewBuffers.CellLonFracLat, ownedResources)
        && CreateGpuUavBuffer(resources, *graph, EwT0Key, fineF1Bytes, "Climate.EW.T0", ewBuffers.EwT0, ownedResources)
        && CreateGpuUavBuffer(resources, *graph, EwWindStressKey, fineF2Bytes, "Climate.EW.WindStress", ewBuffers.EwWindStress, ownedResources)
        && CreateGpuUavBuffer(resources, *graph, EwAnnualWindKey, fineF2Bytes, "Climate.EW.AnnualWind", ewBuffers.EwAnnualWind, ownedResources)
        && CreateGpuUavBuffer(resources, *graph, EwAnnualSurfaceTauKey, fineF2Bytes, "Climate.EW.AnnualSurfaceTau", ewBuffers.EwAnnualSurfaceTau, ownedResources)
        && CreateGpuUavBuffer(resources, *graph, EwWindScalarsKey, windScalarsBytes, "Climate.EW.WindScalars", ewBuffers.EwWindScalars, ownedResources)
        && CreateGpuUavBuffer(resources, *graph, EwItczMonthlyKey, monthlyF1Bytes, "Climate.EW.ItczMonthly", ewBuffers.EwItczMonthly, ownedResources)
        && CreateGpuUavBuffer(resources, *graph, SeaIceFracKey, fineF1Bytes, "Climate.EW.SeaIceFrac", ewBuffers.SeaIceFrac, ownedResources)
        && CreateGpuUavBuffer(resources, *graph, UpwellingMDayKey, fineF1Bytes, "Climate.EW.UpwellingMDay", ewBuffers.UpwellingMDay, ownedResources)
        && CreateGpuUavBuffer(resources, *graph, EwOceanDeepTKey, fineF1Bytes, "Climate.EW.OceanDeepT", ewBuffers.OceanDeepT, ownedResources)
        && CreateGpuUavBuffer(resources, *graph, EwOceanHeatFluxKey, fineF1Bytes, "Climate.EW.OceanHeatFlux", ewBuffers.OceanHeatFlux, ownedResources)
        && CreateGpuUavBuffer(resources, *graph, EwOceanStatsKey, 32u, "Climate.EW.OceanStats", ewBuffers.OceanStats, ownedResources)
        && CreateGpuUavBuffer(resources, *graph, EwCloudFracKey, fineF1Bytes, "Climate.EW.CloudFracMean", ewBuffers.CloudFracMean, ownedResources)
        && CreateGpuUavBuffer(resources, *graph, EwOlrMeanKey, fineF1Bytes, "Climate.EW.OlrMeanWM2", ewBuffers.OlrMeanWM2, ownedResources)
        && CreateGpuUavBuffer(resources, *graph, TempMeanCKey, fineF1Bytes, "Climate.EW.TempMeanC", ewBuffers.TempMeanC, ownedResources)
        && CreateGpuUavBuffer(resources, *graph, TempAmpCKey, fineF1Bytes, "Climate.EW.TempAmpC", ewBuffers.TempAmpC, ownedResources)
        && CreateReadbackBuffer(resources, windScalarsBytes, "Climate.EW.WindScalars.Readback", ewBuffers.WindScalarsReadback, ownedResources)
        && CreateReadbackBuffer(resources, 32u, "Climate.EW.OceanStats.Readback", ewBuffers.OceanStatsReadback, ownedResources)
        && CreateReadbackBuffer(resources, fineF2Bytes, "Climate.EW.CellF2.Readback", ewBuffers.CellF2Readback, ownedResources);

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

    if (!CreateHostRawUniformBuffer(resources, *graph, LfpmUniformsKey, lfpmUniformBytes, "Climate.Moisture.LfpmUniforms", moistureBuffers.Uniforms, ownedResources))
    {
        return false;
    }

    return CreateHostUavBuffer(resources, *graph, LfpmDirSinLatKey, fineF4Bytes, "Climate.Moisture.DirSinLat", false, moistureBuffers.DirSinLat, ownedResources)
        && CreateHostUavBuffer(resources, *graph, LfpmEastElevKey, fineF4Bytes, "Climate.Moisture.EastElev", false, moistureBuffers.EastElev, ownedResources)
        && CreateHostUavBuffer(resources, *graph, LfpmNorthMaskKey, fineF4Bytes, "Climate.Moisture.NorthMask", false, moistureBuffers.NorthMask, ownedResources)
        && CreateHostUavBuffer(resources, *graph, LfpmEdgeNbrKey, fineU4Bytes, "Climate.Moisture.EdgeNbr", false, moistureBuffers.EdgeNbr, ownedResources)
        && CreateHostUavBuffer(resources, *graph, LfpmEdgeLenMKey, fineF4Bytes, "Climate.Moisture.EdgeLenM", false, moistureBuffers.EdgeLenM, ownedResources)
        && CreateHostUavBuffer(resources, *graph, LfpmEdgeDistMKey, fineF4Bytes, "Climate.Moisture.EdgeDistM", false, moistureBuffers.EdgeDistM, ownedResources)
        && CreateHostUavBuffer(resources, *graph, LfpmLapNbr03Key, fineU4Bytes, "Climate.Moisture.LapNbr03", false, moistureBuffers.LapNbr03, ownedResources)
        && CreateHostUavBuffer(resources, *graph, LfpmLapNbr47Key, fineU4Bytes, "Climate.Moisture.LapNbr47", false, moistureBuffers.LapNbr47, ownedResources)
        && CreateHostUavBuffer(resources, *graph, LfpmLapGeom03Key, fineF4Bytes, "Climate.Moisture.LapGeom03", false, moistureBuffers.LapGeom03, ownedResources)
        && CreateHostUavBuffer(resources, *graph, LfpmLapGeom47Key, fineF4Bytes, "Climate.Moisture.LapGeom47", false, moistureBuffers.LapGeom47, ownedResources)
        && CreateHostUavBuffer(resources, *graph, LfpmRingQMonthlyKey, ringTableBytes, "Climate.Moisture.RingQMonthly", false, moistureBuffers.RingQMonthly, ownedResources)
        && CreateHostUavBuffer(resources, *graph, MonthlyTempCKey, monthlyF1Bytes, "Climate.Thermal.MonthlyTempC", true, moistureBuffers.MonthlyTempC, ownedResources)
        && CreateHostUavBuffer(resources, *graph, MonthlyWindEastKey, monthlyF1Bytes, "Climate.Winds.MonthlyWindEast", true, moistureBuffers.MonthlyWindEast, ownedResources)
        && CreateHostUavBuffer(resources, *graph, MonthlyWindNorthKey, monthlyF1Bytes, "Climate.Winds.MonthlyWindNorth", true, moistureBuffers.MonthlyWindNorth, ownedResources)
        && CreateHostUavBuffer(resources, *graph, MonthlyPrecipMSKey, monthlyF1Bytes, "Climate.Moisture.MonthlyPrecipMS", true, moistureBuffers.MonthlyPrecipMS, ownedResources)
        && CreateHostUavBuffer(resources, *graph, MonthlyPrecipMYrKey, monthlyF1Bytes, "Climate.Moisture.MonthlyPrecipMYr", true, moistureBuffers.MonthlyPrecipMYr, ownedResources)
        && CreateHostUavBuffer(resources, *graph, MonthlyEvapMSKey, monthlyF1Bytes, "Climate.Moisture.MonthlyEvapMS", true, moistureBuffers.MonthlyEvapMS, ownedResources)
        && CreateHostUavBuffer(resources, *graph, MonthlyVapourFluxKey, monthlyF1Bytes, "Climate.Moisture.MonthlyVapourFlux", true, moistureBuffers.MonthlyVapourFlux, ownedResources)
        && CreateHostUavBuffer(resources, *graph, MonthlyCloudFluxKey, monthlyF1Bytes, "Climate.Moisture.MonthlyCloudFlux", true, moistureBuffers.MonthlyCloudFlux, ownedResources)
        && CreateHostUavBuffer(resources, *graph, MonthlyStormTrackKey, monthlyF1Bytes, "Climate.Moisture.MonthlyStormTrack", true, moistureBuffers.MonthlyStormTrack, ownedResources)
        && CreateHostUavBuffer(resources, *graph, MonthlyConvectiveKey, monthlyF1Bytes, "Climate.Moisture.MonthlyConvective", true, moistureBuffers.MonthlyConvective, ownedResources)
        && CreateHostUavBuffer(resources, *graph, MonthlyCloudLowKey, monthlyF1Bytes, "Climate.Moisture.MonthlyCloudLow", true, moistureBuffers.MonthlyCloudLow, ownedResources)
        && CreateHostUavBuffer(resources, *graph, MonthlyCloudMidKey, monthlyF1Bytes, "Climate.Moisture.MonthlyCloudMid", true, moistureBuffers.MonthlyCloudMid, ownedResources)
        && CreateHostUavBuffer(resources, *graph, MonthlyCloudHighKey, monthlyF1Bytes, "Climate.Moisture.MonthlyCloudHigh", true, moistureBuffers.MonthlyCloudHigh, ownedResources)
        && CreateHostUavBuffer(resources, *graph, PrecipAnnualMYrKey, fineF1Bytes, "Climate.Moisture.PrecipAnnualMYr", true, moistureBuffers.PrecipAnnualMYr, ownedResources)
        && CreateHostUavBuffer(resources, *graph, EvapAnnualMYrKey, fineF1Bytes, "Climate.Moisture.EvapAnnualMYr", true, moistureBuffers.EvapAnnualMYr, ownedResources)
        && CreateHostUavBuffer(resources, *graph, PetAnnualMYrKey, fineF1Bytes, "Climate.Moisture.PetAnnualMYr", true, moistureBuffers.PetAnnualMYr, ownedResources)
        && CreateHostUavBuffer(resources, *graph, FloodRainShareKey, fineF1Bytes, "Climate.Moisture.FloodRainShare", true, moistureBuffers.FloodRainShare, ownedResources)
        && CreateHostUavBuffer(resources, *graph, SeasonalityIndexKey, fineF1Bytes, "Climate.Moisture.SeasonalityIndex", true, moistureBuffers.SeasonalityIndex, ownedResources)
        && CreateHostUavBuffer(resources, *graph, AridityIndexKey, fineF1Bytes, "Climate.Moisture.AridityIndex", true, moistureBuffers.AridityIndex, ownedResources)
        && CreateHostUavBuffer(resources, *graph, LfpmGlobalStatsKey, statsBytes, "Climate.Moisture.GlobalStats", true, moistureBuffers.GlobalStats, ownedResources)
        && CreateReadbackBuffer(resources, monthlyF1Bytes, "Climate.Moisture.Monthly.Readback", moistureBuffers.MonthlyReadback, ownedResources)
        && CreateReadbackBuffer(resources, fineF1Bytes, "Climate.Moisture.Annual.Readback", moistureBuffers.AnnualReadback, ownedResources)
        && CreateReadbackBuffer(resources, statsBytes, "Climate.Moisture.Stats.Readback", moistureBuffers.StatsReadback, ownedResources);
}

void ClimateGpuContext::destroyBuffers() noexcept
{
    ResourceContext& resources = boot->Gpu.Resources();

    for (GraphicsResource& handle : ownedResources)
    {
        (void)WaitAndDestroy(resources, handle);
    }

    ownedResources.clear();
    scalarBuffers = ClimateScalarGpuBuffers{};
    block2Buffers = ClimateBlock2GpuBuffers{};
    ewBuffers = ClimateEnergyWindsGpuBuffers{};
    moistureBuffers = ClimateMoistureGpuBuffers{};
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
                             GraphicsResource& out_handle,
                             std::vector<GraphicsResource>& owned)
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
        owned.push_back(out_handle);
        graph.Supply(key, std::move(reply));
        return true;
    }

    bool CreateGpuUavBuffer(ResourceContext& resources,
                            loom::Graph& graph,
                            loom::ResourceKey<loom::Buffer> key,
                            uint64_t byte_size,
                            std::string_view name,
                            GraphicsResource& out_handle,
                            std::vector<GraphicsResource>& owned)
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
        owned.push_back(out_handle);
        graph.Supply(key, std::move(reply));
        return true;
    }

    bool CreateHostRawUniformBuffer(ResourceContext& resources,
                                    loom::Graph& graph,
                                    loom::ResourceKey<loom::Buffer> key,
                                    std::span<const std::byte> initial,
                                    std::string_view name,
                                    GraphicsResource& out_handle,
                                    std::vector<GraphicsResource>& owned)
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
        owned.push_back(out_handle);
        graph.Supply(key, std::move(reply));
        return true;
    }

    bool CreateHostUniformBuffer(ResourceContext& resources,
                                 loom::Graph& graph,
                                 loom::ResourceKey<loom::Buffer> key,
                                 const ClimateGpuUniforms& initial,
                                 std::string_view name,
                                 GraphicsResource& out_handle,
                                 std::vector<GraphicsResource>& owned)
    {
        const std::span<const std::byte> bytes{ reinterpret_cast<const std::byte*>(&initial), sizeof(initial) };
        return CreateHostRawUniformBuffer(resources, graph, key, bytes, name, out_handle, owned);
    }

    bool CreateReadbackBuffer(ResourceContext& resources,
                              uint64_t byte_size,
                              std::string_view name,
                              GraphicsResource& out_handle,
                              std::vector<GraphicsResource>& owned)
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
        owned.push_back(out_handle);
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
