#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_EROSION_GRAPH_HPP
#define DIAMOND_DOGS_PLANET_GEN_EROSION_GRAPH_HPP
#include "ErosionTypes.hpp"

namespace loom
{
    class GraphBuilder;
}

namespace planet::erosion
{
    void BuildGraph(loom::GraphBuilder& graph, const GraphConfig& cfg);
    void BuildPerturbGraph(loom::GraphBuilder& graph, const PerturbGraphConfig& cfg);
    void BuildCascadeSdfGraph(loom::GraphBuilder& graph, const CascadeSdfConfig& cfg);
    void BuildCascadeUpsampleGraph(loom::GraphBuilder& graph, const CascadeUpsampleConfig& cfg);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_GRAPH_HPP
