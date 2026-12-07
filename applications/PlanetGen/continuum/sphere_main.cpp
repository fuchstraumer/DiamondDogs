#include "DeviceFilter.hpp"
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
#include "DeviceStage.hpp"
#include "GraphBuilder.hpp"
#include "HeadlessBoot.hpp"
#include "LoadedBundle.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomGraph.hpp"
#include "RhiSystem.hpp"
#include "ShaderBundle.hpp"
#include "SpineNeeds.hpp"
#include <cstddef>
#include <format>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

int main(int argc, char** argv)
{
    using namespace continuum::sphere;

    const std::span<char* const> arguments{ argv, static_cast<size_t>(argc) };
    RunOptions options = DefaultRunOptions();

    if (!ParseOptions(arguments, options))
    {
        return 1;
    }

    const SphereMeshData mesh = BuildSphereMesh(options.Order);

    if (mesh.EdgeCount != 2 * mesh.CellCount)
    {
        std::cerr << std::format("PlanetContinuumSphere: bad edge count {} for {} cells\n",
                                 mesh.EdgeCount, mesh.CellCount);
        return 1;
    }

    const SphereSceneData scene = BuildSphereScene(options.Scene,
                                                   mesh,
                                                   options.TraitsEnabled,
                                                   options.SpanMyOverride,
                                                   options.CaptureEveryMy,
                                                   options.Seed,
                                                   options.LandFraction);

    if (mesh.Order < k_MgCoarsestOrder)
    {
        options.Solver = SolverKind::PseudoTransient;
    }

    const MultigridData mg = (options.Solver == SolverKind::Multigrid)
        ? BuildMultigridData(mesh)
        : MultigridData{ .LevelCount = 1, .ColourCount = 0u };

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

    if (!StartHeadlessBoot(boot, arguments, k_Bundles, bootstrap::ShaderObjectNeeds(), deviceConfig))
    {
        return 1;
    }

    loom::GraphBuilder builder{ "ContinuumSphere", "planet_continuum_shaders" };
    std::vector<MgLevelKeys> levelKeys;
    BuildGraph(builder, graphCfg, levelKeys);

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

    ResourceContext& resources = boot.Gpu.Resources();
    const loom::RealizeInputs realizeInputs
    {
        .Resources = resources,
        .Device = device,
        .FrameSlots = k_FrameSlots,
        .Timestamps = loom::PassTimestamps::On,
        .Aliasing = loom::MemoryAliasing::On,
        .Sink = sink,
        .FrameTargets = {},
        .TargetSettleSeconds = 0.0,
    };

    loom::RealizeResult realized = loom::Graph::Realize(std::move(*compiled), realizeInputs);

    if (!realized.has_value())
    {
        std::cerr << "PlanetContinuumSphere: loom::Graph::Realize failed\n";
        PrintDiagnostics(sink);
        return 1;
    }

    std::unique_ptr<loom::Graph> graph = std::move(*realized);
    UniformsHost uniforms{};
    SimResources sim{};

    if (!CreateSimResources(resources, *graph, mesh, scene, mg, graphCfg, options, levelKeys, uniforms, sim))
    {
        return 1;
    }

    RunResult result{};
    const bool ran = RunSimulationLoop(device, resources, *graph, mesh, scene, options, uniforms, sim, result);
    const bool wrote = ran && WriteAndPrintSummary(mesh, scene, options, result);

    const bool hasMgLevels = !levelKeys.empty();
    DestroySimResources(resources, graph, sim, hasMgLevels);

    return (ran && wrote) ? 0 : 1;
}
