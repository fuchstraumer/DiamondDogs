#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SOLVER_GPU_BICG_STAB_RUNNER_HPP
#define DIAMOND_DOGS_PLANETGEN_SOLVER_GPU_BICG_STAB_RUNNER_HPP

#include "GpuSolverTypes.hpp"
#include "LoomKeys.hpp"
#include <cstdint>
#include <optional>
#include <span>

class ResourceContext;

namespace loom
{
class Graph;
}

namespace planet::solver
{
struct GpuSolverRunnerCallbacks
{
    void* UserData;

    // Fires `group` and waits until submitted. Returns false on failure.
    bool (*TickGroup)(void* user_data, loom::PassGroupKey group);

    // Reads back `dst.size()` floats from the solver's BicgScalars buffer. Returns false on failure.
    bool (*ReadBicgScalars)(void* user_data, std::span<float> dst);

    // Optional callback invoked after BicgInitGroup (iteration == 0) and after each BicgIterGroup
    // (1-based `iteration`). May be nullptr. Returns false on failure.
    bool (*OnIterationComplete)(void* user_data, int32_t iteration, double rel_residual);
};

/** Fires `group` on `graph`, ticks `resources` until submitted, and verifies every pass in the group ran. */
[[nodiscard]] bool TickLoomPassGroup(loom::Graph& graph,
                                     ResourceContext& resources,
                                     loom::PassGroupKey group,
                                     uint64_t timeout_ns);

/** Drives setup, preconditioned BiCGStab iterations, periodic restarts, and optional Dekker refinement. */
[[nodiscard]] bool RunGpuBicgStab(const GpuSolverConfig& config,
                                  const GpuBicgGroupKeys& groups,
                                  std::optional<loom::PassGroupKey> setup_group,
                                  bool run_setup,
                                  const GpuSolverRunnerCallbacks& callbacks,
                                  GpuSolverStats& out_stats);
}

#endif // !DIAMOND_DOGS_PLANETGEN_SOLVER_GPU_BICG_STAB_RUNNER_HPP
