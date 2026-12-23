#include "ClimateGpuOps.hpp"
#include "Declarations.hpp"
#include "GraphBuilder.hpp"
#include "Iteration.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "SequenceBuilder.hpp"
#include "ShaderLibrary.host.hpp"
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <string_view>

namespace planet::climate::gpu
{
namespace
{
    namespace sc = planet_climate_shaders::ClimateSphere;

    using ClimateUniformsHost = planet_climate_shaders::ClimateSolverUniforms<
        planet_climate_shaders::CookProfile::Spirv,
        ::lodestone::LayoutRule::Std140>;
    using ClimateDotFinishParams = sc::ClimateDotFinishCS::Params<planet_climate_shaders::CookProfile::Spirv>;
    using ClimateBicgScalarsParams = sc::ClimateBicgScalarsCS::Params<planet_climate_shaders::CookProfile::Spirv>;

    static_assert(sizeof(ClimateGpuUniforms) == sizeof(ClimateUniformsHost));

    constexpr loom::RunPolicy k_Trigger = loom::RunPolicy::OnTrigger;
    constexpr loom::QueueAffinity k_Queue = loom::QueueAffinity::Graphics;

    void AddClimateDispatch(loom::SequenceBuilder& seq,
                            loom::PassKey pass_key,
                            std::string_view entry,
                            std::span<const std::string_view> bindings,
                            int32_t threads);
    void AddClimateDotFinish(loom::SequenceBuilder& seq,
                             loom::PassKey finish_key,
                             uint32_t partial_count,
                             uint32_t slot);
    void AddClimateBicgScalars(loom::SequenceBuilder& seq, loom::PassKey pass_key, uint32_t mode);

    void ScalarSetLevel(void* user_data, loom::SequenceBuilder& seq, int32_t level);
    void ScalarEmitApplyOp(void* user_data,
                           loom::GraphBuilder& graph,
                           loom::SequenceBuilder& seq,
                           std::string_view pass_prefix,
                           loom::ResourceKey<loom::Buffer> x,
                           loom::ResourceKey<loom::Buffer> y);
    void ScalarEmitInitResidual(void* user_data,
                                loom::GraphBuilder& graph,
                                loom::SequenceBuilder& seq,
                                std::string_view pass_prefix,
                                loom::ResourceKey<loom::Buffer> b,
                                loom::ResourceKey<loom::Buffer> x,
                                loom::ResourceKey<loom::Buffer> r);
    void ScalarEmitVecCopy(void* user_data,
                           loom::SequenceBuilder& seq,
                           loom::PassKey pass_key,
                           loom::ResourceKey<loom::Buffer> src,
                           loom::ResourceKey<loom::Buffer> dst,
                           int32_t cells);
    void ScalarEmitVecZero(void* user_data,
                           loom::SequenceBuilder& seq,
                           loom::PassKey pass_key,
                           loom::ResourceKey<loom::Buffer> vec,
                           int32_t cells);
    void ScalarEmitDotProduct(void* user_data,
                              loom::SequenceBuilder& seq,
                              loom::PassKey partial_key,
                              loom::PassKey finish_key,
                              loom::ResourceKey<loom::Buffer> a,
                              loom::ResourceKey<loom::Buffer> b,
                              uint32_t slot);
    void ScalarEmitBicgScalars(void* user_data,
                               loom::SequenceBuilder& seq,
                               loom::PassKey pass_key,
                               uint32_t mode);
    void ScalarEmitBicgUpdateP(void* user_data, loom::SequenceBuilder& seq, loom::PassKey pass_key);
    void ScalarEmitBicgUpdateS(void* user_data, loom::SequenceBuilder& seq, loom::PassKey pass_key);
    void ScalarEmitBicgUpdateXR(void* user_data, loom::SequenceBuilder& seq, loom::PassKey pass_key);
    void ScalarEmitMgZeroX(void* user_data, loom::SequenceBuilder& seq, loom::PassKey pass_key, int32_t level);
    void ScalarEmitMgPreSmooth(void* user_data,
                               loom::SequenceBuilder& seq,
                               loom::PassKey pass_key,
                               int32_t level,
                               int32_t sweeps);
    void ScalarEmitMgPostSmooth(void* user_data,
                                loom::SequenceBuilder& seq,
                                loom::PassKey pass_key,
                               int32_t level,
                               int32_t sweeps);
    void ScalarEmitMgRestrict(void* user_data,
                              loom::SequenceBuilder& seq,
                              loom::PassKey pass_key,
                              int32_t fine_level,
                              int32_t coarse_level);
    void ScalarEmitMgProlongAdd(void* user_data,
                                loom::SequenceBuilder& seq,
                                loom::PassKey pass_key,
                                int32_t fine_level,
                                int32_t coarse_level);
    void ScalarEmitMgCoarsestSolve(void* user_data,
                                   loom::SequenceBuilder& seq,
                                   loom::PassKey pass_key,
                                   int32_t coarsest_level);
    void ScalarEmitRefineResidual(void* user_data,
                                  loom::GraphBuilder& graph,
                                  loom::SequenceBuilder& seq,
                                  std::string_view pass_prefix);
    void ScalarEmitRefineAccumulate(void* user_data,
                                    loom::GraphBuilder& graph,
                                    loom::SequenceBuilder& seq,
                                    std::string_view pass_prefix);
}

planet::solver::GpuBicgBuffers MakeClimateScalarBicgBuffers(const ClimateScalarLevelKeys& top_level) noexcept
{
    return planet::solver::GpuBicgBuffers
    {
        .X = ClimateScalarBiXKey,
        .B = ClimateScalarBiBKey,
        .R = ClimateScalarBiRKey,
        .R0 = ClimateScalarBiR0Key,
        .P = ClimateScalarBiPKey,
        .V = ClimateScalarBiVKey,
        .S = ClimateScalarBiSKey,
        .T = ClimateScalarBiTKey,
        .Ph = ClimateScalarBiPhKey,
        .Sh = ClimateScalarBiShKey,
        .TopMgX = top_level.MgX,
        .TopMgB = top_level.MgB,
    };
}

planet::solver::GpuBicgGroupKeys MakeClimateScalarGroupKeys() noexcept
{
    return planet::solver::GpuBicgGroupKeys
    {
        .KeyPrefix = k_ClimateScalarKeyPrefix,
        .InitGroup = ClimateScalarBicgInitGroup,
        .IterGroup = ClimateScalarBicgIterGroup,
        .RefineInitGroup = ClimateScalarRefineInitGroup,
        .RefineAccumGroup = ClimateScalarRefineAccumGroup,
    };
}

planet::solver::GpuSolverHooks MakeClimateScalarHooks(ClimateScalarHookContext& ctx) noexcept
{
    return planet::solver::GpuSolverHooks
    {
        .UserData = &ctx,
        .SetLevel = ScalarSetLevel,
        .EmitApplyOp = ScalarEmitApplyOp,
        .EmitInitResidual = ScalarEmitInitResidual,
        .EmitVecCopy = ScalarEmitVecCopy,
        .EmitVecZero = ScalarEmitVecZero,
        .EmitDotProduct = ScalarEmitDotProduct,
        .EmitBicgScalars = ScalarEmitBicgScalars,
        .EmitBicgUpdateP = ScalarEmitBicgUpdateP,
        .EmitBicgUpdateS = ScalarEmitBicgUpdateS,
        .EmitBicgUpdateXR = ScalarEmitBicgUpdateXR,
        .EmitMgZeroX = ScalarEmitMgZeroX,
        .EmitMgPreSmooth = ScalarEmitMgPreSmooth,
        .EmitMgPostSmooth = ScalarEmitMgPostSmooth,
        .EmitMgResidual = nullptr,
        .EmitMgRestrict = ScalarEmitMgRestrict,
        .EmitMgProlongAdd = ScalarEmitMgProlongAdd,
        .EmitMgCoarsestSolve = ScalarEmitMgCoarsestSolve,
        .EmitMgDebugCopy = nullptr,
        .EmitRefineResidual = ScalarEmitRefineResidual,
        .EmitRefineAccumulate = ScalarEmitRefineAccumulate,
    };
}

void BuildClimateScalarSetupGroup(loom::GraphBuilder& graph,
                                  loom::SequenceBuilder& seq,
                                  const ClimateScalarHookContext& ctx)
{
    loom::PassGroupScope scope = seq.OpenGroup(ClimateScalarSetupGroup);
    const ClimateGpuGraphConfig& cfg = *ctx.Config;

    seq.SetBindPrefix(ctx.Levels[0].Prefix);

    if (cfg.LevelCount > 1)
    {
        AddClimateDispatch(seq,
                           loom::PassKey::FromName(graph, "Climate.S.SetupPackL0"),
                           "ScalarPackHalfCS",
                           sc::ScalarPackHalfCS::Bindings,
                           cfg.LevelCells[0]);
    }

    for (int32_t level = 1; level < cfg.LevelCount; ++level)
    {
        const ClimateScalarLevelKeys& fine = ctx.Levels[static_cast<size_t>(level - 1)];
        const ClimateScalarLevelKeys& coarse = ctx.Levels[static_cast<size_t>(level)];
        const int32_t coarseCells = cfg.LevelCells[static_cast<size_t>(level)];

        seq.SetBindPrefix(coarse.Prefix);
        seq.AddDispatch(loom::PassKey::FromName(graph, std::format("Climate.S.SetupCoarsenL{}", level)),
                        k_Trigger,
                        k_Queue,
                        [fine, coarseCells](loom::DispatchBuilder& pass)
                        {
                            pass.Shader("ClimateSphere", "ScalarCoarsenCS");
                            pass.BindByName(sc::ScalarCoarsenCS::Bindings);
                            pass.Bind("FineScalarDiagIn", fine.Diag);
                            pass.Bind("FineNbr03In", fine.Nbr03);
                            pass.Bind("FineNbr47In", fine.Nbr47);
                            pass.Bind("FineScalarOff03In", fine.Off03);
                            pass.Bind("FineScalarOff47In", fine.Off47);
                            pass.Bind("FineActiveMaskIn", fine.ActiveMask);
                            pass.DispatchThreads(coarseCells, 1, 1);
                        });

        if (level + 1 < cfg.LevelCount)
        {
            AddClimateDispatch(seq,
                               loom::PassKey::FromName(graph, std::format("Climate.S.SetupPackL{}", level)),
                               "ScalarPackHalfCS",
                               sc::ScalarPackHalfCS::Bindings,
                               coarseCells);
        }
    }

    const int32_t coarsest = cfg.LevelCount - 1;
    seq.SetBindPrefix(ctx.Levels[static_cast<size_t>(coarsest)].Prefix);
    AddClimateDispatch(seq,
                       loom::PassKey::FromName(graph, "Climate.S.SetupInvert48"),
                       "ScalarInvert48CS",
                       sc::ScalarInvert48CS::Bindings,
                       k_ClimateDirectThreads);

    seq.SetBindPrefix(ctx.Levels[0].Prefix);
}

namespace
{
    void AddClimateDispatch(loom::SequenceBuilder& seq,
                            loom::PassKey pass_key,
                            std::string_view entry,
                            std::span<const std::string_view> bindings,
                            int32_t threads)
    {
        seq.AddDispatch(pass_key, k_Trigger, k_Queue, [entry, bindings, threads](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", entry);
            pass.BindByName(bindings);
            pass.DispatchThreads(threads, 1, 1);
        });
    }

    void AddClimateDotFinish(loom::SequenceBuilder& seq,
                             loom::PassKey finish_key,
                             uint32_t partial_count,
                             uint32_t slot)
    {
        seq.AddDispatch(finish_key, k_Trigger, k_Queue, [partial_count, slot](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "ClimateDotFinishCS");
            pass.BindByName(sc::ClimateDotFinishCS::Bindings);
            pass.StaticParams(ClimateDotFinishParams{ .partialCount = partial_count, .slot = slot });
            pass.DispatchThreads(k_ClimateReduceThreads, 1, 1);
        });
    }

    void AddClimateBicgScalars(loom::SequenceBuilder& seq, loom::PassKey pass_key, uint32_t mode)
    {
        seq.AddDispatch(pass_key, k_Trigger, k_Queue, [mode](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "ClimateBicgScalarsCS");
            pass.BindByName(sc::ClimateBicgScalarsCS::Bindings);
            pass.StaticParams(ClimateBicgScalarsParams{ .mode = mode });
            pass.DispatchThreads(1, 1, 1);
        });
    }

    void ScalarSetLevel(void* user_data, loom::SequenceBuilder& seq, int32_t level)
    {
        const ClimateScalarHookContext& ctx = *static_cast<const ClimateScalarHookContext*>(user_data);
        seq.SetBindPrefix(ctx.Levels[static_cast<size_t>(level)].Prefix);
    }

    void ScalarEmitApplyOp(void* user_data,
                           loom::GraphBuilder& graph,
                           loom::SequenceBuilder& seq,
                           std::string_view pass_prefix,
                           loom::ResourceKey<loom::Buffer> x,
                           loom::ResourceKey<loom::Buffer> y)
    {
        const ClimateScalarHookContext& ctx = *static_cast<const ClimateScalarHookContext*>(user_data);
        const int32_t cells = ctx.Config->LevelCells[0];
        const loom::PassKey key = loom::PassKey::FromName(graph, std::format("{}Apply", pass_prefix));

        seq.AddDispatch(key, k_Trigger, k_Queue, [x, y, cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "ScalarApplyCS");
            pass.BindByName(sc::ScalarApplyCS::Bindings);
            pass.Bind("ScalarVecSrcIn", x);
            pass.Bind("ScalarVecDstOut", y, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        });
    }

    void ScalarEmitInitResidual(void* user_data,
                                loom::GraphBuilder& graph,
                                loom::SequenceBuilder& seq,
                                std::string_view pass_prefix,
                                loom::ResourceKey<loom::Buffer> b,
                                loom::ResourceKey<loom::Buffer> x,
                                loom::ResourceKey<loom::Buffer> r)
    {
        const ClimateScalarHookContext& ctx = *static_cast<const ClimateScalarHookContext*>(user_data);
        const int32_t cells = ctx.Config->LevelCells[0];
        const loom::PassKey key = loom::PassKey::FromName(graph, std::format("{}Residual", pass_prefix));

        seq.AddDispatch(key, k_Trigger, k_Queue, [b, x, r, cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "ScalarInitResidualCS");
            pass.BindByName(sc::ScalarInitResidualCS::Bindings);
            pass.Bind("ScalarVecSrcIn", b);
            pass.Bind("ScalarBiXIn", x);
            pass.Bind("ScalarBiROut", r, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        });
    }

    void ScalarEmitVecCopy(void* /*user_data*/,
                           loom::SequenceBuilder& seq,
                           loom::PassKey pass_key,
                           loom::ResourceKey<loom::Buffer> src,
                           loom::ResourceKey<loom::Buffer> dst,
                           int32_t cells)
    {
        seq.AddDispatch(pass_key, k_Trigger, k_Queue, [src, dst, cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "ScalarVecCopyCS");
            pass.BindByName(sc::ScalarVecCopyCS::Bindings);
            pass.Bind("ScalarVecSrcIn", src);
            pass.Bind("ScalarVecDstOut", dst, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        });
    }

    void ScalarEmitVecZero(void* /*user_data*/,
                           loom::SequenceBuilder& seq,
                           loom::PassKey pass_key,
                           loom::ResourceKey<loom::Buffer> vec,
                           int32_t cells)
    {
        seq.AddDispatch(pass_key, k_Trigger, k_Queue, [vec, cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "ScalarVecZeroCS");
            pass.BindByName(sc::ScalarVecZeroCS::Bindings);
            pass.Bind("ScalarVecDstOut", vec, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        });
    }

    void ScalarEmitDotProduct(void* user_data,
                              loom::SequenceBuilder& seq,
                              loom::PassKey partial_key,
                              loom::PassKey finish_key,
                              loom::ResourceKey<loom::Buffer> a,
                              loom::ResourceKey<loom::Buffer> b,
                              uint32_t slot)
    {
        const ClimateScalarHookContext& ctx = *static_cast<const ClimateScalarHookContext*>(user_data);
        const int32_t cells = ctx.Config->LevelCells[0];
        const uint32_t partialCount = static_cast<uint32_t>(ctx.Config->PartialCount);

        seq.AddDispatch(partial_key, k_Trigger, k_Queue, [a, b, cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "ScalarDotPartialCS");
            pass.BindByName(sc::ScalarDotPartialCS::Bindings);
            pass.Bind("ScalarDotAIn", a);
            pass.Bind("ScalarDotBIn", b);
            pass.DispatchThreads(cells, 1, 1);
        });
        AddClimateDotFinish(seq, finish_key, partialCount, slot);
    }

    void ScalarEmitBicgScalars(void* /*user_data*/,
                               loom::SequenceBuilder& seq,
                               loom::PassKey pass_key,
                               uint32_t mode)
    {
        AddClimateBicgScalars(seq, pass_key, mode);
    }

    void ScalarEmitBicgUpdateP(void* user_data, loom::SequenceBuilder& seq, loom::PassKey pass_key)
    {
        const ClimateScalarHookContext& ctx = *static_cast<const ClimateScalarHookContext*>(user_data);
        AddClimateDispatch(seq,
                           pass_key,
                           "ScalarBicgUpdatePCS",
                           sc::ScalarBicgUpdatePCS::Bindings,
                           ctx.Config->LevelCells[0]);
    }

    void ScalarEmitBicgUpdateS(void* user_data, loom::SequenceBuilder& seq, loom::PassKey pass_key)
    {
        const ClimateScalarHookContext& ctx = *static_cast<const ClimateScalarHookContext*>(user_data);
        AddClimateDispatch(seq,
                           pass_key,
                           "ScalarBicgUpdateSCS",
                           sc::ScalarBicgUpdateSCS::Bindings,
                           ctx.Config->LevelCells[0]);
    }

    void ScalarEmitBicgUpdateXR(void* user_data, loom::SequenceBuilder& seq, loom::PassKey pass_key)
    {
        const ClimateScalarHookContext& ctx = *static_cast<const ClimateScalarHookContext*>(user_data);
        AddClimateDispatch(seq,
                           pass_key,
                           "ScalarBicgUpdateXRCS",
                           sc::ScalarBicgUpdateXRCS::Bindings,
                           ctx.Config->LevelCells[0]);
    }

    void ScalarEmitMgZeroX(void* user_data, loom::SequenceBuilder& seq, loom::PassKey pass_key, int32_t level)
    {
        const ClimateScalarHookContext& ctx = *static_cast<const ClimateScalarHookContext*>(user_data);
        const ClimateScalarLevelKeys& lv = ctx.Levels[static_cast<size_t>(level)];
        const int32_t cells = ctx.Config->LevelCells[static_cast<size_t>(level)];
        ScalarEmitVecZero(user_data, seq, pass_key, lv.MgX, cells);
    }

    void ScalarEmitMgPreSmooth(void* user_data,
                               loom::SequenceBuilder& seq,
                               loom::PassKey pass_key,
                               int32_t level,
                               int32_t sweeps)
    {
        const ClimateScalarHookContext& ctx = *static_cast<const ClimateScalarHookContext*>(user_data);
        const ClimateScalarLevelKeys& lv = ctx.Levels[static_cast<size_t>(level)];
        const int32_t cells = ctx.Config->LevelCells[static_cast<size_t>(level)];

        const auto preSweep = [lv, cells, sweeps](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
        {
            const int32_t idx = static_cast<int32_t>(iteration.Index);
            const bool dstIsX = ((sweeps - 1 - idx) % 2 == 0);
            const loom::ResourceKey<loom::Buffer> dst = dstIsX ? lv.MgX : lv.MgXScratch;
            const loom::ResourceKey<loom::Buffer> src = dstIsX ? lv.MgXScratch : lv.MgX;

            if (idx == 0)
            {
                pass.Shader("ClimateSphere", "ScalarJacobiZeroCS");
                pass.BindByName(sc::ScalarJacobiZeroCS::Bindings);
                pass.Bind("ScalarVecDstOut", dst, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(cells, 1, 1);
            }
            else
            {
                pass.Shader("ClimateSphere", "ScalarJacobiSweepCS");
                pass.BindByName(sc::ScalarJacobiSweepCS::Bindings);
                pass.Bind("ScalarVecSrcIn", src);
                pass.Bind("ScalarVecDstOut", dst, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(cells, 1, 1);
            }
        };

        seq.AddIterated(pass_key, static_cast<uint32_t>(sweeps), k_Trigger, k_Queue, preSweep);
    }

    void ScalarEmitMgPostSmooth(void* user_data,
                                loom::SequenceBuilder& seq,
                                loom::PassKey pass_key,
                                int32_t level,
                                int32_t sweeps)
    {
        const ClimateScalarHookContext& ctx = *static_cast<const ClimateScalarHookContext*>(user_data);
        const ClimateScalarLevelKeys& lv = ctx.Levels[static_cast<size_t>(level)];
        const int32_t cells = ctx.Config->LevelCells[static_cast<size_t>(level)];
        const uint32_t totalSteps = static_cast<uint32_t>((sweeps % 2 == 0) ? sweeps : (sweeps + 1));

        const auto postSweep = [lv, cells, sweeps](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
        {
            const int32_t idx = static_cast<int32_t>(iteration.Index);

            if (idx == sweeps)
            {
                pass.Shader("ClimateSphere", "ScalarVecCopyCS");
                pass.BindByName(sc::ScalarVecCopyCS::Bindings);
                pass.Bind("ScalarVecSrcIn", lv.MgXScratch);
                pass.Bind("ScalarVecDstOut", lv.MgX, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(cells, 1, 1);
                return;
            }

            const bool dstIsX = (idx % 2 == 1);
            const loom::ResourceKey<loom::Buffer> src = dstIsX ? lv.MgXScratch : lv.MgX;
            const loom::ResourceKey<loom::Buffer> dst = dstIsX ? lv.MgX : lv.MgXScratch;

            pass.Shader("ClimateSphere", "ScalarJacobiSweepCS");
            pass.BindByName(sc::ScalarJacobiSweepCS::Bindings);
            pass.Bind("ScalarVecSrcIn", src);
            pass.Bind("ScalarVecDstOut", dst, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };

        seq.AddIterated(pass_key, totalSteps, k_Trigger, k_Queue, postSweep);
    }

    void ScalarEmitMgRestrict(void* user_data,
                              loom::SequenceBuilder& seq,
                              loom::PassKey pass_key,
                              int32_t fine_level,
                              int32_t coarse_level)
    {
        const ClimateScalarHookContext& ctx = *static_cast<const ClimateScalarHookContext*>(user_data);
        const ClimateScalarLevelKeys& fine = ctx.Levels[static_cast<size_t>(fine_level)];
        const int32_t coarseCells = ctx.Config->LevelCells[static_cast<size_t>(coarse_level)];

        seq.AddDispatch(pass_key, k_Trigger, k_Queue, [fine, coarseCells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "ScalarResRestrictCS");
            pass.BindByName(sc::ScalarResRestrictCS::Bindings);
            pass.Bind("FineScalarDiagIn", fine.Diag);
            pass.Bind("FineNbr03In", fine.Nbr03);
            pass.Bind("FineNbr47In", fine.Nbr47);
            pass.Bind("FineScalarOffHIn", fine.OffH);
            pass.Bind("FineScalarRowScaleIn", fine.RowScale);
            pass.Bind("FineActiveMaskIn", fine.ActiveMask);
            pass.Bind("FineScalarMgBIn", fine.MgB);
            pass.Bind("FineScalarMgXIn", fine.MgX);
            pass.DispatchThreads(coarseCells, 1, 1);
        });
    }

    void ScalarEmitMgProlongAdd(void* user_data,
                                loom::SequenceBuilder& seq,
                                loom::PassKey pass_key,
                                int32_t fine_level,
                                int32_t coarse_level)
    {
        const ClimateScalarHookContext& ctx = *static_cast<const ClimateScalarHookContext*>(user_data);
        const ClimateScalarLevelKeys& fine = ctx.Levels[static_cast<size_t>(fine_level)];
        const ClimateScalarLevelKeys& coarse = ctx.Levels[static_cast<size_t>(coarse_level)];
        const int32_t fineCells = ctx.Config->LevelCells[static_cast<size_t>(fine_level)];

        seq.AddDispatch(pass_key, k_Trigger, k_Queue, [fine, coarse, fineCells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "ScalarProlongAddCS");
            pass.BindByName(sc::ScalarProlongAddCS::Bindings);
            pass.Bind("ScalarVecRW", fine.MgX);
            pass.Bind("CoarseScalarMgXIn", coarse.MgX);
            pass.DispatchThreads(fineCells, 1, 1);
        });
    }

    void ScalarEmitMgCoarsestSolve(void* user_data,
                                   loom::SequenceBuilder& seq,
                                   loom::PassKey pass_key,
                                   int32_t coarsest_level)
    {
        const ClimateScalarHookContext& ctx = *static_cast<const ClimateScalarHookContext*>(user_data);
        const ClimateScalarLevelKeys& coarsest = ctx.Levels[static_cast<size_t>(coarsest_level)];

        seq.AddDispatch(pass_key, k_Trigger, k_Queue, [coarsest](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "ScalarDirect48CS");
            pass.BindByName(sc::ScalarDirect48CS::Bindings);
            pass.Bind("ScalarVecDstOut", coarsest.MgX, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(k_ClimateDirectThreads, 1, 1);
        });
    }

    void ScalarEmitRefineResidual(void* user_data,
                                  loom::GraphBuilder& graph,
                                  loom::SequenceBuilder& seq,
                                  std::string_view pass_prefix)
    {
        const ClimateScalarHookContext& ctx = *static_cast<const ClimateScalarHookContext*>(user_data);
        const int32_t cells = ctx.Config->LevelCells[0];

        seq.AddDispatch(loom::PassKey::FromName(graph, std::format("{}Resid", pass_prefix)),
                        k_Trigger,
                        k_Queue,
                        [cells](loom::DispatchBuilder& pass)
                        {
                            pass.Shader("ClimateSphere", "ScalarRefineResidualCS");
                            pass.BindByName(sc::ScalarRefineResidualCS::Bindings);
                            pass.BindFrameStart("ScalarOuterXIn", ClimateScalarOuterXKey);
                            pass.DispatchThreads(cells, 1, 1);
                        });
        ScalarEmitDotProduct(user_data,
                             seq,
                             loom::PassKey::FromName(graph, std::format("{}DotBBPartial", pass_prefix)),
                             loom::PassKey::FromName(graph, std::format("{}DotBBFinish", pass_prefix)),
                             ClimateScalarOuterBKey,
                             ClimateScalarOuterBKey,
                             planet::solver::k_BicgSlotBB);
        ScalarEmitDotProduct(user_data,
                             seq,
                             loom::PassKey::FromName(graph, std::format("{}DotRRPartial", pass_prefix)),
                             loom::PassKey::FromName(graph, std::format("{}DotRRFinish", pass_prefix)),
                             ClimateScalarBiBKey,
                             ClimateScalarBiBKey,
                             planet::solver::k_BicgSlotRR);
    }

    void ScalarEmitRefineAccumulate(void* user_data,
                                    loom::GraphBuilder& graph,
                                    loom::SequenceBuilder& seq,
                                    std::string_view pass_prefix)
    {
        const ClimateScalarHookContext& ctx = *static_cast<const ClimateScalarHookContext*>(user_data);
        const int32_t cells = ctx.Config->LevelCells[0];

        AddClimateDispatch(seq,
                           loom::PassKey::FromName(graph, std::format("{}Accum", pass_prefix)),
                           "ScalarRefineAccumCS",
                           sc::ScalarRefineAccumCS::Bindings,
                           cells);
        AddClimateDispatch(seq,
                           loom::PassKey::FromName(graph, std::format("{}Resid", pass_prefix)),
                           "ScalarRefineResidualCS",
                           sc::ScalarRefineResidualCS::Bindings,
                           cells);
        ScalarEmitDotProduct(user_data,
                             seq,
                             loom::PassKey::FromName(graph, std::format("{}DotRRPartial", pass_prefix)),
                             loom::PassKey::FromName(graph, std::format("{}DotRRFinish", pass_prefix)),
                             ClimateScalarBiBKey,
                             ClimateScalarBiBKey,
                             planet::solver::k_BicgSlotRR);
    }
}
}
