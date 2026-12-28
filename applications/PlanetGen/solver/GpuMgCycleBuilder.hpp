#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SOLVER_GPU_MG_CYCLE_BUILDER_HPP
#define DIAMOND_DOGS_PLANETGEN_SOLVER_GPU_MG_CYCLE_BUILDER_HPP

#include "GpuSolverTypes.hpp"
#include <string_view>

namespace loom
{
class GraphBuilder;
class SequenceBuilder;
}

namespace planet::solver
{
/** Emits one multigrid V-cycle or W-cycle preconditioner pass sequence into `seq`. */
void BuildGpuMgCycle(loom::GraphBuilder& graph,
                     loom::SequenceBuilder& seq,
                     const GpuSolverConfig& config,
                     const GpuSolverHooks& hooks,
                     std::string_view key_prefix,
                     std::string_view tag);
}

#endif // !DIAMOND_DOGS_PLANETGEN_SOLVER_GPU_MG_CYCLE_BUILDER_HPP
