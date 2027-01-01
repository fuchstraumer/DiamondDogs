#include "SphereMgGmres.hpp"
#include "Declarations.hpp"
#include "GpuMgCycleBuilder.hpp"
#include "GpuSolverTypes.hpp"
#include "GraphBuilder.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "SequenceBuilder.hpp"
#include "ShaderLibrary.host.hpp"
#include "SphereConstants.hpp"
#include "SphereGraphCommon.hpp"
#include "SphereTypes.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <span>
#include <string_view>

namespace continuum::sphere
{
namespace
{
    constexpr double k_MinNormSq = 1e-30;
    // Steps to send when the residual did not fall, so that no rate is known
    constexpr int32_t k_BlindSteps = 4;

    [[nodiscard]] double RelativeResidual(std::span<const float> state);
    [[nodiscard]] double AllowedResidual(std::span<const float> state);
    [[nodiscard]] int32_t StepsToSend(double first_residual, double estimate, int32_t steps);
    [[nodiscard]] bool RunSteps(const GmresCalls& calls, int32_t first_batch, double& out_first_residual, GmresStats& io_stats);
}

    bool SolveVelocity(const GmresCalls& calls, int32_t expected_steps, GmresStats& out_stats)
    {
        std::array<float, k_GmresStateCount> state{};
        out_stats = GmresStats{ .Steps = 0, .InitRelResidual = 0.0, .TrueRelResidual = 1.0, .AllowedRelResidual = 0.0, .Powers = {} };

        if (!calls.TickGroup(calls.UserData, GmresStartGroup) || (calls.OnStep != nullptr && !calls.OnStep(calls.UserData, 0)))
        {
            return false;
        }

        int32_t firstBatch = expected_steps;
        bool solved = false;

        while (!solved && out_stats.Steps < k_GmresMaxSteps)
        {
            double before = 0.0;

            if (!RunSteps(calls, firstBatch, before, out_stats))
            {
                return false;
            }

            // the start of a next round also measures the true residual, and leaves the velocity gradient for PostSolveStrainCS
            if (!calls.TickGroup(calls.UserData, GmresEndGroup)
                || !calls.TickGroup(calls.UserData, GmresStartGroup)
                || !calls.ReadScalars(calls.UserData, state))
            {
                return false;
            }

            const double residual = RelativeResidual(state);
            const bool isFirstRound = out_stats.InitRelResidual == 0.0;
            out_stats.InitRelResidual = isFirstRound ? before : out_stats.InitRelResidual;
            out_stats.TrueRelResidual = residual;
            out_stats.AllowedRelResidual = AllowedResidual(state);
            std::ranges::copy(std::span{ state }.subspan(k_GmresSlotPower, out_stats.Powers.size()), out_stats.Powers.begin());
            firstBatch = StepsToSend(before, residual, k_GmresSize);

            // also true when the residual is not a number: the caller then stops the run
            solved = !(residual > out_stats.AllowedRelResidual);
        }

        return true;
    }

namespace
{
    double RelativeResidual(std::span<const float> state)
    {
        const double residualSq = static_cast<double>(state[k_GmresSlotResidualSq]);
        const double forceSq = std::max(static_cast<double>(state[k_GmresSlotForceSq]), k_MinNormSq);
        return std::sqrt(residualSq / forceSq);
    }

    double AllowedResidual(std::span<const float> state)
    {
        const double forceSq = std::max(static_cast<double>(state[k_GmresSlotForceSq]), k_MinNormSq);
        return static_cast<double>(k_SolveTolerance) + (static_cast<double>(state[k_GmresSlotRounding]) / std::sqrt(forceSq));
    }

    // How many more steps the solve needs at the rate so far, rounded down
    int32_t StepsToSend(double first_residual, double estimate, int32_t steps)
    {
        const double rate = std::log(first_residual / estimate) / static_cast<double>(steps);

        if (!(rate > 0.0))
        {
            return k_BlindSteps;
        }

        const double left = std::log(estimate / static_cast<double>(k_SolveTolerance)) / rate;
        return static_cast<int32_t>(std::clamp(left, 1.0, static_cast<double>(k_GmresSize)));
    }

    // Steps until the estimate is below the tolerance or all directions are in use
    bool RunSteps(const GmresCalls& calls, int32_t first_batch, double& out_first_residual, GmresStats& io_stats)
    {
        std::array<float, k_GmresStateCount> state{};
        int32_t steps = 0;
        int32_t batch = first_batch;
        bool done = false;

        while (!done)
        {
            const int32_t sent = (calls.OnStep != nullptr) ? 1 : std::min(batch, k_GmresSize - steps);

            for (int32_t i = 0; i < sent; ++i)
            {
                if (!calls.TickGroup(calls.UserData, GmresStepGroup))
                {
                    return false;
                }
            }

            if (!calls.ReadScalars(calls.UserData, state))
            {
                return false;
            }

            steps = static_cast<int32_t>(state[k_GmresSlotStep]);
            done = state[k_GmresSlotDone] > 0.0f || steps >= k_GmresSize;

            if (calls.OnStep != nullptr && !calls.OnStep(calls.UserData, io_stats.Steps + steps))
            {
                return false;
            }

            out_first_residual = RelativeResidual(state);
            const double forceSq = std::max(static_cast<double>(state[k_GmresSlotForceSq]), k_MinNormSq);
            const double estimate = static_cast<double>(state[k_GmresSlotEstimate]) / std::sqrt(forceSq);
            batch = StepsToSend(out_first_residual, estimate, std::max(steps, 1));
        }

        // a V-cycle that gave nothing still counts, so that the safety stop holds
        io_stats.Steps += std::max(steps, 1);
        return true;
    }
}
}

namespace continuum::sphere::detail
{
namespace
{
    namespace sc = planet_continuum_shaders::ContinuumSphere;

    void AddSum(const MgBuildContext& ctx, loom::PassKey pass_key, uint32_t slot);
    void AddNextVector(const MgBuildContext& ctx, loom::PassKey pass_key);
    void BuildStartGroup(const MgBuildContext& ctx);
    void BuildStepGroup(const MgBuildContext& ctx);
    void BuildEndGroup(const MgBuildContext& ctx);
}

    void BuildSolverPassGroups(loom::GraphBuilder& graph,
                               const GraphConfig& cfg,
                               loom::SequenceBuilder& seq,
                               std::span<const MgLevelKeys> level_keys,
                               std::span<const loom::ResourceKey<loom::Buffer>> debug_keys)
    {
        const MgBuildContext ctx
        {
            .Graph = graph,
            .Cfg = cfg,
            .Seq = seq,
            .LevelKeys = level_keys,
            .DebugKeys = debug_keys,
        };

        BuildMgSetupGroup(ctx);
        BuildStartGroup(ctx);
        BuildStepGroup(ctx);
        BuildEndGroup(ctx);
        seq.SetBindPrefix("Sphere.");
    }

namespace
{
    void AddSum(const MgBuildContext& ctx, loom::PassKey pass_key, uint32_t slot)
    {
        const uint32_t partialCount = static_cast<uint32_t>(ctx.Cfg.PartialCount);
        const auto sum = [partialCount, slot](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "GmresSumCS");
            pass.BindByName(sc::GmresSumCS::Bindings);
            pass.StaticParams(GmresSumParams{ .partialCount = partialCount, .slot = slot });
            pass.DispatchThreads(k_ReduceThreads, 1, 1);
        };
        ctx.Seq.AddDispatch(pass_key, k_Trigger, k_Queue, sum);
    }

    void AddNextVector(const MgBuildContext& ctx, loom::PassKey pass_key)
    {
        const int32_t cells = ctx.Cfg.CellCount;
        const loom::ResourceKey<loom::Buffer> cycleInput = ctx.Level(0).MgB;
        const auto next = [cells, cycleInput](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "GmresNextVectorCS");
            pass.BindByName(sc::GmresNextVectorCS::Bindings);
            pass.Bind("VecDstOut", cycleInput, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };
        ctx.Seq.AddDispatch(pass_key, k_Trigger, k_Queue, next);
    }

    void BuildStartGroup(const MgBuildContext& ctx)
    {
        loom::PassGroupScope scope = ctx.Seq.OpenGroup(GmresStartGroup);
        ctx.SetLevel(0);
        AddForcesOf(ctx, ctx.RuntimePassKey("Sphere.GmresStartGrad"), ctx.RuntimePassKey("Sphere.GmresStartTraction"), VelKey);

        const int32_t cells = ctx.Cfg.CellCount;

        if (ctx.Cfg.Sheet == SheetKind::Corners)
        {
            // not for the operator: PostSolveStrainCS reads the gradient of the last velocity
            ctx.Seq.AddDispatch(ctx.RuntimePassKey("Sphere.GmresStartGrad"), k_Trigger, k_Queue, [cells](loom::DispatchBuilder& pass)
            {
                EmitPtCellGrad(pass, cells, VelKey);
            });
        }

        const int32_t corners = ctx.Cfg.CornerCount;
        const auto power = [corners](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "CornerPowerCS");
            pass.BindByName(sc::CornerPowerCS::Bindings);
            pass.Bind("VelIn", VelKey);
            pass.DispatchThreads(corners, 1, 1);
        };
        ctx.Seq.AddDispatch(ctx.RuntimePassKey("Sphere.GmresStartPower"), k_Trigger, k_Queue, power);
        const auto start = [cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "GmresStartCS");
            pass.BindByName(sc::GmresStartCS::Bindings);
            pass.Bind("OpXIn", VelKey);
            pass.DispatchThreads(cells, 1, 1);
        };
        ctx.Seq.AddDispatch(ctx.RuntimePassKey("Sphere.GmresStart"), k_Trigger, k_Queue, start);

        const uint32_t partialCount = static_cast<uint32_t>(ctx.Cfg.PartialCount);
        const auto finish = [partialCount](loom::DispatchBuilder& pass)
        {
            const GmresStartFinishParams params
            {
                .partialCount = partialCount,
                .tolerance = k_SolveTolerance,
            };
            pass.Shader("ContinuumSphere", "GmresStartFinishCS");
            pass.BindByName(sc::GmresStartFinishCS::Bindings);
            pass.StaticParams(params);
            pass.DispatchThreads(k_ReduceThreads, 1, 1);
        };
        ctx.Seq.AddDispatch(ctx.RuntimePassKey("Sphere.GmresStartFinish"), k_Trigger, k_Queue, finish);
        AddNextVector(ctx, ctx.RuntimePassKey("Sphere.GmresStartVector"));
    }

    void BuildStepGroup(const MgBuildContext& ctx)
    {
        loom::PassGroupScope scope = ctx.Seq.OpenGroup(GmresStepGroup);
        const planet::solver::GpuSolverConfig cycleConfig = MakeContinuumSolverConfig(ctx.Cfg);
        const planet::solver::GpuSolverHooks cycleHooks = MakeContinuumSolverHooks(ctx);
        planet::solver::BuildGpuMgCycle(ctx.Graph, ctx.Seq, cycleConfig, cycleHooks, "Sphere.", "VcB");
        ctx.SetLevel(0);

        const int32_t cells = ctx.Cfg.CellCount;
        AddSphereDispatch(ctx.Seq, ctx.RuntimePassKey("Sphere.GmresToSpace"), "GmresToSpaceCS", sc::GmresToSpaceCS::Bindings, cells);
        AddForcesOf(ctx, ctx.RuntimePassKey("Sphere.GmresGrad"), ctx.RuntimePassKey("Sphere.GmresTraction"), GmresStep3Key);
        const auto apply = [cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "GmresApplyCS");
            pass.BindByName(sc::GmresApplyCS::Bindings);
            pass.Bind("OpXIn", GmresStep3Key);
            pass.DispatchThreads(cells, 1, 1);
        };
        ctx.Seq.AddDispatch(ctx.RuntimePassKey("Sphere.GmresApply"), k_Trigger, k_Queue, apply);
        AddSum(ctx, ctx.RuntimePassKey("Sphere.GmresFirstSum"), k_GmresSlotFirst);
        AddSphereDispatch(ctx.Seq, ctx.RuntimePassKey("Sphere.GmresOrtho"), "GmresOrthoCS", sc::GmresOrthoCS::Bindings, cells);
        AddSum(ctx, ctx.RuntimePassKey("Sphere.GmresSecondSum"), k_GmresSlotSecond);
        AddSphereDispatch(ctx.Seq, ctx.RuntimePassKey("Sphere.GmresTurn"), "GmresTurnCS", sc::GmresTurnCS::Bindings, 1);
        AddNextVector(ctx, ctx.RuntimePassKey("Sphere.GmresNextVector"));
    }

    void BuildEndGroup(const MgBuildContext& ctx)
    {
        loom::PassGroupScope scope = ctx.Seq.OpenGroup(GmresEndGroup);
        ctx.SetLevel(0);
        AddSphereDispatch(ctx.Seq, ctx.RuntimePassKey("Sphere.GmresSolve"), "GmresSolveCS", sc::GmresSolveCS::Bindings, 1);
        AddSphereDispatch(ctx.Seq, ctx.RuntimePassKey("Sphere.GmresUpdate"), "GmresUpdateCS", sc::GmresUpdateCS::Bindings, ctx.Cfg.CellCount);
    }
}
}
