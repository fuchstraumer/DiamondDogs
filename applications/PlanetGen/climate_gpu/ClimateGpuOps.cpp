#include "ClimateGpuOps.hpp"
#include "Declarations.hpp"
#include "GraphBuilder.hpp"
#include "Iteration.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "SequenceBuilder.hpp"
#include "ShaderLibrary.host.hpp"
#include "StencilSystem.hpp"
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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

    // Scalar GpuSolverHooks callbacks.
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

    // 2x2 Block GpuSolverHooks callbacks.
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

ClimateGpuGraphConfig MakeClimateGpuGraphConfig(uint32_t order,
                                                int32_t pre_sweeps,
                                                int32_t post_sweeps,
                                                planet::solver::GpuCycleKind cycle_kind,
                                                int32_t w_cycle_start_level,
                                                bool enable_scalar,
                                                bool enable_block2)
{
    const uint32_t clampedOrder = (order >= k_ClimateCoarsestOrder) ? order : k_ClimateCoarsestOrder;
    const int32_t levelCount = static_cast<int32_t>(clampedOrder - k_ClimateCoarsestOrder + 1u);

    std::vector<int32_t> levelCells;
    levelCells.reserve(static_cast<size_t>(levelCount));

    for (int32_t level = 0; level < levelCount; ++level)
    {
        const uint32_t levelOrder = clampedOrder - static_cast<uint32_t>(level);
        const int32_t cells = 12 * (1 << (2u * levelOrder));
        levelCells.push_back(cells);
    }

    const int32_t partialCount = (levelCells[0] + k_ClimateReduceThreads - 1) / k_ClimateReduceThreads;

    return ClimateGpuGraphConfig
    {
        .Order = clampedOrder,
        .LevelCount = levelCount,
        .LevelCells = std::move(levelCells),
        .PartialCount = partialCount,
        .PreSweeps = pre_sweeps,
        .PostSweeps = post_sweeps,
        .CycleKind = cycle_kind,
        .WCycleStartLevel = w_cycle_start_level,
        .EnableScalar = enable_scalar,
        .EnableBlock2 = enable_block2,
    };
}

ClimateGpuUniforms MakeClimateLevelUniforms(const ClimateGpuGraphConfig& config,
                                            int32_t level,
                                            int32_t stencil_size,
                                            uint32_t flags,
                                            float coarse_off_scale,
                                            float jacobi_omega) noexcept
{
    const int32_t cells = config.LevelCells[static_cast<size_t>(level)];
    const int32_t coarseCells = (level + 1 < config.LevelCount)
        ? config.LevelCells[static_cast<size_t>(level + 1)]
        : 0;
    const int32_t partials = (cells + k_ClimateReduceThreads - 1) / k_ClimateReduceThreads;

    return ClimateGpuUniforms
    {
        .CellCount = static_cast<uint32_t>(cells),
        .CoarseCellCount = static_cast<uint32_t>(coarseCells),
        .StencilSize = static_cast<uint32_t>(stencil_size),
        .Flags = flags,
        .CoarseOffScale = coarse_off_scale,
        .JacobiOmega = jacobi_omega,
        .PartialCount = static_cast<uint32_t>(partials),
        .Pad0 = 0u,
    };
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

void PackScalarSystemForGpu(const ScalarLinearSystem& sys,
                            std::vector<uint32_t>& out_nbr03,
                            std::vector<uint32_t>& out_nbr47,
                            std::vector<float>& out_off03,
                            std::vector<float>& out_off47,
                            std::vector<uint32_t>& out_active_mask)
{
    const int32_t cellCount = sys.CellCount;
    const size_t n = static_cast<size_t>(cellCount);
    const int32_t stencil = sys.StencilSize;
    const bool hasMask = !sys.ActiveMask.empty();

    out_nbr03.resize(n * 4u);
    out_nbr47.resize(n * 4u);
    out_off03.resize(n * 4u);
    out_off47.resize(n * 4u);
    out_active_mask.resize(n);

    // Pure AoS marshaling (zero arithmetic; SIMD exception (a) / no ALU ops).
    for (int32_t i = 0; i < cellCount; ++i)
    {
        const size_t si = static_cast<size_t>(i);
        const size_t base = si * 4u;
        const uint32_t selfIdx = static_cast<uint32_t>(i);
        out_active_mask[si] = hasMask ? static_cast<uint32_t>(sys.ActiveMask[si]) : 1u;

        for (int32_t e = 0; e < 4; ++e)
        {
            const size_t se = static_cast<size_t>(e);
            const int32_t nb = (e < stencil) ? sys.Nbr[se][si] : -1;
            const bool valid = (nb >= 0 && nb < cellCount);
            out_nbr03[base + se] = valid ? static_cast<uint32_t>(nb) : selfIdx;
            out_off03[base + se] = (valid && e < stencil) ? sys.Off[se][si] : 0.0f;
        }

        for (int32_t e = 0; e < 4; ++e)
        {
            const int32_t slot = e + 4;
            const size_t se = static_cast<size_t>(slot);
            const int32_t nb = (slot < stencil) ? sys.Nbr[se][si] : -1;
            const bool valid = (nb >= 0 && nb < cellCount);
            out_nbr47[base + static_cast<size_t>(e)] = valid ? static_cast<uint32_t>(nb) : selfIdx;
            out_off47[base + static_cast<size_t>(e)] = (valid && slot < stencil) ? sys.Off[se][si] : 0.0f;
        }
    }
}

void PackBlock2SystemForGpu(const Block2LinearSystem& sys,
                            std::vector<float>& out_diag,
                            std::vector<uint32_t>& out_nbr03,
                            std::vector<uint32_t>& out_nbr47,
                            std::vector<float>& out_off00_03,
                            std::vector<float>& out_off00_47,
                            std::vector<float>& out_off11_03,
                            std::vector<float>& out_off11_47)
{
    const int32_t cellCount = sys.CellCount;
    const size_t n = static_cast<size_t>(cellCount);
    const int32_t stencil = sys.StencilSize;
    const bool sharedOff = sys.SharedOffDiagonal;

    out_diag.resize(n * 4u);
    out_nbr03.resize(n * 4u);
    out_nbr47.resize(n * 4u);
    out_off00_03.resize(n * 4u);
    out_off00_47.resize(n * 4u);
    out_off11_03.resize(n * 4u);
    out_off11_47.resize(n * 4u);

    // Pure AoS marshaling (zero arithmetic; no ALU ops).
    for (int32_t i = 0; i < cellCount; ++i)
    {
        const size_t si = static_cast<size_t>(i);
        const size_t base = si * 4u;
        const uint32_t selfIdx = static_cast<uint32_t>(i);

        out_diag[base + 0u] = sys.D00[si];
        out_diag[base + 1u] = sys.D01[si];
        out_diag[base + 2u] = sys.D10[si];
        out_diag[base + 3u] = sys.D11[si];

        for (int32_t e = 0; e < 4; ++e)
        {
            const size_t se = static_cast<size_t>(e);
            const int32_t nb = (e < stencil) ? sys.Nbr[se][si] : -1;
            const bool valid = (nb >= 0 && nb < cellCount);
            const float o00 = (valid && e < stencil) ? sys.Off00[se][si] : 0.0f;
            const float o11 = sharedOff ? o00 : ((valid && e < stencil) ? sys.Off11[se][si] : 0.0f);
            out_nbr03[base + se] = valid ? static_cast<uint32_t>(nb) : selfIdx;
            out_off00_03[base + se] = o00;
            out_off11_03[base + se] = o11;
        }

        for (int32_t e = 0; e < 4; ++e)
        {
            const int32_t slot = e + 4;
            const size_t se = static_cast<size_t>(slot);
            const size_t dstIdx = base + static_cast<size_t>(e);
            const int32_t nb = (slot < stencil) ? sys.Nbr[se][si] : -1;
            const bool valid = (nb >= 0 && nb < cellCount);
            const float o00 = (valid && slot < stencil) ? sys.Off00[se][si] : 0.0f;
            const float o11 = sharedOff ? o00 : ((valid && slot < stencil) ? sys.Off11[se][si] : 0.0f);
            out_nbr47[dstIdx] = valid ? static_cast<uint32_t>(nb) : selfIdx;
            out_off00_47[dstIdx] = o00;
            out_off11_47[dstIdx] = o11;
        }
    }
}

void PackDoubleToDekkerScalar(std::span<const double> x, std::span<float> out_hi_lo) noexcept
{
    const int32_t count = static_cast<int32_t>(x.size());

    // AoS marshaling with 1 subtraction per element (double -> float2 hi/lo).
    for (int32_t i = 0; i < count; ++i)
    {
        const size_t si = static_cast<size_t>(i);
        const double val = x[si];
        const float hi = static_cast<float>(val);
        const float lo = static_cast<float>(val - static_cast<double>(hi));
        out_hi_lo[si * 2u] = hi;
        out_hi_lo[si * 2u + 1u] = lo;
    }
}

void UnpackDekkerScalarToDouble(std::span<const float> hi_lo, std::span<double> out_x) noexcept
{
    const int32_t count = static_cast<int32_t>(out_x.size());

    // AoS demarshaling with 1 addition per element (float2 hi/lo -> double).
    for (int32_t i = 0; i < count; ++i)
    {
        const size_t si = static_cast<size_t>(i);
        out_x[si] = static_cast<double>(hi_lo[si * 2u]) + static_cast<double>(hi_lo[si * 2u + 1u]);
    }
}

void PackDoubleToDekkerBlock2(std::span<const double> x0,
                              std::span<const double> x1,
                              std::span<float> out_x01_hilo) noexcept
{
    const int32_t count = static_cast<int32_t>(x0.size());

    // AoS marshaling with 2 subtractions per cell (double pair -> float4 hi/lo).
    for (int32_t i = 0; i < count; ++i)
    {
        const size_t si = static_cast<size_t>(i);
        const double v0 = x0[si];
        const float hi0 = static_cast<float>(v0);
        const float lo0 = static_cast<float>(v0 - static_cast<double>(hi0));

        const double v1 = x1[si];
        const float hi1 = static_cast<float>(v1);
        const float lo1 = static_cast<float>(v1 - static_cast<double>(hi1));

        const size_t base = si * 4u;
        out_x01_hilo[base + 0u] = hi0;
        out_x01_hilo[base + 1u] = lo0;
        out_x01_hilo[base + 2u] = hi1;
        out_x01_hilo[base + 3u] = lo1;
    }
}

void UnpackDekkerBlock2ToDouble(std::span<const float> x01_hilo,
                                std::span<double> out_x0,
                                std::span<double> out_x1) noexcept
{
    const int32_t count = static_cast<int32_t>(out_x0.size());

    // AoS demarshaling with 2 additions per cell (float4 hi/lo -> double pair).
    for (int32_t i = 0; i < count; ++i)
    {
        const size_t si = static_cast<size_t>(i);
        const size_t base = si * 4u;
        out_x0[si] = static_cast<double>(x01_hilo[base + 0u]) + static_cast<double>(x01_hilo[base + 1u]);
        out_x1[si] = static_cast<double>(x01_hilo[base + 2u]) + static_cast<double>(x01_hilo[base + 3u]);
    }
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

    // =========================================================================
    // Scalar hooks
    // =========================================================================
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

    // =========================================================================
    // 2x2 Block hooks
    // =========================================================================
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
