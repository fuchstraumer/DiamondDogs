#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SOLVER_GPU_BICG_STAB_BUILDER_HPP
#define DIAMOND_DOGS_PLANETGEN_SOLVER_GPU_BICG_STAB_BUILDER_HPP

#include "GpuSolverTypes.hpp"

namespace loom
{
class GraphBuilder;
class SequenceBuilder;
}

namespace planet::solver
{
/** Emits the BiCGStab initialization pass group into `seq`. */
void BuildGpuBicgInitGroup(loom::GraphBuilder& graph,
                           loom::SequenceBuilder& seq,
                           const GpuSolverConfig& config,
                           const GpuSolverHooks& hooks,
                           const GpuBicgBuffers& buffers,
                           const GpuBicgGroupKeys& groups);

/** Emits one preconditioned BiCGStab iteration pass group into `seq`. */
void BuildGpuBicgIterGroup(loom::GraphBuilder& graph,
                           loom::SequenceBuilder& seq,
                           const GpuSolverConfig& config,
                           const GpuSolverHooks& hooks,
                           const GpuBicgBuffers& buffers,
                           const GpuBicgGroupKeys& groups);

/** Emits optional outer Dekker double-float refinement pass groups into `seq`. */
void BuildGpuBicgRefineGroups(loom::GraphBuilder& graph,
                              loom::SequenceBuilder& seq,
                              const GpuSolverHooks& hooks,
                              const GpuBicgGroupKeys& groups);

/** Emits Init, Iter, and any configured Refine pass groups into `seq`. */
void BuildGpuBicgPassGroups(loom::GraphBuilder& graph,
                            loom::SequenceBuilder& seq,
                            const GpuSolverConfig& config,
                            const GpuSolverHooks& hooks,
                            const GpuBicgBuffers& buffers,
                            const GpuBicgGroupKeys& groups);
}

#endif // !DIAMOND_DOGS_PLANETGEN_SOLVER_GPU_BICG_STAB_BUILDER_HPP
