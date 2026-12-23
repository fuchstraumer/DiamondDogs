#include "GpuBicgStabRunner.hpp"
#include "CompiledGraph.hpp"
#include "FramePlan.hpp"
#include "LoomGraph.hpp"
#include "ResourceContext.hpp"
#include "ResourceTypes.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <print>
#include <span>
#include <thread>

namespace planet::solver
{
namespace
{
    constexpr double k_NormSqFloor = 1e-30;
    constexpr double k_RefineInnerMinTol = 1e-5;
    constexpr double k_RefineInnerMaxTol = 1e-3;
    constexpr double k_RefineInnerSafetyFactor = 0.1;
    constexpr double k_DefaultTickDtSec = 1.0 / 60.0;
    constexpr int32_t k_MaxBatchedBicgIters = 4;
    constexpr int32_t k_MidBatchedBicgIters = 2;
    constexpr double k_FarBatchTolMult = 15.0;
    constexpr double k_NearBatchTolMult = 3.0;

    [[nodiscard]] bool HandleTickSubmitted(const loom::Graph& graph,
                                           loom::PassGroupKey group,
                                           int32_t ran,
                                           int32_t expected_ran);
    [[nodiscard]] bool WaitForGraphFrameSlot(loom::Graph& graph, uint64_t timeout_ns);
    [[nodiscard]] double ElapsedMs(std::chrono::steady_clock::time_point start_time);
    [[nodiscard]] double ComputeRelativeResidual(std::span<const float> scalars, double b_norm);
    [[nodiscard]] bool RunInnerBicgLoop(const GpuSolverConfig& config,
                                        const GpuBicgGroupKeys& groups,
                                        const GpuSolverRunnerCallbacks& callbacks,
                                        double target_tol,
                                        int32_t max_iters,
                                        bool notify_callbacks,
                                        int32_t& io_total_iters,
                                        double& out_init_resid,
                                        double& out_final_resid);
    [[nodiscard]] bool RunRefinementLoop(const GpuSolverConfig& config,
                                         const GpuBicgGroupKeys& groups,
                                         const GpuSolverRunnerCallbacks& callbacks,
                                         GpuSolverStats& io_stats);
}

bool TickLoomPassGroup(loom::Graph& graph,
                       ResourceContext& resources,
                       loom::PassGroupKey group,
                       uint64_t timeout_ns)
{
    const std::optional<std::span<const int32_t>> triggerSet = graph.Compiled().TriggerSetOf(group.ToRef());
    const int32_t expectedRan = triggerSet.has_value() ? static_cast<int32_t>(triggerSet->size()) : 0;

    if (!graph.Trigger(group))
    {
        std::println(stderr, "planet_gpu_solver: Trigger('{}') failed", group.Name);
        return false;
    }

    const std::chrono::steady_clock::time_point deadline =
        std::chrono::steady_clock::now() + std::chrono::nanoseconds(timeout_ns);

    while (std::chrono::steady_clock::now() < deadline)
    {
        const ConsumerTimelineValue pending{ graph.Timeline(), graph.PendingValue() };
        resources.Tick(std::span{ &pending, 1u });

        const loom::TickResult result = graph.Tick(std::chrono::duration<double>{ k_DefaultTickDtSec });

        switch (result.Status)
        {
        case loom::TickStatus::Submitted:
            return HandleTickSubmitted(graph, group, result.Ran, expectedRan);
        case loom::TickStatus::NoFrameSlot:
            if (!WaitForGraphFrameSlot(graph, timeout_ns))
            {
                return false;
            }

            break;
        case loom::TickStatus::NothingToRun:
            std::this_thread::yield();
            break;
        case loom::TickStatus::Invalid:
            [[fallthrough]];
        case loom::TickStatus::TargetNotReady:
            [[fallthrough]];
        case loom::TickStatus::Failed:
            std::println(stderr, "planet_gpu_solver: Tick('{}') failed", group.Name);
            return false;
        }
    }

    std::println(stderr, "planet_gpu_solver: Tick('{}') timed out", group.Name);
    return false;
}

bool RunGpuBicgStab(const GpuSolverConfig& config,
                    const GpuBicgGroupKeys& groups,
                    std::optional<loom::PassGroupKey> setup_group,
                    bool run_setup,
                    const GpuSolverRunnerCallbacks& callbacks,
                    GpuSolverStats& out_stats)
{
    out_stats = GpuSolverStats
    {
        .Converged = false,
        .Iterations = 0,
        .RefinementPasses = 0,
        .InitRelResidual = 1.0,
        .TrueRelResidual = 1.0,
        .SetupMs = 0.0,
        .SolveMs = 0.0,
    };

    if (run_setup && setup_group.has_value())
    {
        const std::chrono::steady_clock::time_point setupStart = std::chrono::steady_clock::now();

        if (!callbacks.TickGroup(callbacks.UserData, *setup_group))
        {
            return false;
        }

        out_stats.SetupMs = ElapsedMs(setupStart);
    }

    const std::chrono::steady_clock::time_point solveStart = std::chrono::steady_clock::now();
    const bool useRefinement =
        (config.MaxRefinementPasses > 1)
        && groups.RefineInitGroup.has_value()
        && groups.RefineAccumGroup.has_value();

    bool ok = false;

    if (useRefinement)
    {
        ok = RunRefinementLoop(config, groups, callbacks, out_stats);
    }
    else
    {
        int32_t totalIters = 0;
        double initResid = 1.0;
        double finalResid = 1.0;
        ok = RunInnerBicgLoop(config,
                              groups,
                              callbacks,
                              config.RelativeTolerance,
                              config.MaxIterations,
                              true,
                              totalIters,
                              initResid,
                              finalResid);
        out_stats.Iterations = totalIters;
        out_stats.RefinementPasses = 1;
        out_stats.InitRelResidual = initResid;
        out_stats.TrueRelResidual = finalResid;
        out_stats.Converged = (finalResid <= config.RelativeTolerance);
    }

    out_stats.SolveMs = ElapsedMs(solveStart);

    if (ok && config.VerboseStats)
    {
        std::println("planet_gpu_solver: converged={} iters={} refine={} init_res={:.3e} true_res={:.3e} "
                     "setup_ms={:.2f} solve_ms={:.2f}",
                     out_stats.Converged,
                     out_stats.Iterations,
                     out_stats.RefinementPasses,
                     out_stats.InitRelResidual,
                     out_stats.TrueRelResidual,
                     out_stats.SetupMs,
                     out_stats.SolveMs);
    }

    return ok;
}

namespace
{
    bool HandleTickSubmitted(const loom::Graph& graph,
                             loom::PassGroupKey group,
                             int32_t ran,
                             int32_t expected_ran)
    {
        if (ran != expected_ran)
        {
            std::println(stderr,
                         "planet_gpu_solver: '{}' ran {} of {} pass(es):\n{}",
                         group.Name,
                         ran,
                         expected_ran,
                         graph.ExplainLastTick());
            return false;
        }

        return true;
    }

    bool WaitForGraphFrameSlot(loom::Graph& graph, uint64_t timeout_ns)
    {
        if (!graph.WaitForFrameSlot(std::chrono::nanoseconds(timeout_ns)))
        {
            std::println(stderr, "planet_gpu_solver: frame slot timeout");
            return false;
        }

        return true;
    }

    double ElapsedMs(std::chrono::steady_clock::time_point start_time)
    {
        const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
        const std::chrono::duration<double, std::milli> diff = now - start_time;
        return diff.count();
    }

    double ComputeRelativeResidual(std::span<const float> scalars, double b_norm)
    {
        const double rr = std::max(static_cast<double>(scalars[k_BicgSlotRR]), 0.0);
        return std::sqrt(rr) / b_norm;
    }

    bool RunInnerBicgLoop(const GpuSolverConfig& config,
                          const GpuBicgGroupKeys& groups,
                          const GpuSolverRunnerCallbacks& callbacks,
                          double target_tol,
                          int32_t max_iters,
                          bool notify_callbacks,
                          int32_t& io_total_iters,
                          double& out_init_resid,
                          double& out_final_resid)
    {
        if (!callbacks.TickGroup(callbacks.UserData, groups.InitGroup))
        {
            return false;
        }

        std::array<float, k_BicgScalarCount> scalars{};

        if (!callbacks.ReadBicgScalars(callbacks.UserData, scalars))
        {
            return false;
        }

        const double bNorm = std::sqrt(std::max(static_cast<double>(scalars[k_BicgSlotBB]), k_NormSqFloor));
        double relResid = ComputeRelativeResidual(scalars, bNorm);
        out_init_resid = relResid;

        if (notify_callbacks && callbacks.OnIterationComplete != nullptr)
        {
            if (!callbacks.OnIterationComplete(callbacks.UserData, 0, relResid))
            {
                return false;
            }
        }

        int32_t innerIters = 0;
        const bool allowBatch = !(notify_callbacks && callbacks.OnIterationComplete != nullptr);

        while (!(relResid <= target_tol) && innerIters < max_iters)
        {
            if (config.BicgRestartIters > 0 && innerIters > 0 && (innerIters % config.BicgRestartIters) == 0)
            {
                if (!callbacks.TickGroup(callbacks.UserData, groups.InitGroup))
                {
                    return false;
                }
            }

            int32_t batchSize = 1;

            if (allowBatch)
            {
                if (relResid > target_tol * k_FarBatchTolMult)
                {
                    batchSize = k_MaxBatchedBicgIters;
                }
                else if (relResid > target_tol * k_NearBatchTolMult)
                {
                    batchSize = k_MidBatchedBicgIters;
                }

                batchSize = std::min(batchSize, max_iters - innerIters);

                if (config.BicgRestartIters > 0)
                {
                    const int32_t toRestart = config.BicgRestartIters - (innerIters % config.BicgRestartIters);
                    batchSize = std::min(batchSize, toRestart);
                }
            }

            for (int32_t step = 0; step < batchSize; ++step)
            {
                if (!callbacks.TickGroup(callbacks.UserData, groups.IterGroup))
                {
                    return false;
                }

                ++innerIters;
                ++io_total_iters;
            }

            if (!callbacks.ReadBicgScalars(callbacks.UserData, scalars))
            {
                return false;
            }

            relResid = ComputeRelativeResidual(scalars, bNorm);

            if (notify_callbacks && callbacks.OnIterationComplete != nullptr)
            {
                if (!callbacks.OnIterationComplete(callbacks.UserData, io_total_iters, relResid))
                {
                    return false;
                }
            }
        }

        out_final_resid = relResid;
        return true;
    }

    bool RunRefinementLoop(const GpuSolverConfig& config,
                           const GpuBicgGroupKeys& groups,
                           const GpuSolverRunnerCallbacks& callbacks,
                           GpuSolverStats& io_stats)
    {
        std::array<float, k_BicgScalarCount> scalars{};
        double outerBNorm = 1.0;
        double outerRelResid = 1.0;
        int32_t totalIters = 0;

        for (int32_t pass = 0; pass < config.MaxRefinementPasses; ++pass)
        {
            if (!callbacks.TickGroup(callbacks.UserData, *groups.RefineInitGroup))
            {
                return false;
            }

            if (!callbacks.ReadBicgScalars(callbacks.UserData, scalars))
            {
                return false;
            }

            if (pass == 0)
            {
                outerBNorm = std::sqrt(std::max(static_cast<double>(scalars[k_BicgSlotBB]), k_NormSqFloor));
                outerRelResid = ComputeRelativeResidual(scalars, outerBNorm);
                io_stats.InitRelResidual = outerRelResid;

                if (outerRelResid <= config.RelativeTolerance)
                {
                    io_stats.RefinementPasses = 1;
                    io_stats.TrueRelResidual = outerRelResid;
                    io_stats.Converged = true;
                    return true;
                }
            }

            const double desiredReduction =
                (config.RelativeTolerance / std::max(outerRelResid, k_NormSqFloor)) * k_RefineInnerSafetyFactor;
            const double innerTol = std::clamp(desiredReduction, k_RefineInnerMinTol, k_RefineInnerMaxTol);
            const int32_t remainingIters = config.MaxIterations - totalIters;
            double innerInitResid = 1.0;
            double innerFinalResid = 1.0;

            if (!RunInnerBicgLoop(config,
                                  groups,
                                  callbacks,
                                  innerTol,
                                  remainingIters,
                                  false,
                                  totalIters,
                                  innerInitResid,
                                  innerFinalResid))
            {
                return false;
            }

            if (!callbacks.TickGroup(callbacks.UserData, *groups.RefineAccumGroup))
            {
                return false;
            }

            if (!callbacks.ReadBicgScalars(callbacks.UserData, scalars))
            {
                return false;
            }

            outerRelResid = ComputeRelativeResidual(scalars, outerBNorm);
            io_stats.Iterations = totalIters;
            io_stats.RefinementPasses = pass + 1;
            io_stats.TrueRelResidual = outerRelResid;

            if (outerRelResid <= config.RelativeTolerance || totalIters >= config.MaxIterations)
            {
                io_stats.Converged = (outerRelResid <= config.RelativeTolerance);
                return true;
            }
        }

        io_stats.Converged = (outerRelResid <= config.RelativeTolerance);
        return true;
    }
}
}
