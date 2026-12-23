#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_CLIMATE_GPU_GRAPH_HPP
#define DIAMOND_DOGS_PLANETGEN_CLIMATE_GPU_GRAPH_HPP

#include "ClimateGpuTypes.hpp"

namespace loom
{
class GraphBuilder;
}

namespace planet::climate::gpu
{
/** Imports operator inputs, declares persistent MG/BiCGStab buffers, and builds all solver pass groups. */
void BuildClimateSolverGraph(loom::GraphBuilder& graph,
                             const ClimateGpuGraphConfig& config,
                             ClimateGpuGraphLayout& out_layout);
}

#endif // !DIAMOND_DOGS_PLANETGEN_CLIMATE_GPU_GRAPH_HPP
