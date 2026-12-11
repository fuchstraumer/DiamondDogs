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
    [[nodiscard]] bool CreateSimResources(ResourceContext& resources,
                                          loom::Graph& graph,
                                          const SphereMeshData& mesh,
                                          const SphereSceneData& scene,
                                          const MultigridData& mg,
                                          const GraphConfig& cfg,
                                          const RunOptions& options,
                                          std::span<const MgLevelKeys> level_keys,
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
                                         RunResult& out_result);
    [[nodiscard]] bool WriteAndPrintSummary(const SphereMeshData& mesh,
                                            const SphereSceneData& scene,
                                            const RunOptions& options,
                                            const RunResult& result);
    void DestroySimResources(ResourceContext& resources,
                             std::unique_ptr<loom::Graph>& graph,
                             SimResources& sim,
                             bool has_mg_levels);
}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_RUNNER_HPP
