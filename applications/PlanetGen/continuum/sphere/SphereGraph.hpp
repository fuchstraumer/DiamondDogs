#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_GRAPH_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_GRAPH_HPP

#include "SphereTypes.hpp"
#include <vector>

namespace loom
{
    class CollectingSink;
    class GraphBuilder;
}

namespace continuum::sphere
{
    [[nodiscard]] bool MakeGraphConfig(const SphereMeshData& mesh,
                                       const SphereSceneData& scene,
                                       const MultigridData& mg,
                                       const RunOptions& options,
                                       GraphConfig& out_config);
    void BuildGraph(loom::GraphBuilder& graph,
                    const GraphConfig& cfg,
                    std::vector<MgLevelKeys>& out_level_keys,
                    std::vector<DumpBuffer>& out_debug_dumps);
    void PrintDiagnostics(const loom::CollectingSink& sink);
}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_GRAPH_HPP
