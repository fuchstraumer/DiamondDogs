#include "Declarations.hpp"
#include "GpuMgCycleBuilder.hpp"
#include "GpuSolverTypes.hpp"
#include "Iteration.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "ShaderLibrary.host.hpp"
#include "SphereConstants.hpp"
#include "SphereGraphCommon.hpp"
#include "SphereMgGmres.hpp"
#include "SphereTypes.hpp"
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>

namespace continuum::sphere::detail
{
namespace
{
    // The level whose whole work, with that of the level below it, is one pass (GalBottomCS)
    [[nodiscard]] int32_t BottomLevelOf(const GraphConfig& cfg) noexcept;
    [[nodiscard]] bool HasBottomPass(const GraphConfig& cfg) noexcept;
    void AddSweeps(const MgBuildContext& ctx, loom::PassKey pass_key, int32_t level, int32_t sweeps, uint32_t first_sweep);
    void HookSetLevel(void* user_data, loom::SequenceBuilder& seq, int32_t level);
    void HookEmitMgZeroX(void* user_data,
                         loom::SequenceBuilder& seq,
                         loom::PassKey pass_key,
                         int32_t level);
    void HookEmitMgPreSmooth(void* user_data,
                             loom::SequenceBuilder& seq,
                             loom::PassKey pass_key,
                             int32_t level,
                             int32_t sweeps);
    void HookEmitMgPostSmooth(void* user_data,
                              loom::SequenceBuilder& seq,
                              loom::PassKey pass_key,
                              int32_t level,
                              int32_t sweeps);
    void HookEmitMgResidual(void* user_data,
                            loom::GraphBuilder& graph,
                            loom::SequenceBuilder& seq,
                            std::string_view pass_prefix,
                            int32_t level);
    void HookEmitMgRestrict(void* user_data,
                            loom::SequenceBuilder& seq,
                            loom::PassKey pass_key,
                            int32_t fine_level,
                            int32_t coarse_level);
    void HookEmitMgProlongAdd(void* user_data,
                              loom::SequenceBuilder& seq,
                              loom::PassKey pass_key,
                              int32_t fine_level,
                              int32_t coarse_level);
    void HookEmitMgCoarsestSolve(void* user_data,
                                 loom::SequenceBuilder& seq,
                                 loom::PassKey pass_key,
                                 int32_t coarsest_level);
    void HookEmitMgDebugCopy(void* user_data,
                             loom::GraphBuilder& graph,
                             loom::SequenceBuilder& seq,
                             std::string_view tag,
                             int32_t level,
                             planet::solver::GpuMgDebugPoint point);
}

    // Binds the shader's "<side><root>In" slots (side "Fine" or "Coarse") to "<level prefix><root>" of
    // `level`. BindByName finds no key for these names, so a pass that skips this fails with LM103.
    void BindOtherLevel(const MgBuildContext& ctx,
                        loom::DispatchBuilder& pass,
                        std::span<const std::string_view> names,
                        std::string_view side,
                        const MgLevelKeys& level)
    {
        for (const std::string_view name : names)
        {
            if (!name.starts_with(side) || !name.ends_with("In"))
            {
                continue;
            }

            const std::string_view rootName = name.substr(side.size(), name.size() - side.size() - 2u);
            pass.Bind(name, ctx.RuntimeBufferKey(level.Prefix + std::string(rootName)));
        }
    }

    void AddForcesOf(const MgBuildContext& ctx, loom::PassKey pass_key, loom::ResourceKey<loom::Buffer> vec)
    {
        const int32_t cornerCount = ctx.Cfg.CornerCount;
        const auto forces = [cornerCount, vec](loom::DispatchBuilder& pass)
        {
            EmitCornerForce(pass, cornerCount, vec);
        };
        ctx.Seq.AddDispatch(pass_key, k_Trigger, k_Queue, forces);
    }

    void AddVecCopy(const MgBuildContext& ctx,
                    loom::PassKey pass_key,
                    loom::ResourceKey<loom::Buffer> src,
                    loom::ResourceKey<loom::Buffer> dst,
                    int32_t cells)
    {
        namespace sc = planet_continuum_shaders::ContinuumSphere;
        ctx.Seq.AddDispatch(pass_key, k_Trigger, k_Queue, [src, dst, cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "VecCopyCS");
            pass.BindByName(sc::VecCopyCS::Bindings);
            pass.Bind("VecSrcIn", src);
            pass.Bind("VecDstOut", dst, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        });
    }

    planet::solver::GpuSolverConfig MakeContinuumSolverConfig(const GraphConfig& cfg)
    {
        return planet::solver::GpuSolverConfig
        {
            .LevelCount = HasBottomPass(cfg) ? cfg.LevelCount - 1 : cfg.LevelCount,
            .LevelCells = cfg.LevelCells,
            .PreSweeps = static_cast<int32_t>(k_MgPreSweeps),
            .PostSweeps = static_cast<int32_t>(k_MgPostSweeps),
            .CycleKind = planet::solver::GpuCycleKind::VCycle,
            .WCycleStartLevel = 0,
            .BicgRestartIters = 0,
            .MaxIterations = 0,
            .RelativeTolerance = 0.0,
            .MaxRefinementPasses = 1,
            .VerboseStats = false,
        };
    }

    planet::solver::GpuSolverHooks MakeContinuumSolverHooks(const MgBuildContext& ctx)
    {
        return planet::solver::GpuSolverHooks
        {
            .UserData = const_cast<MgBuildContext*>(&ctx),
            .SetLevel = &HookSetLevel,
            .EmitApplyOp = nullptr,
            .EmitInitResidual = nullptr,
            .EmitVecCopy = nullptr,
            .EmitVecZero = nullptr,
            .EmitDotProduct = nullptr,
            .EmitBicgScalars = nullptr,
            .EmitBicgUpdateP = nullptr,
            .EmitBicgUpdateS = nullptr,
            .EmitBicgUpdateXR = nullptr,
            .EmitMgZeroX = &HookEmitMgZeroX,
            .EmitMgPreSmooth = &HookEmitMgPreSmooth,
            .EmitMgPostSmooth = &HookEmitMgPostSmooth,
            .EmitMgResidual = &HookEmitMgResidual,
            .EmitMgRestrict = &HookEmitMgRestrict,
            .EmitMgProlongAdd = &HookEmitMgProlongAdd,
            .EmitMgCoarsestSolve = &HookEmitMgCoarsestSolve,
            .EmitMgDebugCopy = &HookEmitMgDebugCopy,
            .EmitRefineResidual = nullptr,
            .EmitRefineAccumulate = nullptr,
            .EmitApplyDot1 = nullptr,
            .EmitApplyDot2 = nullptr,
            .EmitBicgUpdatePToMgB = nullptr,
            .EmitBicgUpdateSToMgB = nullptr,
            .EmitBicgUpdateXRDot2 = nullptr,
        };
    }

namespace
{
    int32_t BottomLevelOf(const GraphConfig& cfg) noexcept
    {
        return cfg.LevelCount - 2;
    }

    bool HasBottomPass(const GraphConfig& cfg) noexcept
    {
        // a dump needs the vectors of every level, and the bottom pass keeps its own
        return BottomLevelOf(cfg) > 0 && !cfg.DebugLevelCopies;
    }

    // Block Jacobi sweeps on one level. The first of a pair goes from MgX to MgXMid, the second back.
    // first_sweep: the place of the first one in its pair (k_GalSweepOmegas)
    void AddSweeps(const MgBuildContext& ctx, loom::PassKey pass_key, int32_t level, int32_t sweeps, uint32_t first_sweep)
    {
        namespace sc = planet_continuum_shaders::ContinuumSphere;
        static_assert(k_MgPreSweeps == 2u && k_MgPostSweeps == 2u, "a pair of sweeps starts and ends in MgX");
        const int32_t cells = ctx.CellsOf(level);
        const loom::ResourceKey<loom::Buffer> full = ctx.Level(level).MgX;
        const loom::ResourceKey<loom::Buffer> middle = ctx.Level(level).MgXMid;
        const auto sweep = [=](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
        {
            const uint32_t place = (first_sweep + iteration.Index) % 2u;
            pass.Shader("ContinuumSphere", "GalSweepCS");
            pass.BindByName(sc::GalSweepCS::Bindings);
            pass.Bind("SweepXIn", (place == 0u) ? full : middle);
            pass.Bind("SweepXOut", (place == 0u) ? middle : full, loom::AccessModifier::WriteOnly);
            pass.StaticParams(GalSweepParams{ .omega = k_GalSweepOmegas[place] });
            pass.DispatchThreads(cells * k_GalRowLanes, 1, 1);
        };
        ctx.Seq.AddIterated(pass_key, static_cast<uint32_t>(sweeps), k_Trigger, k_Queue, sweep);
    }

    void HookSetLevel(void* user_data, loom::SequenceBuilder& seq, int32_t level)
    {
        const MgBuildContext* ctx = static_cast<const MgBuildContext*>(user_data);
        seq.SetBindPrefix(ctx->Level(level).Prefix);
    }

    void HookEmitMgZeroX(void* user_data,
                         loom::SequenceBuilder& seq,
                         loom::PassKey pass_key,
                         int32_t level)
    {
        namespace sc = planet_continuum_shaders::ContinuumSphere;
        const MgBuildContext* ctx = static_cast<const MgBuildContext*>(user_data);
        const int32_t cells = ctx->CellsOf(level);

        // The first pre-sweep starts from zero, so it takes the place of the pass that writes the zeros.
        const loom::ResourceKey<loom::Buffer> middle = ctx->Level(level).MgXMid;
        const auto firstSweep = [cells, middle](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "GalFirstSweepCS");
            pass.BindByName(sc::GalFirstSweepCS::Bindings);
            pass.Bind("SweepXOut", middle, loom::AccessModifier::WriteOnly);
            pass.StaticParams(GalFirstSweepParams{ .omega = k_GalSweepOmegas[0] });
            pass.DispatchThreads(cells, 1, 1);
        };
        seq.AddDispatch(pass_key, k_Trigger, k_Queue, firstSweep);
    }

    void HookEmitMgPreSmooth(void* user_data,
                             loom::SequenceBuilder& seq,
                             loom::PassKey pass_key,
                             int32_t level,
                             int32_t sweeps)
    {
        static_assert(k_MgPreSweeps > 1u, "HookEmitMgZeroX does the first sweep");
        const MgBuildContext* ctx = static_cast<const MgBuildContext*>(user_data);
        (void)seq;
        AddSweeps(*ctx, pass_key, level, sweeps - 1, 1u);
    }

    void HookEmitMgPostSmooth(void* user_data,
                              loom::SequenceBuilder& seq,
                              loom::PassKey pass_key,
                              int32_t level,
                              int32_t sweeps)
    {
        const MgBuildContext* ctx = static_cast<const MgBuildContext*>(user_data);
        (void)seq;
        AddSweeps(*ctx, pass_key, level, sweeps, 0u);
    }

    void HookEmitMgResidual(void* user_data,
                            loom::GraphBuilder& graph,
                            loom::SequenceBuilder& seq,
                            std::string_view pass_prefix,
                            int32_t level)
    {
        namespace sc = planet_continuum_shaders::ContinuumSphere;
        const MgBuildContext* ctx = static_cast<const MgBuildContext*>(user_data);
        const int32_t cells = ctx->CellsOf(level);

        const loom::ResourceKey<loom::Buffer> full = ctx->Level(level).MgX;
        const auto residual = [cells, full](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "GalResidualCS");
            pass.BindByName(sc::GalResidualCS::Bindings);
            pass.Bind("SweepXIn", full);
            pass.DispatchThreads(cells * k_GalRowLanes, 1, 1);
        };
        seq.AddDispatch(loom::PassKey::FromName(graph, std::format("{}Residual", pass_prefix)), k_Trigger, k_Queue, residual);
    }

    void HookEmitMgRestrict(void* user_data,
                            loom::SequenceBuilder& seq,
                            loom::PassKey pass_key,
                            int32_t fine_level,
                            int32_t coarse_level)
    {
        namespace sc = planet_continuum_shaders::ContinuumSphere;
        const MgBuildContext* ctx = static_cast<const MgBuildContext*>(user_data);

        // GalBottomCS does its own
        if (HasBottomPass(ctx->Cfg) && coarse_level == BottomLevelOf(ctx->Cfg))
        {
            return;
        }

        const MgLevelKeys& fine = ctx->Level(fine_level);
        const int32_t coarseCells = ctx->CellsOf(coarse_level);

        const auto restrictPass = [ctx, fine, coarseCells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "MgRestrictCS");
            pass.BindByName(sc::MgRestrictCS::Bindings);
            BindOtherLevel(*ctx, pass, sc::MgRestrictCS::Bindings, "Fine", fine);
            pass.DispatchThreads(coarseCells, 1, 1);
        };
        seq.AddDispatch(pass_key, k_Trigger, k_Queue, restrictPass);
    }

    void HookEmitMgProlongAdd(void* user_data,
                              loom::SequenceBuilder& seq,
                              loom::PassKey pass_key,
                              int32_t fine_level,
                              int32_t coarse_level)
    {
        namespace sc = planet_continuum_shaders::ContinuumSphere;
        const MgBuildContext* ctx = static_cast<const MgBuildContext*>(user_data);
        const MgLevelKeys& coarse = ctx->Level(coarse_level);
        const int32_t cells = ctx->CellsOf(fine_level);

        const auto prolongPass = [ctx, coarse, cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "MgProlongAddCS");
            pass.BindByName(sc::MgProlongAddCS::Bindings);
            BindOtherLevel(*ctx, pass, sc::MgProlongAddCS::Bindings, "Coarse", coarse);
            pass.DispatchThreads(cells, 1, 1);
        };
        seq.AddDispatch(pass_key, k_Trigger, k_Queue, prolongPass);
    }

    void HookEmitMgCoarsestSolve(void* user_data,
                                 loom::SequenceBuilder& seq,
                                 loom::PassKey pass_key,
                                 int32_t coarsest_level)
    {
        namespace sc = planet_continuum_shaders::ContinuumSphere;
        const MgBuildContext* ctx = static_cast<const MgBuildContext*>(user_data);

        if (!HasBottomPass(ctx->Cfg))
        {
            AddSphereDispatch(seq, pass_key, "GalDirectCS", sc::GalDirectCS::Bindings, k_GalDirectThreads);
            return;
        }

        const MgLevelKeys& fine = ctx->Level(coarsest_level - 1);
        const MgLevelKeys& coarse = ctx->Level(coarsest_level + 1);
        const auto bottom = [ctx, fine, coarse](loom::DispatchBuilder& pass)
        {
            const GalBottomParams params
            {
                .firstOmega = k_GalSweepOmegas[0],
                .secondOmega = k_GalSweepOmegas[1],
            };
            pass.Shader("ContinuumSphere", "GalBottomCS");
            pass.BindByName(sc::GalBottomCS::Bindings);
            BindOtherLevel(*ctx, pass, sc::GalBottomCS::Bindings, "Fine", fine);
            BindOtherLevel(*ctx, pass, sc::GalBottomCS::Bindings, "Coarse", coarse);
            pass.StaticParams(params);
            pass.DispatchThreads(k_GalBottomThreads, 1, 1);
        };
        seq.AddDispatch(pass_key, k_Trigger, k_Queue, bottom);
    }

    void HookEmitMgDebugCopy(void* user_data,
                             loom::GraphBuilder& graph,
                             loom::SequenceBuilder& seq,
                             std::string_view tag,
                             int32_t level,
                             planet::solver::GpuMgDebugPoint point)
    {
        const MgBuildContext* ctx = static_cast<const MgBuildContext*>(user_data);
        (void)seq;

        if (ctx->DebugKeys.empty() || tag != "VcB" || level != k_DebugCopyLevel)
        {
            return;
        }

        const std::string at = std::format("Sphere.{}L{}", tag, level);
        const MgLevelKeys& fine = ctx->Level(level);
        const int32_t cells = ctx->CellsOf(level);

        switch (point)
        {
        case planet::solver::GpuMgDebugPoint::InB:
            AddVecCopy(*ctx, loom::PassKey::FromName(graph, at + "DbgInB"), fine.MgB, ctx->DebugKeys[0u], cells);
            break;
        case planet::solver::GpuMgDebugPoint::AfterZeroX:
            AddVecCopy(*ctx, loom::PassKey::FromName(graph, at + "DbgAfterZeroX"), fine.MgX, ctx->DebugKeys[1u], cells);
            break;
        case planet::solver::GpuMgDebugPoint::AfterPreX:
            AddVecCopy(*ctx, loom::PassKey::FromName(graph, at + "DbgAfterPreX"), fine.MgX, ctx->DebugKeys[2u], cells);
            break;
        case planet::solver::GpuMgDebugPoint::AfterResidualR:
            AddVecCopy(*ctx, loom::PassKey::FromName(graph, at + "DbgAfterResidualR"), fine.MgR, ctx->DebugKeys[3u], cells);
            break;
        case planet::solver::GpuMgDebugPoint::AfterRestrictCoarseB:
            AddVecCopy(*ctx,
                       loom::PassKey::FromName(graph, at + "DbgAfterRestrictCoarseB"),
                       ctx->Level(level + 1).MgB,
                       ctx->DebugKeys[4u],
                       ctx->CellsOf(level + 1));
            break;
        case planet::solver::GpuMgDebugPoint::Invalid:
            break;
        }
    }
}
}
