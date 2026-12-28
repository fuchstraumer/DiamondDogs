#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_RUNNER_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_RUNNER_HPP

#include "SphereConstants.hpp"
#include "SphereTypes.hpp"
#include <memory>
#include <span>

class ResourceContext;

namespace loom
{
    class Graph;
}

namespace rhi
{
    class Device;
}

namespace continuum::sphere
{
    class CheckpointReader;

    // checkpoint: null for a run from the start
    [[nodiscard]] bool CreateSimResources(ResourceContext& resources,
                                          loom::Graph& graph,
                                          const SphereMeshData& mesh,
                                          const SphereSceneData& scene,
                                          const MultigridData& mg,
                                          const GraphConfig& cfg,
                                          const RunOptions& options,
                                          std::span<const MgLevelKeys> level_keys,
                                          const CheckpointReader* checkpoint,
                                          UniformsHost& out_uniforms,
                                          SimResources& out_sim);
    [[nodiscard]] bool RunSimulationLoop(const rhi::Device& device,
                                         ResourceContext& resources,
                                         loom::Graph& graph,
                                         const SphereMeshData& mesh,
                                         const SphereSceneData& scene,
                                         const RunOptions& options,
                                         const UniformsHost& uniforms,
                                         const SimResources& sim,
                                         const CheckpointReader* checkpoint,
                                         RunResult& out_result);
    [[nodiscard]] bool WriteAndPrintSummary(const SphereMeshData& mesh,
                                            const SphereSceneData& scene,
                                            const RunOptions& options,
                                            const RunResult& result);
    void DestroySimResources(ResourceContext& resources,
                             std::unique_ptr<loom::Graph>& graph,
                             SimResources& sim);
}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_RUNNER_HPP
