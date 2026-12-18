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
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_GRAPH_HPP
