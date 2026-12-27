#include "DeviceFilter.hpp"
#include "sphere/Checkpoint.hpp"
#include "sphere/SphereCheckpoint.hpp"
#include "sphere/SphereConstants.hpp"
#include "sphere/SphereGpu.hpp"
#include "sphere/SphereGraph.hpp"
#include "sphere/SphereMesh.hpp"
#include "sphere/SphereOptions.hpp"
#include "sphere/SphereRunner.hpp"
#include "sphere/SphereScene.hpp"
#include "sphere/SphereTypes.hpp"
#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "Device.hpp"
#include "DeviceConfig.hpp"
#include "DeviceRequirements.hpp"
#include "DeviceStage.hpp"
#include "GraphBuilder.hpp"
#include "HeadlessBoot.hpp"
#include "LoadedBundle.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomGraph.hpp"
#include "RhiSystem.hpp"
#include "ShaderBundle.hpp"
#include "SpineNeeds.hpp"
#include "process/CrashReport.hpp"
#include <cstddef>
#include <format>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

int main(int argc, char** argv)
{
    using namespace continuum::sphere;
    foundation::process::InstallCrashReport();

    const std::span<char* const> arguments{ argv, static_cast<size_t>(argc) };
    RunOptions options = DefaultRunOptions();
    const ParseOptionsResult parseRes = ParseOptions(arguments, options);

    if (parseRes == ParseOptionsResult::HelpRequested)
    {
        return 0;
    }

    if (parseRes != ParseOptionsResult::Success)
    {
        return 1;
    }

    const SphereMeshData mesh = BuildSphereMesh(options.Order, options.World.RadiusKm);

    if (mesh.EdgeCount != 2 * mesh.CellCount)
    {
        std::cerr << std::format("PlanetContinuumSphere: bad edge count {} for {} cells\n",
                                 mesh.EdgeCount, mesh.CellCount);
        return 1;
    }

    SphereSceneData scene = BuildSphereScene(options.Scene,
                                                   mesh,
                                                   options.SpanMy,
                                                   options.CaptureEveryMy,
                                                   options.Seed,
                                                   options.LandFraction,
                                                   options.World.CrustThicknessKm,
                                                   options.TerraneCount,
                                                   options.ContinentShape,
                                                   options.TraitField,
                                                   options.DriveShape,
                                                   options.HeatRift);

    if (options.StopMy > 0.0)
    {
        scene.Time.StopAt(options.StopMy);
    }

    if (options.CheckpointEveryMy > 0.0)
    {
        scene.Time.Listen(TimelineListener::Checkpoint, options.CheckpointEveryMy);
    }

    std::optional<CheckpointReader> checkpoint;

    if (!options.ResumeFile.empty())
    {
        checkpoint = OpenCheckpointForRun(options.ResumeFile, mesh, scene);

        if (!checkpoint.has_value())
        {
            return 1;
        }
    }

    const CheckpointReader* const resumeFrom = checkpoint.has_value() ? &*checkpoint : nullptr;
    const MultigridData mg = BuildMultigridData(mesh);

    GraphConfig graphCfg{};

    if (!MakeGraphConfig(mesh, scene, mg, options, graphCfg))
    {
        return 1;
    }

    HeadlessBoot boot{};
    bootstrap::DeviceConfig deviceConfig{};
    deviceConfig.Validation = options.Validation;
    constexpr bootstrap::BundleRequest k_Bundles[]
    {
        bootstrap::BundleRequest
        {
            .FileName = "ShaderLibrary.ldmanifest",
            .BuildTreePath = PLANET_CONTINUUM_MANIFEST,
            .Profile = rhi::k_SpirvProfileName,
        },
    };

    // --robust-buffers: out-of-bounds buffer reads return zero and writes are dropped (debug only; RhiSystem never
    // enables robustness unless a need names it)
    constexpr bootstrap::Need k_RobustBufferNeeds[]
    {
        bootstrap::Need
        {
            .Name = "VkPhysicalDeviceFeatures.robustBufferAccess",
            .Kind = bootstrap::NeedKind::DeviceFeature,
            .Level = bootstrap::NeedLevel::Required,
        },
        bootstrap::Need
        {
            .Name = "VkPhysicalDeviceRobustness2FeaturesKHR.robustBufferAccess2",
            .Kind = bootstrap::NeedKind::DeviceFeature,
            .Level = bootstrap::NeedLevel::Required,
        },
    };

    std::vector<bootstrap::Need> spineNeeds(bootstrap::ShaderObjectNeeds().begin(), bootstrap::ShaderObjectNeeds().end());

    if (options.RobustBuffers)
    {
        spineNeeds.insert(spineNeeds.end(), std::begin(k_RobustBufferNeeds), std::end(k_RobustBufferNeeds));
    }

    if (!StartHeadlessBoot(boot, arguments, k_Bundles, spineNeeds, deviceConfig))
    {
        return 1;
    }

    loom::GraphBuilder builder{ "ContinuumSphere", "planet_continuum_shaders" };
    std::vector<MgLevelKeys> levelKeys;
    std::vector<DumpBuffer> debugDumps;
    BuildGraph(builder, graphCfg, levelKeys, debugDumps);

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
        std::cerr << "PlanetContinuumSphere: loom::Compile failed\n";
        PrintDiagnostics(sink);
        return 1;
    }

    // Notes and warnings of a compile that worked (LM119 lists explicit binds that BindByName makes redundant)
    if (options.LoomDiagnostics)
    {
        PrintDiagnostics(sink);
    }

    ResourceContext& resources = boot.Gpu.Resources();
    const loom::RealizeInputs realizeInputs
    {
        .Resources = resources,
        .Device = device,
        .FrameSlots = options.LoomOneFrameSlot ? 1 : k_FrameSlots,
        .Timestamps = options.LoomTimestampsOff ? loom::PassTimestamps::Off : loom::PassTimestamps::On,
        .Aliasing = options.LoomAliasingOff ? loom::MemoryAliasing::Off : loom::MemoryAliasing::On,
        .Sink = sink,
        .FrameTargets = {},
        .TargetSettleSeconds = 0.0,
        .Debug = loom::LoomDebugModes
        {
            .FullBarriers = options.LoomFullBarriers,
            .HostFence = options.LoomHostFence,
            .Poison = options.LoomPoison,
            .PoisonImports = false,
            .PoisonWord = loom::k_DebugPoisonWord,
        },
    };

    loom::RealizeResult realized = loom::Graph::Realize(std::move(*compiled), realizeInputs);

    if (!realized.has_value())
    {
        std::cerr << "PlanetContinuumSphere: loom::Graph::Realize failed\n";
        PrintDiagnostics(sink);
        return 1;
    }

    std::unique_ptr<loom::Graph> graph = std::move(*realized);

    if (options.LoomListPasses)
    {
        const std::vector<loom::KeyRef> passKeys = graph->Compiled().PassKeys();

        for (size_t i = 0; i < passKeys.size(); ++i)
        {
            std::cout << std::format("pass {:3} {}\n", i, passKeys[i].Name);
        }
    }

    if (options.LoomBarrierFirst >= 0)
    {
        graph->SetDebugBarriers(options.LoomBarrierFirst, options.LoomBarrierLast);
    }
    UniformsHost uniforms{};
    SimResources sim{};

    if (!CreateSimResources(resources, *graph, mesh, scene, mg, graphCfg, options, levelKeys, resumeFrom, uniforms, sim))
    {
        PrintDiagnostics(sink);
        return 1;
    }

    sim.DumpBuffers.insert(sim.DumpBuffers.end(), debugDumps.begin(), debugDumps.end());

    RunResult result{};
    const bool ran = RunSimulationLoop(device, resources, *graph, mesh, scene, options, uniforms, sim, resumeFrom, result);
    const bool wrote = ran && WriteAndPrintSummary(mesh, scene, options, result);

    DestroySimResources(resources, graph, sim);

    return (ran && wrote) ? 0 : 1;
}
