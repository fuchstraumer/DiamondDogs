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
    using ClimateDotFinish2Params = sc::ClimateDotFinish2CS::Params<planet_climate_shaders::CookProfile::Spirv>;
    using ClimateBicgScalarsParams = sc::ClimateBicgScalarsCS::Params<planet_climate_shaders::CookProfile::Spirv>;

    static_assert(sizeof(ClimateGpuUniforms) == sizeof(ClimateUniformsHost));

    constexpr loom::RunPolicy k_Trigger = loom::RunPolicy::OnTrigger;
    constexpr loom::QueueAffinity k_Queue = loom::QueueAffinity::Graphics;

    struct SolverOpNames
    {
        std::string_view ApplyEntry;
        std::span<const std::string_view> ApplyBindings;
        std::string_view ApplyDot1Entry;
        std::span<const std::string_view> ApplyDot1Bindings;
        std::string_view ApplyDot2Entry;
        std::span<const std::string_view> ApplyDot2Bindings;
        std::string_view InitResidEntry;
        std::span<const std::string_view> InitResidBindings;
        std::string_view VecCopyEntry;
        std::span<const std::string_view> VecCopyBindings;
        std::string_view VecZeroEntry;
        std::span<const std::string_view> VecZeroBindings;
        std::string_view DotPartialEntry;
        std::span<const std::string_view> DotPartialBindings;
        std::string_view BicgPEntry;
        std::span<const std::string_view> BicgPBindings;
        std::string_view BicgPToMgBEntry;
        std::span<const std::string_view> BicgPToMgBBindings;
        std::string_view BicgSEntry;
        std::span<const std::string_view> BicgSBindings;
        std::string_view BicgSToMgBEntry;
        std::span<const std::string_view> BicgSToMgBBindings;
        std::string_view BicgXREntry;
        std::span<const std::string_view> BicgXRBindings;
        std::string_view BicgXRDot2Entry;
        std::span<const std::string_view> BicgXRDot2Bindings;
        std::string_view JacobiZeroEntry;
        std::span<const std::string_view> JacobiZeroBindings;
        std::string_view JacobiSweepEntry;
        std::span<const std::string_view> JacobiSweepBindings;
        std::string_view ProlongAddEntry;
        std::span<const std::string_view> ProlongAddBindings;
        std::string_view DirectSolveEntry;
        std::span<const std::string_view> DirectSolveBindings;
        std::string_view RefineResidEntry;
        std::span<const std::string_view> RefineResidBindings;
        std::string_view RefineAccumEntry;
        std::span<const std::string_view> RefineAccumBindings;
        std::string_view VecSrcBind;
        std::string_view VecDstBind;
        std::string_view VecRwBind;
        std::string_view BiXInBind;
        std::string_view BiROutBind;
        std::string_view DotABind;
        std::string_view DotBBind;
        std::string_view CoarseMgXBind;
        loom::ResourceKey<loom::Buffer> OuterBKey;
        loom::ResourceKey<loom::Buffer> BiBKey;
    };

    const SolverOpNames k_ScalarOps
    {
        .ApplyEntry = "ScalarApplyCS",
        .ApplyBindings = sc::ScalarApplyCS::Bindings,
        .ApplyDot1Entry = "ScalarApplyDot1CS",
        .ApplyDot1Bindings = sc::ScalarApplyDot1CS::Bindings,
        .ApplyDot2Entry = "ScalarApplyDot2CS",
        .ApplyDot2Bindings = sc::ScalarApplyDot2CS::Bindings,
        .InitResidEntry = "ScalarInitResidualCS",
        .InitResidBindings = sc::ScalarInitResidualCS::Bindings,
        .VecCopyEntry = "ScalarVecCopyCS",
        .VecCopyBindings = sc::ScalarVecCopyCS::Bindings,
        .VecZeroEntry = "ScalarVecZeroCS",
        .VecZeroBindings = sc::ScalarVecZeroCS::Bindings,
        .DotPartialEntry = "ScalarDotPartialCS",
        .DotPartialBindings = sc::ScalarDotPartialCS::Bindings,
        .BicgPEntry = "ScalarBicgUpdatePCS",
        .BicgPBindings = sc::ScalarBicgUpdatePCS::Bindings,
        .BicgPToMgBEntry = "ScalarBicgUpdatePToMgBCS",
        .BicgPToMgBBindings = sc::ScalarBicgUpdatePToMgBCS::Bindings,
        .BicgSEntry = "ScalarBicgUpdateSCS",
        .BicgSBindings = sc::ScalarBicgUpdateSCS::Bindings,
        .BicgSToMgBEntry = "ScalarBicgUpdateSToMgBCS",
        .BicgSToMgBBindings = sc::ScalarBicgUpdateSToMgBCS::Bindings,
        .BicgXREntry = "ScalarBicgUpdateXRCS",
        .BicgXRBindings = sc::ScalarBicgUpdateXRCS::Bindings,
        .BicgXRDot2Entry = "ScalarBicgUpdateXRDot2CS",
        .BicgXRDot2Bindings = sc::ScalarBicgUpdateXRDot2CS::Bindings,
        .JacobiZeroEntry = "ScalarJacobiZeroCS",
        .JacobiZeroBindings = sc::ScalarJacobiZeroCS::Bindings,
        .JacobiSweepEntry = "ScalarJacobiSweepCS",
        .JacobiSweepBindings = sc::ScalarJacobiSweepCS::Bindings,
        .ProlongAddEntry = "ScalarProlongAddCS",
        .ProlongAddBindings = sc::ScalarProlongAddCS::Bindings,
        .DirectSolveEntry = "ScalarDirect48CS",
        .DirectSolveBindings = sc::ScalarDirect48CS::Bindings,
        .RefineResidEntry = "ScalarRefineResidualCS",
        .RefineResidBindings = sc::ScalarRefineResidualCS::Bindings,
        .RefineAccumEntry = "ScalarRefineAccumCS",
        .RefineAccumBindings = sc::ScalarRefineAccumCS::Bindings,
        .VecSrcBind = "ScalarLevel.VecSrcIn",
        .VecDstBind = "ScalarLevel.VecDstOut",
        .VecRwBind = "ScalarLevel.VecRW",
        .BiXInBind = "ScalarBicg.BiXIn",
        .BiROutBind = "ScalarBicg.BiROut",
        .DotABind = "SolverShared.ScalarDotAIn",
        .DotBBind = "SolverShared.ScalarDotBIn",
        .CoarseMgXBind = "ScalarCross.CoarseMgX",
        .OuterBKey = ClimateScalarOuterBKey,
        .BiBKey = ClimateScalarBiBKey,
    };

    const SolverOpNames k_Block2Ops
    {
        .ApplyEntry = "Block2ApplyCS",
        .ApplyBindings = sc::Block2ApplyCS::Bindings,
        .ApplyDot1Entry = "Block2ApplyDot1CS",
        .ApplyDot1Bindings = sc::Block2ApplyDot1CS::Bindings,
        .ApplyDot2Entry = "Block2ApplyDot2CS",
        .ApplyDot2Bindings = sc::Block2ApplyDot2CS::Bindings,
        .InitResidEntry = "Block2InitResidualCS",
        .InitResidBindings = sc::Block2InitResidualCS::Bindings,
        .VecCopyEntry = "Block2VecCopyCS",
        .VecCopyBindings = sc::Block2VecCopyCS::Bindings,
        .VecZeroEntry = "Block2VecZeroCS",
        .VecZeroBindings = sc::Block2VecZeroCS::Bindings,
        .DotPartialEntry = "Block2DotPartialCS",
        .DotPartialBindings = sc::Block2DotPartialCS::Bindings,
        .BicgPEntry = "Block2BicgUpdatePCS",
        .BicgPBindings = sc::Block2BicgUpdatePCS::Bindings,
        .BicgPToMgBEntry = "Block2BicgUpdatePToMgBCS",
        .BicgPToMgBBindings = sc::Block2BicgUpdatePToMgBCS::Bindings,
        .BicgSEntry = "Block2BicgUpdateSCS",
        .BicgSBindings = sc::Block2BicgUpdateSCS::Bindings,
        .BicgSToMgBEntry = "Block2BicgUpdateSToMgBCS",
        .BicgSToMgBBindings = sc::Block2BicgUpdateSToMgBCS::Bindings,
        .BicgXREntry = "Block2BicgUpdateXRCS",
        .BicgXRBindings = sc::Block2BicgUpdateXRCS::Bindings,
        .BicgXRDot2Entry = "Block2BicgUpdateXRDot2CS",
        .BicgXRDot2Bindings = sc::Block2BicgUpdateXRDot2CS::Bindings,
        .JacobiZeroEntry = "Block2JacobiZeroCS",
        .JacobiZeroBindings = sc::Block2JacobiZeroCS::Bindings,
        .JacobiSweepEntry = "Block2JacobiSweepCS",
        .JacobiSweepBindings = sc::Block2JacobiSweepCS::Bindings,
        .ProlongAddEntry = "Block2ProlongAddCS",
        .ProlongAddBindings = sc::Block2ProlongAddCS::Bindings,
        .DirectSolveEntry = "Block2Direct96CS",
        .DirectSolveBindings = sc::Block2Direct96CS::Bindings,
        .RefineResidEntry = "Block2RefineResidualCS",
        .RefineResidBindings = sc::Block2RefineResidualCS::Bindings,
        .RefineAccumEntry = "Block2RefineAccumCS",
        .RefineAccumBindings = sc::Block2RefineAccumCS::Bindings,
        .VecSrcBind = "BlockLevel.VecSrcIn",
        .VecDstBind = "BlockLevel.VecDstOut",
        .VecRwBind = "BlockLevel.VecRW",
        .BiXInBind = "BlockBicg.BiXIn",
        .BiROutBind = "BlockBicg.BiROut",
        .DotABind = "SolverShared.BlockDotAIn",
        .DotBBind = "SolverShared.BlockDotBIn",
        .CoarseMgXBind = "BlockCross.CoarseMgX",
        .OuterBKey = ClimateBlock2OuterBKey,
        .BiBKey = ClimateBlock2BiBKey,
    };

    void AddClimateDispatch(loom::SequenceBuilder& seq,
                            loom::PassKey pass_key,
                            std::string_view entry,
                            std::span<const std::string_view> bindings,
                            int32_t threads);
    void AddClimateDotFinish(loom::SequenceBuilder& seq,
                             loom::PassKey finish_key,
                             uint32_t partial_count,
                             uint32_t slot);
    void AddClimateDotFinish2(loom::SequenceBuilder& seq,
                              loom::PassKey finish_key,
                              uint32_t partial_count,
                              uint32_t slot_a,
                              uint32_t slot_b);
    void AddClimateBicgScalars(loom::SequenceBuilder& seq, loom::PassKey pass_key, uint32_t mode);

    void EmitApplyCommon(const SolverOpNames& ops,
                         const ClimateGpuGraphConfig& cfg,
                         loom::GraphBuilder& graph,
                         loom::SequenceBuilder& seq,
                         std::string_view pass_prefix,
                         loom::ResourceKey<loom::Buffer> x,
                         loom::ResourceKey<loom::Buffer> y);
    void EmitApplyDot1Common(const SolverOpNames& ops,
                             const ClimateGpuGraphConfig& cfg,
                             loom::GraphBuilder& graph,
                             loom::SequenceBuilder& seq,
                             std::string_view pass_prefix,
                             loom::ResourceKey<loom::Buffer> x,
                             loom::ResourceKey<loom::Buffer> y,
                             loom::ResourceKey<loom::Buffer> dot_vec,
                             uint32_t slot);
    void EmitApplyDot2Common(const SolverOpNames& ops,
                             const ClimateGpuGraphConfig& cfg,
                             loom::GraphBuilder& graph,
                             loom::SequenceBuilder& seq,
                             std::string_view pass_prefix,
                             loom::ResourceKey<loom::Buffer> x,
                             loom::ResourceKey<loom::Buffer> y,
                             loom::ResourceKey<loom::Buffer> dot_vec,
                             uint32_t slot_a,
                             uint32_t slot_b);
    void EmitBicgUpdateToMgBCommon(const SolverOpNames& ops,
                                   const ClimateGpuGraphConfig& cfg,
                                   loom::SequenceBuilder& seq,
                                   loom::PassKey pass_key,
                                   std::string_view entry,
                                   std::span<const std::string_view> bindings,
                                   loom::ResourceKey<loom::Buffer> mg_b);
    void EmitBicgUpdateXRDot2Common(const SolverOpNames& ops,
                                    const ClimateGpuGraphConfig& cfg,
                                    loom::GraphBuilder& graph,
                                    loom::SequenceBuilder& seq,
                                    std::string_view pass_prefix,
                                    uint32_t slot_rr,
                                    uint32_t slot_rho_new);
    void EmitInitResidualCommon(const SolverOpNames& ops,
                                const ClimateGpuGraphConfig& cfg,
                                loom::GraphBuilder& graph,
                                loom::SequenceBuilder& seq,
                                std::string_view pass_prefix,
                                loom::ResourceKey<loom::Buffer> b,
                                loom::ResourceKey<loom::Buffer> x,
                                loom::ResourceKey<loom::Buffer> r);
    void EmitVecCopyCommon(const SolverOpNames& ops,
                           loom::SequenceBuilder& seq,
                           loom::PassKey pass_key,
                           loom::ResourceKey<loom::Buffer> src,
                           loom::ResourceKey<loom::Buffer> dst,
                           int32_t cells);
    void EmitVecZeroCommon(const SolverOpNames& ops,
                           loom::SequenceBuilder& seq,
                           loom::PassKey pass_key,
                           loom::ResourceKey<loom::Buffer> vec,
                           int32_t cells);
    void EmitDotProductCommon(const SolverOpNames& ops,
                              const ClimateGpuGraphConfig& cfg,
                              loom::SequenceBuilder& seq,
                              loom::PassKey partial_key,
                              loom::PassKey finish_key,
                              loom::ResourceKey<loom::Buffer> a,
                              loom::ResourceKey<loom::Buffer> b,
                              uint32_t slot);
    void EmitPreSmoothCommon(const SolverOpNames& ops,
                             loom::SequenceBuilder& seq,
                             loom::PassKey pass_key,
                             loom::ResourceKey<loom::Buffer> mg_x,
                             loom::ResourceKey<loom::Buffer> mg_x_scratch,
                             int32_t cells,
                             int32_t sweeps);
    void EmitPostSmoothCommon(const SolverOpNames& ops,
                              loom::SequenceBuilder& seq,
                              loom::PassKey pass_key,
                              loom::ResourceKey<loom::Buffer> mg_x,
                              loom::ResourceKey<loom::Buffer> mg_x_scratch,
                              int32_t cells,
                              int32_t sweeps);
    void EmitProlongAddCommon(const SolverOpNames& ops,
                              loom::SequenceBuilder& seq,
                              loom::PassKey pass_key,
                              loom::ResourceKey<loom::Buffer> fine_mg_x,
                              loom::ResourceKey<loom::Buffer> coarse_mg_x,
                              int32_t fine_cells);
    void EmitCoarsestSolveCommon(const SolverOpNames& ops,
                                 loom::SequenceBuilder& seq,
                                 loom::PassKey pass_key,
                                 loom::ResourceKey<loom::Buffer> coarsest_mg_x);
    void EmitRefineResidualCommon(const SolverOpNames& ops,
                                  const ClimateGpuGraphConfig& cfg,
                                  loom::GraphBuilder& graph,
                                  loom::SequenceBuilder& seq,
                                  std::string_view pass_prefix);
    void EmitRefineAccumulateCommon(const SolverOpNames& ops,
                                    const ClimateGpuGraphConfig& cfg,
                                    loom::GraphBuilder& graph,
                                    loom::SequenceBuilder& seq,
                                    std::string_view pass_prefix);

    void EmitBicgScalarsHook(void* /*user_data*/,
                             loom::SequenceBuilder& seq,
                             loom::PassKey pass_key,
                             uint32_t mode);

    void ScalarEmitMgRestrict(void* user_data,
                              loom::SequenceBuilder& seq,
                              loom::PassKey pass_key,
                              int32_t fine_level,
                              int32_t coarse_level);
    void Block2EmitMgRestrict(void* user_data,
                              loom::SequenceBuilder& seq,
                              loom::PassKey pass_key,
                              int32_t fine_level,
                              int32_t coarse_level);

    template<typename HookCtx, const SolverOpNames& Ops>
    planet::solver::GpuSolverHooks MakeHooksFor(
        HookCtx& ctx,
        void (*restrict_fn)(void*, loom::SequenceBuilder&, loom::PassKey, int32_t, int32_t)) noexcept
    {
        return planet::solver::GpuSolverHooks
        {
            .UserData = &ctx,
            .SetLevel = [](void* ud, loom::SequenceBuilder& seq, int32_t level)
            {
                const HookCtx& c = *static_cast<const HookCtx*>(ud);
                seq.SetBindPrefix(c.Levels[static_cast<size_t>(level)].Prefix);
            },
            .EmitApplyOp = [](void* ud,
                              loom::GraphBuilder& graph,
                              loom::SequenceBuilder& seq,
                              std::string_view pass_prefix,
                              loom::ResourceKey<loom::Buffer> x,
                              loom::ResourceKey<loom::Buffer> y)
            {
                const HookCtx& c = *static_cast<const HookCtx*>(ud);
                EmitApplyCommon(Ops, *c.Config, graph, seq, pass_prefix, x, y);
            },
            .EmitInitResidual = [](void* ud,
                                   loom::GraphBuilder& graph,
                                   loom::SequenceBuilder& seq,
                                   std::string_view pass_prefix,
                                   loom::ResourceKey<loom::Buffer> b,
                                   loom::ResourceKey<loom::Buffer> x,
                                   loom::ResourceKey<loom::Buffer> r)
            {
                const HookCtx& c = *static_cast<const HookCtx*>(ud);
                EmitInitResidualCommon(Ops, *c.Config, graph, seq, pass_prefix, b, x, r);
            },
            .EmitVecCopy = [](void* /*ud*/,
                              loom::SequenceBuilder& seq,
                              loom::PassKey pass_key,
                              loom::ResourceKey<loom::Buffer> src,
                              loom::ResourceKey<loom::Buffer> dst,
                              int32_t cells)
            {
                EmitVecCopyCommon(Ops, seq, pass_key, src, dst, cells);
            },
            .EmitVecZero = [](void* /*ud*/,
                              loom::SequenceBuilder& seq,
                              loom::PassKey pass_key,
                              loom::ResourceKey<loom::Buffer> vec,
                              int32_t cells)
            {
                EmitVecZeroCommon(Ops, seq, pass_key, vec, cells);
            },
            .EmitDotProduct = [](void* ud,
                                 loom::SequenceBuilder& seq,
                                 loom::PassKey partial_key,
                                 loom::PassKey finish_key,
                                 loom::ResourceKey<loom::Buffer> a,
                                 loom::ResourceKey<loom::Buffer> b,
                                 uint32_t slot)
            {
                const HookCtx& c = *static_cast<const HookCtx*>(ud);
                EmitDotProductCommon(Ops, *c.Config, seq, partial_key, finish_key, a, b, slot);
            },
            .EmitBicgScalars = EmitBicgScalarsHook,
            .EmitBicgUpdateP = [](void* ud, loom::SequenceBuilder& seq, loom::PassKey pass_key)
            {
                const HookCtx& c = *static_cast<const HookCtx*>(ud);
                AddClimateDispatch(seq, pass_key, Ops.BicgPEntry, Ops.BicgPBindings, c.Config->LevelCells[0]);
            },
            .EmitBicgUpdateS = [](void* ud, loom::SequenceBuilder& seq, loom::PassKey pass_key)
            {
                const HookCtx& c = *static_cast<const HookCtx*>(ud);
                AddClimateDispatch(seq, pass_key, Ops.BicgSEntry, Ops.BicgSBindings, c.Config->LevelCells[0]);
            },
            .EmitBicgUpdateXR = [](void* ud, loom::SequenceBuilder& seq, loom::PassKey pass_key)
            {
                const HookCtx& c = *static_cast<const HookCtx*>(ud);
                AddClimateDispatch(seq, pass_key, Ops.BicgXREntry, Ops.BicgXRBindings, c.Config->LevelCells[0]);
            },
            .EmitMgZeroX = [](void* ud, loom::SequenceBuilder& seq, loom::PassKey pass_key, int32_t level)
            {
                const HookCtx& c = *static_cast<const HookCtx*>(ud);
                EmitVecZeroCommon(Ops,
                                  seq,
                                  pass_key,
                                  c.Levels[static_cast<size_t>(level)].MgX,
                                  c.Config->LevelCells[static_cast<size_t>(level)]);
            },
            .EmitMgPreSmooth = [](void* ud,
                                  loom::SequenceBuilder& seq,
                                  loom::PassKey pass_key,
                                  int32_t level,
                                  int32_t sweeps)
            {
                const HookCtx& c = *static_cast<const HookCtx*>(ud);
                const auto& lv = c.Levels[static_cast<size_t>(level)];
                EmitPreSmoothCommon(Ops,
                                    seq,
                                    pass_key,
                                    lv.MgX,
                                    lv.MgXScratch,
                                    c.Config->LevelCells[static_cast<size_t>(level)],
                                    sweeps);
            },
            .EmitMgPostSmooth = [](void* ud,
                                   loom::SequenceBuilder& seq,
                                   loom::PassKey pass_key,
                                   int32_t level,
                                   int32_t sweeps)
            {
                const HookCtx& c = *static_cast<const HookCtx*>(ud);
                const auto& lv = c.Levels[static_cast<size_t>(level)];
                EmitPostSmoothCommon(Ops,
                                     seq,
                                     pass_key,
                                     lv.MgX,
                                     lv.MgXScratch,
                                     c.Config->LevelCells[static_cast<size_t>(level)],
                                     sweeps);
            },
            .EmitMgResidual = nullptr,
            .EmitMgRestrict = restrict_fn,
            .EmitMgProlongAdd = [](void* ud,
                                   loom::SequenceBuilder& seq,
                                   loom::PassKey pass_key,
                                   int32_t fine_level,
                                   int32_t coarse_level)
            {
                const HookCtx& c = *static_cast<const HookCtx*>(ud);
                EmitProlongAddCommon(Ops,
                                     seq,
                                     pass_key,
                                     c.Levels[static_cast<size_t>(fine_level)].MgX,
                                     c.Levels[static_cast<size_t>(coarse_level)].MgX,
                                     c.Config->LevelCells[static_cast<size_t>(fine_level)]);
            },
            .EmitMgCoarsestSolve = [](void* ud,
                                      loom::SequenceBuilder& seq,
                                      loom::PassKey pass_key,
                                      int32_t coarsest_level)
            {
                const HookCtx& c = *static_cast<const HookCtx*>(ud);
                EmitCoarsestSolveCommon(Ops, seq, pass_key, c.Levels[static_cast<size_t>(coarsest_level)].MgX);
            },
            .EmitMgDebugCopy = nullptr,
            .EmitRefineResidual = [](void* ud,
                                     loom::GraphBuilder& graph,
                                     loom::SequenceBuilder& seq,
                                     std::string_view pass_prefix)
            {
                const HookCtx& c = *static_cast<const HookCtx*>(ud);
                EmitRefineResidualCommon(Ops, *c.Config, graph, seq, pass_prefix);
            },
            .EmitRefineAccumulate = [](void* ud,
                                       loom::GraphBuilder& graph,
                                       loom::SequenceBuilder& seq,
                                       std::string_view pass_prefix)
            {
                const HookCtx& c = *static_cast<const HookCtx*>(ud);
                EmitRefineAccumulateCommon(Ops, *c.Config, graph, seq, pass_prefix);
            },
            .EmitApplyDot1 = [](void* ud,
                                loom::GraphBuilder& graph,
                                loom::SequenceBuilder& seq,
                                std::string_view pass_prefix,
                                loom::ResourceKey<loom::Buffer> x,
                                loom::ResourceKey<loom::Buffer> y,
                                loom::ResourceKey<loom::Buffer> dot_vec,
                                uint32_t slot)
            {
                const HookCtx& c = *static_cast<const HookCtx*>(ud);
                EmitApplyDot1Common(Ops, *c.Config, graph, seq, pass_prefix, x, y, dot_vec, slot);
            },
            .EmitApplyDot2 = [](void* ud,
                                loom::GraphBuilder& graph,
                                loom::SequenceBuilder& seq,
                                std::string_view pass_prefix,
                                loom::ResourceKey<loom::Buffer> x,
                                loom::ResourceKey<loom::Buffer> y,
                                loom::ResourceKey<loom::Buffer> dot_vec,
                                uint32_t slot_a,
                                uint32_t slot_b)
            {
                const HookCtx& c = *static_cast<const HookCtx*>(ud);
                EmitApplyDot2Common(Ops, *c.Config, graph, seq, pass_prefix, x, y, dot_vec, slot_a, slot_b);
            },
            .EmitBicgUpdatePToMgB = [](void* ud,
                                       loom::SequenceBuilder& seq,
                                       loom::PassKey pass_key,
                                       loom::ResourceKey<loom::Buffer> mg_b)
            {
                const HookCtx& c = *static_cast<const HookCtx*>(ud);
                EmitBicgUpdateToMgBCommon(Ops, *c.Config, seq, pass_key, Ops.BicgPToMgBEntry, Ops.BicgPToMgBBindings, mg_b);
            },
            .EmitBicgUpdateSToMgB = [](void* ud,
                                       loom::SequenceBuilder& seq,
                                       loom::PassKey pass_key,
                                       loom::ResourceKey<loom::Buffer> mg_b)
            {
                const HookCtx& c = *static_cast<const HookCtx*>(ud);
                EmitBicgUpdateToMgBCommon(Ops, *c.Config, seq, pass_key, Ops.BicgSToMgBEntry, Ops.BicgSToMgBBindings, mg_b);
            },
            .EmitBicgUpdateXRDot2 = [](void* ud,
                                       loom::GraphBuilder& graph,
                                       loom::SequenceBuilder& seq,
                                       std::string_view pass_prefix,
                                       uint32_t slot_rr,
                                       uint32_t slot_rho_new)
            {
                const HookCtx& c = *static_cast<const HookCtx*>(ud);
                EmitBicgUpdateXRDot2Common(Ops, *c.Config, graph, seq, pass_prefix, slot_rr, slot_rho_new);
            },
        };
    }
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
    return MakeHooksFor<ClimateScalarHookContext, k_ScalarOps>(ctx, ScalarEmitMgRestrict);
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
        const auto buildCoarsen = [fine, coarseCells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "ScalarCoarsenCS");
            pass.BindByName(sc::ScalarCoarsenCS::Bindings);
            pass.Bind("ScalarCross.FineDiag", fine.Diag);
            pass.Bind("ScalarCross.FineNbr03", fine.Nbr03);
            pass.Bind("ScalarCross.FineNbr47", fine.Nbr47);
            pass.Bind("ScalarCross.FineOff03", fine.Off03);
            pass.Bind("ScalarCross.FineOff47", fine.Off47);
            pass.Bind("ScalarCross.FineActiveMask", fine.ActiveMask);
            pass.DispatchThreads(coarseCells, 1, 1);
        };
        seq.AddDispatch(loom::PassKey::FromName(graph, std::format("Climate.S.SetupCoarsenL{}", level)),
                        k_Trigger,
                        k_Queue,
                        buildCoarsen);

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
    return MakeHooksFor<ClimateBlock2HookContext, k_Block2Ops>(ctx, Block2EmitMgRestrict);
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
        const auto buildCoarsen = [fine, coarseCells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "Block2CoarsenCS");
            pass.BindByName(sc::Block2CoarsenCS::Bindings);
            pass.Bind("BlockCross.FineDiag", fine.Diag);
            pass.Bind("ScalarCross.FineNbr03", fine.Nbr03);
            pass.Bind("ScalarCross.FineNbr47", fine.Nbr47);
            pass.Bind("BlockCross.FineOff00Lo", fine.Off00_03);
            pass.Bind("BlockCross.FineOff00Hi", fine.Off00_47);
            pass.Bind("BlockCross.FineOff11Lo", fine.Off11_03);
            pass.Bind("BlockCross.FineOff11Hi", fine.Off11_47);
            pass.DispatchThreads(coarseCells, 1, 1);
        };
        seq.AddDispatch(loom::PassKey::FromName(graph, std::format("Climate.B.SetupCoarsenL{}", level)),
                        k_Trigger,
                        k_Queue,
                        buildCoarsen);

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
        const auto build = [entry, bindings, threads](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", entry);
            pass.BindByName(bindings);
            pass.DispatchThreads(threads, 1, 1);
        };
        seq.AddDispatch(pass_key, k_Trigger, k_Queue, build);
    }

    void AddClimateDotFinish(loom::SequenceBuilder& seq,
                             loom::PassKey finish_key,
                             uint32_t partial_count,
                             uint32_t slot)
    {
        const auto build = [partial_count, slot](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "ClimateDotFinishCS");
            pass.BindByName(sc::ClimateDotFinishCS::Bindings);
            pass.StaticParams(ClimateDotFinishParams{ .partialCount = partial_count, .slot = slot });
            pass.DispatchThreads(k_ClimateReduceThreads, 1, 1);
        };
        seq.AddDispatch(finish_key, k_Trigger, k_Queue, build);
    }

    void AddClimateDotFinish2(loom::SequenceBuilder& seq,
                              loom::PassKey finish_key,
                              uint32_t partial_count,
                              uint32_t slot_a,
                              uint32_t slot_b)
    {
        const auto build = [partial_count, slot_a, slot_b](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "ClimateDotFinish2CS");
            pass.BindByName(sc::ClimateDotFinish2CS::Bindings);
            pass.StaticParams(ClimateDotFinish2Params{ .partialCount = partial_count, .slotA = slot_a, .slotB = slot_b });
            pass.DispatchThreads(k_ClimateReduceThreads, 1, 1);
        };
        seq.AddDispatch(finish_key, k_Trigger, k_Queue, build);
    }

    void AddClimateBicgScalars(loom::SequenceBuilder& seq, loom::PassKey pass_key, uint32_t mode)
    {
        const auto build = [mode](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "ClimateBicgScalarsCS");
            pass.BindByName(sc::ClimateBicgScalarsCS::Bindings);
            pass.StaticParams(ClimateBicgScalarsParams{ .mode = mode });
            pass.DispatchThreads(1, 1, 1);
        };
        seq.AddDispatch(pass_key, k_Trigger, k_Queue, build);
    }

    void EmitApplyCommon(const SolverOpNames& ops,
                         const ClimateGpuGraphConfig& cfg,
                         loom::GraphBuilder& graph,
                         loom::SequenceBuilder& seq,
                         std::string_view pass_prefix,
                         loom::ResourceKey<loom::Buffer> x,
                         loom::ResourceKey<loom::Buffer> y)
    {
        const int32_t cells = cfg.LevelCells[0];
        const loom::PassKey key = loom::PassKey::FromName(graph, std::format("{}Apply", pass_prefix));
        const auto build = [&ops, x, y, cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", ops.ApplyEntry);
            pass.BindByName(ops.ApplyBindings);
            pass.Bind(ops.VecSrcBind, x);
            pass.Bind(ops.VecDstBind, y, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };
        seq.AddDispatch(key, k_Trigger, k_Queue, build);
    }

    void EmitApplyDot1Common(const SolverOpNames& ops,
                             const ClimateGpuGraphConfig& cfg,
                             loom::GraphBuilder& graph,
                             loom::SequenceBuilder& seq,
                             std::string_view pass_prefix,
                             loom::ResourceKey<loom::Buffer> x,
                             loom::ResourceKey<loom::Buffer> y,
                             loom::ResourceKey<loom::Buffer> dot_vec,
                             uint32_t slot)
    {
        const int32_t cells = cfg.LevelCells[0];
        const uint32_t partialCount = static_cast<uint32_t>(cfg.PartialCount);
        const loom::PassKey partialKey = loom::PassKey::FromName(graph, std::format("{}ApplyDot1", pass_prefix));
        const loom::PassKey finishKey = loom::PassKey::FromName(graph, std::format("{}ApplyDot1Finish", pass_prefix));
        const auto buildPartial = [&ops, x, y, dot_vec, cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", ops.ApplyDot1Entry);
            pass.BindByName(ops.ApplyDot1Bindings);
            pass.Bind(ops.VecSrcBind, x);
            pass.Bind(ops.VecDstBind, y, loom::AccessModifier::WriteOnly);
            pass.Bind(ops.DotABind, dot_vec);
            pass.DispatchThreads(cells, 1, 1);
        };
        seq.AddDispatch(partialKey, k_Trigger, k_Queue, buildPartial);
        AddClimateDotFinish(seq, finishKey, partialCount, slot);
    }

    void EmitApplyDot2Common(const SolverOpNames& ops,
                             const ClimateGpuGraphConfig& cfg,
                             loom::GraphBuilder& graph,
                             loom::SequenceBuilder& seq,
                             std::string_view pass_prefix,
                             loom::ResourceKey<loom::Buffer> x,
                             loom::ResourceKey<loom::Buffer> y,
                             loom::ResourceKey<loom::Buffer> dot_vec,
                             uint32_t slot_a,
                             uint32_t slot_b)
    {
        const int32_t cells = cfg.LevelCells[0];
        const uint32_t partialCount = static_cast<uint32_t>(cfg.PartialCount);
        const loom::PassKey partialKey = loom::PassKey::FromName(graph, std::format("{}ApplyDot2", pass_prefix));
        const loom::PassKey finishKey = loom::PassKey::FromName(graph, std::format("{}ApplyDot2Finish", pass_prefix));
        const auto buildPartial = [&ops, x, y, dot_vec, cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", ops.ApplyDot2Entry);
            pass.BindByName(ops.ApplyDot2Bindings);
            pass.Bind(ops.VecSrcBind, x);
            pass.Bind(ops.VecDstBind, y, loom::AccessModifier::WriteOnly);
            pass.Bind(ops.DotABind, dot_vec);
            pass.DispatchThreads(cells, 1, 1);
        };
        seq.AddDispatch(partialKey, k_Trigger, k_Queue, buildPartial);
        AddClimateDotFinish2(seq, finishKey, partialCount, slot_a, slot_b);
    }

    void EmitBicgUpdateToMgBCommon(const SolverOpNames& ops,
                                   const ClimateGpuGraphConfig& cfg,
                                   loom::SequenceBuilder& seq,
                                   loom::PassKey pass_key,
                                   std::string_view entry,
                                   std::span<const std::string_view> bindings,
                                   loom::ResourceKey<loom::Buffer> mg_b)
    {
        const int32_t cells = cfg.LevelCells[0];
        const auto build = [&ops, entry, bindings, mg_b, cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", entry);
            pass.BindByName(bindings);
            pass.Bind(ops.VecDstBind, mg_b, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };
        seq.AddDispatch(pass_key, k_Trigger, k_Queue, build);
    }

    void EmitBicgUpdateXRDot2Common(const SolverOpNames& ops,
                                    const ClimateGpuGraphConfig& cfg,
                                    loom::GraphBuilder& graph,
                                    loom::SequenceBuilder& seq,
                                    std::string_view pass_prefix,
                                    uint32_t slot_rr,
                                    uint32_t slot_rho_new)
    {
        const int32_t cells = cfg.LevelCells[0];
        const uint32_t partialCount = static_cast<uint32_t>(cfg.PartialCount);
        const loom::PassKey partialKey = loom::PassKey::FromName(graph, std::format("{}Dot2", pass_prefix));
        const loom::PassKey finishKey = loom::PassKey::FromName(graph, std::format("{}Dot2Finish", pass_prefix));
        AddClimateDispatch(seq, partialKey, ops.BicgXRDot2Entry, ops.BicgXRDot2Bindings, cells);
        AddClimateDotFinish2(seq, finishKey, partialCount, slot_rr, slot_rho_new);
    }

    void EmitInitResidualCommon(const SolverOpNames& ops,
                                const ClimateGpuGraphConfig& cfg,
                                loom::GraphBuilder& graph,
                                loom::SequenceBuilder& seq,
                                std::string_view pass_prefix,
                                loom::ResourceKey<loom::Buffer> b,
                                loom::ResourceKey<loom::Buffer> x,
                                loom::ResourceKey<loom::Buffer> r)
    {
        const int32_t cells = cfg.LevelCells[0];
        const loom::PassKey key = loom::PassKey::FromName(graph, std::format("{}Residual", pass_prefix));
        const auto build = [&ops, b, x, r, cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", ops.InitResidEntry);
            pass.BindByName(ops.InitResidBindings);
            pass.Bind(ops.VecSrcBind, b);
            pass.Bind(ops.BiXInBind, x);
            pass.Bind(ops.BiROutBind, r, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };
        seq.AddDispatch(key, k_Trigger, k_Queue, build);
    }

    void EmitVecCopyCommon(const SolverOpNames& ops,
                           loom::SequenceBuilder& seq,
                           loom::PassKey pass_key,
                           loom::ResourceKey<loom::Buffer> src,
                           loom::ResourceKey<loom::Buffer> dst,
                           int32_t cells)
    {
        const auto build = [&ops, src, dst, cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", ops.VecCopyEntry);
            pass.BindByName(ops.VecCopyBindings);
            pass.Bind(ops.VecSrcBind, src);
            pass.Bind(ops.VecDstBind, dst, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };
        seq.AddDispatch(pass_key, k_Trigger, k_Queue, build);
    }

    void EmitVecZeroCommon(const SolverOpNames& ops,
                           loom::SequenceBuilder& seq,
                           loom::PassKey pass_key,
                           loom::ResourceKey<loom::Buffer> vec,
                           int32_t cells)
    {
        const auto build = [&ops, vec, cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", ops.VecZeroEntry);
            pass.BindByName(ops.VecZeroBindings);
            pass.Bind(ops.VecDstBind, vec, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };
        seq.AddDispatch(pass_key, k_Trigger, k_Queue, build);
    }

    void EmitDotProductCommon(const SolverOpNames& ops,
                              const ClimateGpuGraphConfig& cfg,
                              loom::SequenceBuilder& seq,
                              loom::PassKey partial_key,
                              loom::PassKey finish_key,
                              loom::ResourceKey<loom::Buffer> a,
                              loom::ResourceKey<loom::Buffer> b,
                              uint32_t slot)
    {
        const int32_t cells = cfg.LevelCells[0];
        const uint32_t partialCount = static_cast<uint32_t>(cfg.PartialCount);
        const auto buildPartial = [&ops, a, b, cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", ops.DotPartialEntry);
            pass.BindByName(ops.DotPartialBindings);
            pass.Bind(ops.DotABind, a);
            pass.Bind(ops.DotBBind, b);
            pass.DispatchThreads(cells, 1, 1);
        };
        seq.AddDispatch(partial_key, k_Trigger, k_Queue, buildPartial);
        AddClimateDotFinish(seq, finish_key, partialCount, slot);
    }

    void EmitPreSmoothCommon(const SolverOpNames& ops,
                             loom::SequenceBuilder& seq,
                             loom::PassKey pass_key,
                             loom::ResourceKey<loom::Buffer> mg_x,
                             loom::ResourceKey<loom::Buffer> mg_x_scratch,
                             int32_t cells,
                             int32_t sweeps)
    {
        const auto preSweep = [&ops, mg_x, mg_x_scratch, cells, sweeps](
            loom::DispatchBuilder& pass, const loom::Iteration& iteration)
        {
            const int32_t idx = static_cast<int32_t>(iteration.Index);
            const bool dstIsX = ((sweeps - 1 - idx) % 2 == 0);
            const loom::ResourceKey<loom::Buffer> dst = dstIsX ? mg_x : mg_x_scratch;
            const loom::ResourceKey<loom::Buffer> src = dstIsX ? mg_x_scratch : mg_x;

            if (idx == 0)
            {
                pass.Shader("ClimateSphere", ops.JacobiZeroEntry);
                pass.BindByName(ops.JacobiZeroBindings);
                pass.Bind(ops.VecDstBind, dst, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(cells, 1, 1);
            }
            else
            {
                pass.Shader("ClimateSphere", ops.JacobiSweepEntry);
                pass.BindByName(ops.JacobiSweepBindings);
                pass.Bind(ops.VecSrcBind, src);
                pass.Bind(ops.VecDstBind, dst, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(cells, 1, 1);
            }
        };
        seq.AddIterated(pass_key, static_cast<uint32_t>(sweeps), k_Trigger, k_Queue, preSweep);
    }

    void EmitPostSmoothCommon(const SolverOpNames& ops,
                              loom::SequenceBuilder& seq,
                              loom::PassKey pass_key,
                              loom::ResourceKey<loom::Buffer> mg_x,
                              loom::ResourceKey<loom::Buffer> mg_x_scratch,
                              int32_t cells,
                              int32_t sweeps)
    {
        const uint32_t totalSteps = static_cast<uint32_t>((sweeps % 2 == 0) ? sweeps : (sweeps + 1));
        const auto postSweep = [&ops, mg_x, mg_x_scratch, cells, sweeps](
            loom::DispatchBuilder& pass, const loom::Iteration& iteration)
        {
            const int32_t idx = static_cast<int32_t>(iteration.Index);

            if (idx == sweeps)
            {
                pass.Shader("ClimateSphere", ops.VecCopyEntry);
                pass.BindByName(ops.VecCopyBindings);
                pass.Bind(ops.VecSrcBind, mg_x_scratch);
                pass.Bind(ops.VecDstBind, mg_x, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(cells, 1, 1);
                return;
            }

            const bool dstIsX = (idx % 2 == 1);
            const loom::ResourceKey<loom::Buffer> src = dstIsX ? mg_x_scratch : mg_x;
            const loom::ResourceKey<loom::Buffer> dst = dstIsX ? mg_x : mg_x_scratch;

            pass.Shader("ClimateSphere", ops.JacobiSweepEntry);
            pass.BindByName(ops.JacobiSweepBindings);
            pass.Bind(ops.VecSrcBind, src);
            pass.Bind(ops.VecDstBind, dst, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };
        seq.AddIterated(pass_key, totalSteps, k_Trigger, k_Queue, postSweep);
    }

    void EmitProlongAddCommon(const SolverOpNames& ops,
                              loom::SequenceBuilder& seq,
                              loom::PassKey pass_key,
                              loom::ResourceKey<loom::Buffer> fine_mg_x,
                              loom::ResourceKey<loom::Buffer> coarse_mg_x,
                              int32_t fine_cells)
    {
        const auto build = [&ops, fine_mg_x, coarse_mg_x, fine_cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", ops.ProlongAddEntry);
            pass.BindByName(ops.ProlongAddBindings);
            pass.Bind(ops.VecRwBind, fine_mg_x);
            pass.Bind(ops.CoarseMgXBind, coarse_mg_x);
            pass.DispatchThreads(fine_cells, 1, 1);
        };
        seq.AddDispatch(pass_key, k_Trigger, k_Queue, build);
    }

    void EmitCoarsestSolveCommon(const SolverOpNames& ops,
                                 loom::SequenceBuilder& seq,
                                 loom::PassKey pass_key,
                                 loom::ResourceKey<loom::Buffer> coarsest_mg_x)
    {
        const auto build = [&ops, coarsest_mg_x](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", ops.DirectSolveEntry);
            pass.BindByName(ops.DirectSolveBindings);
            pass.Bind(ops.VecDstBind, coarsest_mg_x, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(k_ClimateDirectThreads, 1, 1);
        };
        seq.AddDispatch(pass_key, k_Trigger, k_Queue, build);
    }

    void EmitRefineResidualCommon(const SolverOpNames& ops,
                                  const ClimateGpuGraphConfig& cfg,
                                  loom::GraphBuilder& graph,
                                  loom::SequenceBuilder& seq,
                                  std::string_view pass_prefix)
    {
        const int32_t cells = cfg.LevelCells[0];
        AddClimateDispatch(seq,
                           loom::PassKey::FromName(graph, std::format("{}Resid", pass_prefix)),
                           ops.RefineResidEntry,
                           ops.RefineResidBindings,
                           cells);
        EmitDotProductCommon(ops,
                             cfg,
                             seq,
                             loom::PassKey::FromName(graph, std::format("{}DotBBPartial", pass_prefix)),
                             loom::PassKey::FromName(graph, std::format("{}DotBBFinish", pass_prefix)),
                             ops.OuterBKey,
                             ops.OuterBKey,
                             planet::solver::k_BicgSlotBB);
        EmitDotProductCommon(ops,
                             cfg,
                             seq,
                             loom::PassKey::FromName(graph, std::format("{}DotRRPartial", pass_prefix)),
                             loom::PassKey::FromName(graph, std::format("{}DotRRFinish", pass_prefix)),
                             ops.BiBKey,
                             ops.BiBKey,
                             planet::solver::k_BicgSlotRR);
    }

    void EmitRefineAccumulateCommon(const SolverOpNames& ops,
                                    const ClimateGpuGraphConfig& cfg,
                                    loom::GraphBuilder& graph,
                                    loom::SequenceBuilder& seq,
                                    std::string_view pass_prefix)
    {
        const int32_t cells = cfg.LevelCells[0];
        AddClimateDispatch(seq,
                           loom::PassKey::FromName(graph, std::format("{}Accum", pass_prefix)),
                           ops.RefineAccumEntry,
                           ops.RefineAccumBindings,
                           cells);
        AddClimateDispatch(seq,
                           loom::PassKey::FromName(graph, std::format("{}Resid", pass_prefix)),
                           ops.RefineResidEntry,
                           ops.RefineResidBindings,
                           cells);
        EmitDotProductCommon(ops,
                             cfg,
                             seq,
                             loom::PassKey::FromName(graph, std::format("{}DotRRPartial", pass_prefix)),
                             loom::PassKey::FromName(graph, std::format("{}DotRRFinish", pass_prefix)),
                             ops.BiBKey,
                             ops.BiBKey,
                             planet::solver::k_BicgSlotRR);
    }

    void EmitBicgScalarsHook(void* /*user_data*/,
                             loom::SequenceBuilder& seq,
                             loom::PassKey pass_key,
                             uint32_t mode)
    {
        AddClimateBicgScalars(seq, pass_key, mode);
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
        const auto build = [fine, coarseCells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "ScalarResRestrictCS");
            pass.BindByName(sc::ScalarResRestrictCS::Bindings);
            pass.Bind("ScalarCross.FineDiag", fine.Diag);
            pass.Bind("ScalarCross.FineNbr03", fine.Nbr03);
            pass.Bind("ScalarCross.FineNbr47", fine.Nbr47);
            pass.Bind("ScalarCross.FineOffH", fine.OffH);
            pass.Bind("ScalarCross.FineRowScale", fine.RowScale);
            pass.Bind("ScalarCross.FineActiveMask", fine.ActiveMask);
            pass.Bind("ScalarCross.FineMgB", fine.MgB);
            pass.Bind("ScalarCross.FineMgX", fine.MgX);
            pass.DispatchThreads(coarseCells, 1, 1);
        };
        seq.AddDispatch(pass_key, k_Trigger, k_Queue, build);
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
        const auto build = [fine, coarseCells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "Block2ResRestrictCS");
            pass.BindByName(sc::Block2ResRestrictCS::Bindings);
            pass.Bind("BlockCross.FineDiag", fine.Diag);
            pass.Bind("ScalarCross.FineNbr03", fine.Nbr03);
            pass.Bind("ScalarCross.FineNbr47", fine.Nbr47);
            pass.Bind("BlockCross.FineOff00H", fine.Off00H);
            pass.Bind("BlockCross.FineOff11H", fine.Off11H);
            pass.Bind("BlockCross.FineRowScale", fine.RowScale);
            pass.Bind("BlockCross.FineMgB", fine.MgB);
            pass.Bind("BlockCross.FineMgX", fine.MgX);
            pass.DispatchThreads(coarseCells, 1, 1);
        };
        seq.AddDispatch(pass_key, k_Trigger, k_Queue, build);
    }
}
}
