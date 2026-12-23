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

    using ClimateDotFinishParams = sc::ClimateDotFinishCS::Params<planet_climate_shaders::CookProfile::Spirv>;
    using ClimateBicgScalarsParams = sc::ClimateBicgScalarsCS::Params<planet_climate_shaders::CookProfile::Spirv>;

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

    void Block2SetLevel(void* user_data, loom::SequenceBuilder& seq, int32_t level);
    void Block2EmitApplyOp(void* user_data,
                           loom::GraphBuilder& graph,
                           loom::SequenceBuilder& seq,
                           std::string_view pass_prefix,
                           loom::ResourceKey<loom::Buffer> x,
                           loom::ResourceKey<loom::Buffer> y);
    void Block2EmitInitResidual(void* user_data,
                                loom::GraphBuilder& graph,
                                loom::SequenceBuilder& seq,
                                std::string_view pass_prefix,
                                loom::ResourceKey<loom::Buffer> b,
                                loom::ResourceKey<loom::Buffer> x,
                                loom::ResourceKey<loom::Buffer> r);
    void Block2EmitVecCopy(void* user_data,
                           loom::SequenceBuilder& seq,
                           loom::PassKey pass_key,
                           loom::ResourceKey<loom::Buffer> src,
                           loom::ResourceKey<loom::Buffer> dst,
                           int32_t cells);
    void Block2EmitVecZero(void* user_data,
                           loom::SequenceBuilder& seq,
                           loom::PassKey pass_key,
                           loom::ResourceKey<loom::Buffer> vec,
                           int32_t cells);
    void Block2EmitDotProduct(void* user_data,
                              loom::SequenceBuilder& seq,
                              loom::PassKey partial_key,
                              loom::PassKey finish_key,
                              loom::ResourceKey<loom::Buffer> a,
                              loom::ResourceKey<loom::Buffer> b,
                              uint32_t slot);
    void Block2EmitBicgScalars(void* user_data,
                               loom::SequenceBuilder& seq,
                               loom::PassKey pass_key,
                               uint32_t mode);
    void Block2EmitBicgUpdateP(void* user_data, loom::SequenceBuilder& seq, loom::PassKey pass_key);
    void Block2EmitBicgUpdateS(void* user_data, loom::SequenceBuilder& seq, loom::PassKey pass_key);
    void Block2EmitBicgUpdateXR(void* user_data, loom::SequenceBuilder& seq, loom::PassKey pass_key);
    void Block2EmitMgZeroX(void* user_data, loom::SequenceBuilder& seq, loom::PassKey pass_key, int32_t level);
    void Block2EmitMgPreSmooth(void* user_data,
                               loom::SequenceBuilder& seq,
                               loom::PassKey pass_key,
                               int32_t level,
                               int32_t sweeps);
    void Block2EmitMgPostSmooth(void* user_data,
                                loom::SequenceBuilder& seq,
                                loom::PassKey pass_key,
                               int32_t level,
                               int32_t sweeps);
    void Block2EmitMgRestrict(void* user_data,
                              loom::SequenceBuilder& seq,
                              loom::PassKey pass_key,
                              int32_t fine_level,
                              int32_t coarse_level);
    void Block2EmitMgProlongAdd(void* user_data,
                                loom::SequenceBuilder& seq,
                                loom::PassKey pass_key,
                                int32_t fine_level,
                                int32_t coarse_level);
    void Block2EmitMgCoarsestSolve(void* user_data,
                                   loom::SequenceBuilder& seq,
                                   loom::PassKey pass_key,
                                   int32_t coarsest_level);
    void Block2EmitRefineResidual(void* user_data,
                                  loom::GraphBuilder& graph,
                                  loom::SequenceBuilder& seq,
                                  std::string_view pass_prefix);
    void Block2EmitRefineAccumulate(void* user_data,
                                    loom::GraphBuilder& graph,
                                    loom::SequenceBuilder& seq,
                                    std::string_view pass_prefix);
}

planet::solver::GpuBicgBuffers MakeClimateBlock2BicgBuffers(const ClimateBlock2LevelKeys& top_level) noexcept
{
    return planet::solver::GpuBicgBuffers
    {
        .X = ClimateBlock2BiXKey,
        .B = ClimateBlock2BiBKey,
        .R = ClimateBlock2BiRKey,
        .R0 = ClimateBlock2BiR0Key,
        .P = ClimateBlock2BiPKey,
        .V = ClimateBlock2BiVKey,
        .S = ClimateBlock2BiSKey,
        .T = ClimateBlock2BiTKey,
        .Ph = ClimateBlock2BiPhKey,
        .Sh = ClimateBlock2BiShKey,
        .TopMgX = top_level.MgX,
        .TopMgB = top_level.MgB,
    };
}

planet::solver::GpuBicgGroupKeys MakeClimateBlock2GroupKeys() noexcept
{
    return planet::solver::GpuBicgGroupKeys
    {
        .KeyPrefix = k_ClimateBlock2KeyPrefix,
        .InitGroup = ClimateBlock2BicgInitGroup,
        .IterGroup = ClimateBlock2BicgIterGroup,
        .RefineInitGroup = ClimateBlock2RefineInitGroup,
        .RefineAccumGroup = ClimateBlock2RefineAccumGroup,
    };
}

planet::solver::GpuSolverHooks MakeClimateBlock2Hooks(ClimateBlock2HookContext& ctx) noexcept
{
    return planet::solver::GpuSolverHooks
    {
        .UserData = &ctx,
        .SetLevel = Block2SetLevel,
        .EmitApplyOp = Block2EmitApplyOp,
        .EmitInitResidual = Block2EmitInitResidual,
        .EmitVecCopy = Block2EmitVecCopy,
        .EmitVecZero = Block2EmitVecZero,
        .EmitDotProduct = Block2EmitDotProduct,
        .EmitBicgScalars = Block2EmitBicgScalars,
        .EmitBicgUpdateP = Block2EmitBicgUpdateP,
        .EmitBicgUpdateS = Block2EmitBicgUpdateS,
        .EmitBicgUpdateXR = Block2EmitBicgUpdateXR,
        .EmitMgZeroX = Block2EmitMgZeroX,
        .EmitMgPreSmooth = Block2EmitMgPreSmooth,
        .EmitMgPostSmooth = Block2EmitMgPostSmooth,
        .EmitMgResidual = nullptr,
        .EmitMgRestrict = Block2EmitMgRestrict,
        .EmitMgProlongAdd = Block2EmitMgProlongAdd,
        .EmitMgCoarsestSolve = Block2EmitMgCoarsestSolve,
        .EmitMgDebugCopy = nullptr,
        .EmitRefineResidual = Block2EmitRefineResidual,
        .EmitRefineAccumulate = Block2EmitRefineAccumulate,
    };
}

void BuildClimateBlock2SetupGroup(loom::GraphBuilder& graph,
                                  loom::SequenceBuilder& seq,
                                  const ClimateBlock2HookContext& ctx)
{
    loom::PassGroupScope scope = seq.OpenGroup(ClimateBlock2SetupGroup);
    const ClimateGpuGraphConfig& cfg = *ctx.Config;

    seq.SetBindPrefix(ctx.Levels[0].Prefix);

    if (cfg.LevelCount > 1)
    {
        AddClimateDispatch(seq,
                           loom::PassKey::FromName(graph, "Climate.B.SetupPackL0"),
                           "Block2PackHalfCS",
                           sc::Block2PackHalfCS::Bindings,
                           cfg.LevelCells[0]);
    }

    for (int32_t level = 1; level < cfg.LevelCount; ++level)
    {
        const ClimateBlock2LevelKeys& fine = ctx.Levels[static_cast<size_t>(level - 1)];
        const ClimateBlock2LevelKeys& coarse = ctx.Levels[static_cast<size_t>(level)];
        const int32_t coarseCells = cfg.LevelCells[static_cast<size_t>(level)];

        seq.SetBindPrefix(coarse.Prefix);
        seq.AddDispatch(loom::PassKey::FromName(graph, std::format("Climate.B.SetupCoarsenL{}", level)),
                        k_Trigger,
                        k_Queue,
                        [fine, coarseCells](loom::DispatchBuilder& pass)
                        {
                            pass.Shader("ClimateSphere", "Block2CoarsenCS");
                            pass.BindByName(sc::Block2CoarsenCS::Bindings);
                            pass.Bind("FineBlockDiagIn", fine.Diag);
                            pass.Bind("FineNbr03In", fine.Nbr03);
                            pass.Bind("FineNbr47In", fine.Nbr47);
                            pass.Bind("FineBlockOff00_03In", fine.Off00_03);
                            pass.Bind("FineBlockOff00_47In", fine.Off00_47);
                            pass.Bind("FineBlockOff11_03In", fine.Off11_03);
                            pass.Bind("FineBlockOff11_47In", fine.Off11_47);
                            pass.DispatchThreads(coarseCells, 1, 1);
                        });

        if (level + 1 < cfg.LevelCount)
        {
            AddClimateDispatch(seq,
                               loom::PassKey::FromName(graph, std::format("Climate.B.SetupPackL{}", level)),
                               "Block2PackHalfCS",
                               sc::Block2PackHalfCS::Bindings,
                               coarseCells);
        }
    }

    const int32_t coarsest = cfg.LevelCount - 1;
    seq.SetBindPrefix(ctx.Levels[static_cast<size_t>(coarsest)].Prefix);
    AddClimateDispatch(seq,
                       loom::PassKey::FromName(graph, "Climate.B.SetupInvert96"),
                       "Block2Invert96CS",
                       sc::Block2Invert96CS::Bindings,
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

    void Block2SetLevel(void* user_data, loom::SequenceBuilder& seq, int32_t level)
    {
        const ClimateBlock2HookContext& ctx = *static_cast<const ClimateBlock2HookContext*>(user_data);
        seq.SetBindPrefix(ctx.Levels[static_cast<size_t>(level)].Prefix);
    }

    void Block2EmitApplyOp(void* user_data,
                           loom::GraphBuilder& graph,
                           loom::SequenceBuilder& seq,
                           std::string_view pass_prefix,
                           loom::ResourceKey<loom::Buffer> x,
                           loom::ResourceKey<loom::Buffer> y)
    {
        const ClimateBlock2HookContext& ctx = *static_cast<const ClimateBlock2HookContext*>(user_data);
        const int32_t cells = ctx.Config->LevelCells[0];
        const loom::PassKey key = loom::PassKey::FromName(graph, std::format("{}Apply", pass_prefix));

        seq.AddDispatch(key, k_Trigger, k_Queue, [x, y, cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "Block2ApplyCS");
            pass.BindByName(sc::Block2ApplyCS::Bindings);
            pass.Bind("BlockVecSrcIn", x);
            pass.Bind("BlockVecDstOut", y, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        });
    }

    void Block2EmitInitResidual(void* user_data,
                                loom::GraphBuilder& graph,
                                loom::SequenceBuilder& seq,
                                std::string_view pass_prefix,
                                loom::ResourceKey<loom::Buffer> b,
                                loom::ResourceKey<loom::Buffer> x,
                                loom::ResourceKey<loom::Buffer> r)
    {
        const ClimateBlock2HookContext& ctx = *static_cast<const ClimateBlock2HookContext*>(user_data);
        const int32_t cells = ctx.Config->LevelCells[0];
        const loom::PassKey key = loom::PassKey::FromName(graph, std::format("{}Residual", pass_prefix));

        seq.AddDispatch(key, k_Trigger, k_Queue, [b, x, r, cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "Block2InitResidualCS");
            pass.BindByName(sc::Block2InitResidualCS::Bindings);
            pass.Bind("BlockVecSrcIn", b);
            pass.Bind("BlockBiXIn", x);
            pass.Bind("BlockBiROut", r, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        });
    }

    void Block2EmitVecCopy(void* /*user_data*/,
                           loom::SequenceBuilder& seq,
                           loom::PassKey pass_key,
                           loom::ResourceKey<loom::Buffer> src,
                           loom::ResourceKey<loom::Buffer> dst,
                           int32_t cells)
    {
        seq.AddDispatch(pass_key, k_Trigger, k_Queue, [src, dst, cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "Block2VecCopyCS");
            pass.BindByName(sc::Block2VecCopyCS::Bindings);
            pass.Bind("BlockVecSrcIn", src);
            pass.Bind("BlockVecDstOut", dst, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        });
    }

    void Block2EmitVecZero(void* /*user_data*/,
                           loom::SequenceBuilder& seq,
                           loom::PassKey pass_key,
                           loom::ResourceKey<loom::Buffer> vec,
                           int32_t cells)
    {
        seq.AddDispatch(pass_key, k_Trigger, k_Queue, [vec, cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "Block2VecZeroCS");
            pass.BindByName(sc::Block2VecZeroCS::Bindings);
            pass.Bind("BlockVecDstOut", vec, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        });
    }

    void Block2EmitDotProduct(void* user_data,
                              loom::SequenceBuilder& seq,
                              loom::PassKey partial_key,
                              loom::PassKey finish_key,
                              loom::ResourceKey<loom::Buffer> a,
                              loom::ResourceKey<loom::Buffer> b,
                              uint32_t slot)
    {
        const ClimateBlock2HookContext& ctx = *static_cast<const ClimateBlock2HookContext*>(user_data);
        const int32_t cells = ctx.Config->LevelCells[0];
        const uint32_t partialCount = static_cast<uint32_t>(ctx.Config->PartialCount);

        seq.AddDispatch(partial_key, k_Trigger, k_Queue, [a, b, cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "Block2DotPartialCS");
            pass.BindByName(sc::Block2DotPartialCS::Bindings);
            pass.Bind("BlockDotAIn", a);
            pass.Bind("BlockDotBIn", b);
            pass.DispatchThreads(cells, 1, 1);
        });
        AddClimateDotFinish(seq, finish_key, partialCount, slot);
    }

    void Block2EmitBicgScalars(void* /*user_data*/,
                               loom::SequenceBuilder& seq,
                               loom::PassKey pass_key,
                               uint32_t mode)
    {
        AddClimateBicgScalars(seq, pass_key, mode);
    }

    void Block2EmitBicgUpdateP(void* user_data, loom::SequenceBuilder& seq, loom::PassKey pass_key)
    {
        const ClimateBlock2HookContext& ctx = *static_cast<const ClimateBlock2HookContext*>(user_data);
        AddClimateDispatch(seq,
                           pass_key,
                           "Block2BicgUpdatePCS",
                           sc::Block2BicgUpdatePCS::Bindings,
                           ctx.Config->LevelCells[0]);
    }

    void Block2EmitBicgUpdateS(void* user_data, loom::SequenceBuilder& seq, loom::PassKey pass_key)
    {
        const ClimateBlock2HookContext& ctx = *static_cast<const ClimateBlock2HookContext*>(user_data);
        AddClimateDispatch(seq,
                           pass_key,
                           "Block2BicgUpdateSCS",
                           sc::Block2BicgUpdateSCS::Bindings,
                           ctx.Config->LevelCells[0]);
    }

    void Block2EmitBicgUpdateXR(void* user_data, loom::SequenceBuilder& seq, loom::PassKey pass_key)
    {
        const ClimateBlock2HookContext& ctx = *static_cast<const ClimateBlock2HookContext*>(user_data);
        AddClimateDispatch(seq,
                           pass_key,
                           "Block2BicgUpdateXRCS",
                           sc::Block2BicgUpdateXRCS::Bindings,
                           ctx.Config->LevelCells[0]);
    }

    void Block2EmitMgZeroX(void* user_data, loom::SequenceBuilder& seq, loom::PassKey pass_key, int32_t level)
    {
        const ClimateBlock2HookContext& ctx = *static_cast<const ClimateBlock2HookContext*>(user_data);
        const ClimateBlock2LevelKeys& lv = ctx.Levels[static_cast<size_t>(level)];
        const int32_t cells = ctx.Config->LevelCells[static_cast<size_t>(level)];
        Block2EmitVecZero(user_data, seq, pass_key, lv.MgX, cells);
    }

    void Block2EmitMgPreSmooth(void* user_data,
                               loom::SequenceBuilder& seq,
                               loom::PassKey pass_key,
                               int32_t level,
                               int32_t sweeps)
    {
        const ClimateBlock2HookContext& ctx = *static_cast<const ClimateBlock2HookContext*>(user_data);
        const ClimateBlock2LevelKeys& lv = ctx.Levels[static_cast<size_t>(level)];
        const int32_t cells = ctx.Config->LevelCells[static_cast<size_t>(level)];

        const auto preSweep = [lv, cells, sweeps](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
        {
            const int32_t idx = static_cast<int32_t>(iteration.Index);
            const bool dstIsX = ((sweeps - 1 - idx) % 2 == 0);
            const loom::ResourceKey<loom::Buffer> dst = dstIsX ? lv.MgX : lv.MgXScratch;
            const loom::ResourceKey<loom::Buffer> src = dstIsX ? lv.MgXScratch : lv.MgX;

            if (idx == 0)
            {
                pass.Shader("ClimateSphere", "Block2JacobiZeroCS");
                pass.BindByName(sc::Block2JacobiZeroCS::Bindings);
                pass.Bind("BlockVecDstOut", dst, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(cells, 1, 1);
            }
            else
            {
                pass.Shader("ClimateSphere", "Block2JacobiSweepCS");
                pass.BindByName(sc::Block2JacobiSweepCS::Bindings);
                pass.Bind("BlockVecSrcIn", src);
                pass.Bind("BlockVecDstOut", dst, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(cells, 1, 1);
            }
        };

        seq.AddIterated(pass_key, static_cast<uint32_t>(sweeps), k_Trigger, k_Queue, preSweep);
    }

    void Block2EmitMgPostSmooth(void* user_data,
                                loom::SequenceBuilder& seq,
                                loom::PassKey pass_key,
                                int32_t level,
                                int32_t sweeps)
    {
        const ClimateBlock2HookContext& ctx = *static_cast<const ClimateBlock2HookContext*>(user_data);
        const ClimateBlock2LevelKeys& lv = ctx.Levels[static_cast<size_t>(level)];
        const int32_t cells = ctx.Config->LevelCells[static_cast<size_t>(level)];
        const uint32_t totalSteps = static_cast<uint32_t>((sweeps % 2 == 0) ? sweeps : (sweeps + 1));

        const auto postSweep = [lv, cells, sweeps](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
        {
            const int32_t idx = static_cast<int32_t>(iteration.Index);

            if (idx == sweeps)
            {
                pass.Shader("ClimateSphere", "Block2VecCopyCS");
                pass.BindByName(sc::Block2VecCopyCS::Bindings);
                pass.Bind("BlockVecSrcIn", lv.MgXScratch);
                pass.Bind("BlockVecDstOut", lv.MgX, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(cells, 1, 1);
                return;
            }

            const bool dstIsX = (idx % 2 == 1);
            const loom::ResourceKey<loom::Buffer> src = dstIsX ? lv.MgXScratch : lv.MgX;
            const loom::ResourceKey<loom::Buffer> dst = dstIsX ? lv.MgX : lv.MgXScratch;

            pass.Shader("ClimateSphere", "Block2JacobiSweepCS");
            pass.BindByName(sc::Block2JacobiSweepCS::Bindings);
            pass.Bind("BlockVecSrcIn", src);
            pass.Bind("BlockVecDstOut", dst, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };

        seq.AddIterated(pass_key, totalSteps, k_Trigger, k_Queue, postSweep);
    }

    void Block2EmitMgRestrict(void* user_data,
                              loom::SequenceBuilder& seq,
                              loom::PassKey pass_key,
                              int32_t fine_level,
                              int32_t coarse_level)
    {
        const ClimateBlock2HookContext& ctx = *static_cast<const ClimateBlock2HookContext*>(user_data);
        const ClimateBlock2LevelKeys& fine = ctx.Levels[static_cast<size_t>(fine_level)];
        const int32_t coarseCells = ctx.Config->LevelCells[static_cast<size_t>(coarse_level)];

        seq.AddDispatch(pass_key, k_Trigger, k_Queue, [fine, coarseCells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "Block2ResRestrictCS");
            pass.BindByName(sc::Block2ResRestrictCS::Bindings);
            pass.Bind("FineBlockDiagIn", fine.Diag);
            pass.Bind("FineNbr03In", fine.Nbr03);
            pass.Bind("FineNbr47In", fine.Nbr47);
            pass.Bind("FineBlockOff00HIn", fine.Off00H);
            pass.Bind("FineBlockOff11HIn", fine.Off11H);
            pass.Bind("FineBlockRowScaleIn", fine.RowScale);
            pass.Bind("FineBlockMgBIn", fine.MgB);
            pass.Bind("FineBlockMgXIn", fine.MgX);
            pass.DispatchThreads(coarseCells, 1, 1);
        });
    }

    void Block2EmitMgProlongAdd(void* user_data,
                                loom::SequenceBuilder& seq,
                                loom::PassKey pass_key,
                                int32_t fine_level,
                                int32_t coarse_level)
    {
        const ClimateBlock2HookContext& ctx = *static_cast<const ClimateBlock2HookContext*>(user_data);
        const ClimateBlock2LevelKeys& fine = ctx.Levels[static_cast<size_t>(fine_level)];
        const ClimateBlock2LevelKeys& coarse = ctx.Levels[static_cast<size_t>(coarse_level)];
        const int32_t fineCells = ctx.Config->LevelCells[static_cast<size_t>(fine_level)];

        seq.AddDispatch(pass_key, k_Trigger, k_Queue, [fine, coarse, fineCells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "Block2ProlongAddCS");
            pass.BindByName(sc::Block2ProlongAddCS::Bindings);
            pass.Bind("BlockVecRW", fine.MgX);
            pass.Bind("CoarseBlockMgXIn", coarse.MgX);
            pass.DispatchThreads(fineCells, 1, 1);
        });
    }

    void Block2EmitMgCoarsestSolve(void* user_data,
                                   loom::SequenceBuilder& seq,
                                   loom::PassKey pass_key,
                                   int32_t coarsest_level)
    {
        const ClimateBlock2HookContext& ctx = *static_cast<const ClimateBlock2HookContext*>(user_data);
        const ClimateBlock2LevelKeys& coarsest = ctx.Levels[static_cast<size_t>(coarsest_level)];

        seq.AddDispatch(pass_key, k_Trigger, k_Queue, [coarsest](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "Block2Direct96CS");
            pass.BindByName(sc::Block2Direct96CS::Bindings);
            pass.Bind("BlockVecDstOut", coarsest.MgX, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(k_ClimateDirectThreads, 1, 1);
        });
    }

    void Block2EmitRefineResidual(void* user_data,
                                  loom::GraphBuilder& graph,
                                  loom::SequenceBuilder& seq,
                                  std::string_view pass_prefix)
    {
        const ClimateBlock2HookContext& ctx = *static_cast<const ClimateBlock2HookContext*>(user_data);
        const int32_t cells = ctx.Config->LevelCells[0];

        seq.AddDispatch(loom::PassKey::FromName(graph, std::format("{}Resid", pass_prefix)),
                        k_Trigger,
                        k_Queue,
                        [cells](loom::DispatchBuilder& pass)
                        {
                            pass.Shader("ClimateSphere", "Block2RefineResidualCS");
                            pass.BindByName(sc::Block2RefineResidualCS::Bindings);
                            pass.BindFrameStart("BlockOuterXIn", ClimateBlock2OuterXKey);
                            pass.DispatchThreads(cells, 1, 1);
                        });
        Block2EmitDotProduct(user_data,
                             seq,
                             loom::PassKey::FromName(graph, std::format("{}DotBBPartial", pass_prefix)),
                             loom::PassKey::FromName(graph, std::format("{}DotBBFinish", pass_prefix)),
                             ClimateBlock2OuterBKey,
                             ClimateBlock2OuterBKey,
                             planet::solver::k_BicgSlotBB);
        Block2EmitDotProduct(user_data,
                             seq,
                             loom::PassKey::FromName(graph, std::format("{}DotRRPartial", pass_prefix)),
                             loom::PassKey::FromName(graph, std::format("{}DotRRFinish", pass_prefix)),
                             ClimateBlock2BiBKey,
                             ClimateBlock2BiBKey,
                             planet::solver::k_BicgSlotRR);
    }

    void Block2EmitRefineAccumulate(void* user_data,
                                    loom::GraphBuilder& graph,
                                    loom::SequenceBuilder& seq,
                                    std::string_view pass_prefix)
    {
        const ClimateBlock2HookContext& ctx = *static_cast<const ClimateBlock2HookContext*>(user_data);
        const int32_t cells = ctx.Config->LevelCells[0];

        AddClimateDispatch(seq,
                           loom::PassKey::FromName(graph, std::format("{}Accum", pass_prefix)),
                           "Block2RefineAccumCS",
                           sc::Block2RefineAccumCS::Bindings,
                           cells);
        AddClimateDispatch(seq,
                           loom::PassKey::FromName(graph, std::format("{}Resid", pass_prefix)),
                           "Block2RefineResidualCS",
                           sc::Block2RefineResidualCS::Bindings,
                           cells);
        Block2EmitDotProduct(user_data,
                             seq,
                             loom::PassKey::FromName(graph, std::format("{}DotRRPartial", pass_prefix)),
                             loom::PassKey::FromName(graph, std::format("{}DotRRFinish", pass_prefix)),
                             ClimateBlock2BiBKey,
                             ClimateBlock2BiBKey,
                             planet::solver::k_BicgSlotRR);
    }
}
}
