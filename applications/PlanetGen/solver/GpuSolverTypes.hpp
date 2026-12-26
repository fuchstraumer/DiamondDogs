#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SOLVER_GPU_SOLVER_TYPES_HPP
#define DIAMOND_DOGS_PLANETGEN_SOLVER_GPU_SOLVER_TYPES_HPP

#include "LoomKeys.hpp"
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace loom
{
class GraphBuilder;
class SequenceBuilder;
}

namespace planet::solver
{
inline constexpr int32_t k_BicgScalarCount = 16;

inline constexpr uint32_t k_BicgSlotRho = 0u;
inline constexpr uint32_t k_BicgSlotAlpha = 1u;
inline constexpr uint32_t k_BicgSlotOmega = 2u;
inline constexpr uint32_t k_BicgSlotRhoNew = 3u;
inline constexpr uint32_t k_BicgSlotR0V = 4u;
inline constexpr uint32_t k_BicgSlotTS = 5u;
inline constexpr uint32_t k_BicgSlotTT = 6u;
inline constexpr uint32_t k_BicgSlotRR = 7u;
inline constexpr uint32_t k_BicgSlotBB = 8u;
inline constexpr uint32_t k_BicgSlotBeta = 9u;

inline constexpr uint32_t k_BicgModeInit = 0u;
inline constexpr uint32_t k_BicgModeBetaRho = 1u;
inline constexpr uint32_t k_BicgModeAlpha = 2u;
inline constexpr uint32_t k_BicgModeOmega = 3u;
inline constexpr uint32_t k_BicgModeCopyRRToRhoNew = 4u;

enum class GpuCycleKind : uint8_t
{
    Invalid = 0,
    VCycle = 1,
    WCycle = 2,
};

enum class GpuMgDebugPoint : uint8_t
{
    Invalid = 0,
    InB = 1,
    AfterZeroX = 2,
    AfterPreX = 3,
    AfterPreR = 4,
    AfterResidualR = 5,
    AfterRestrictCoarseB = 6,
};

struct GpuSolverConfig
{
    int32_t LevelCount;
    std::span<const int32_t> LevelCells;
    int32_t PreSweeps;
    int32_t PostSweeps;
    GpuCycleKind CycleKind;
    int32_t WCycleStartLevel;
    int32_t BicgRestartIters;
    int32_t MaxIterations;
    double RelativeTolerance;
    int32_t MaxRefinementPasses;
    bool VerboseStats;
};

struct GpuSolverStats
{
    bool Converged;
    int32_t Iterations;
    int32_t RefinementPasses;
    double InitRelResidual;
    double TrueRelResidual;
    double SetupMs;
    double SolveMs;
};

struct GpuBicgBuffers
{
    loom::ResourceKey<loom::Buffer> X;
    loom::ResourceKey<loom::Buffer> B;
    loom::ResourceKey<loom::Buffer> R;
    loom::ResourceKey<loom::Buffer> R0;
    loom::ResourceKey<loom::Buffer> P;
    loom::ResourceKey<loom::Buffer> V;
    loom::ResourceKey<loom::Buffer> S;
    loom::ResourceKey<loom::Buffer> T;
    loom::ResourceKey<loom::Buffer> Ph;
    loom::ResourceKey<loom::Buffer> Sh;
    loom::ResourceKey<loom::Buffer> TopMgX;
    loom::ResourceKey<loom::Buffer> TopMgB;
};

struct GpuBicgGroupKeys
{
    std::string_view KeyPrefix;
    loom::PassGroupKey InitGroup;
    loom::PassGroupKey IterGroup;
    std::optional<loom::PassGroupKey> RefineInitGroup;
    std::optional<loom::PassGroupKey> RefineAccumGroup;
};

struct GpuSolverHooks
{
    void* UserData;

    // Optional: sets the Loom bind prefix for `level`. May be nullptr.
    void (*SetLevel)(void* user_data, loom::SequenceBuilder& seq, int32_t level);

    // Level-0 fine operator: y = A x.
    void (*EmitApplyOp)(void* user_data,
                        loom::GraphBuilder& graph,
                        loom::SequenceBuilder& seq,
                        std::string_view pass_prefix,
                        loom::ResourceKey<loom::Buffer> x,
                        loom::ResourceKey<loom::Buffer> y);

    // Level-0 initial residual: r = b - A x.
    void (*EmitInitResidual)(void* user_data,
                             loom::GraphBuilder& graph,
                             loom::SequenceBuilder& seq,
                             std::string_view pass_prefix,
                             loom::ResourceKey<loom::Buffer> b,
                             loom::ResourceKey<loom::Buffer> x,
                             loom::ResourceKey<loom::Buffer> r);

    // Copies `cells` elements from `src` to `dst`.
    void (*EmitVecCopy)(void* user_data,
                        loom::SequenceBuilder& seq,
                        loom::PassKey pass_key,
                        loom::ResourceKey<loom::Buffer> src,
                        loom::ResourceKey<loom::Buffer> dst,
                        int32_t cells);

    // Zeroes `cells` elements of `vec`.
    void (*EmitVecZero)(void* user_data,
                        loom::SequenceBuilder& seq,
                        loom::PassKey pass_key,
                        loom::ResourceKey<loom::Buffer> vec,
                        int32_t cells);

    // Two-pass dot product (a, b) written to BicgScalars[slot].
    void (*EmitDotProduct)(void* user_data,
                           loom::SequenceBuilder& seq,
                           loom::PassKey partial_key,
                           loom::PassKey finish_key,
                           loom::ResourceKey<loom::Buffer> a,
                           loom::ResourceKey<loom::Buffer> b,
                           uint32_t slot);

    // Updates the 10-slot BiCGStab scalar state machine for `mode` (k_BicgMode*).
    void (*EmitBicgScalars)(void* user_data,
                            loom::SequenceBuilder& seq,
                            loom::PassKey pass_key,
                            uint32_t mode);

    // p = r + beta * (p - omega * v).
    void (*EmitBicgUpdateP)(void* user_data,
                            loom::SequenceBuilder& seq,
                            loom::PassKey pass_key);

    // s = r - alpha * v.
    void (*EmitBicgUpdateS)(void* user_data,
                            loom::SequenceBuilder& seq,
                            loom::PassKey pass_key);

    // x += alpha * ph + omega * sh; r = s - omega * t.
    void (*EmitBicgUpdateXR)(void* user_data,
                             loom::SequenceBuilder& seq,
                             loom::PassKey pass_key);

    // Zeroes MgX on `level` before pre-smoothing.
    void (*EmitMgZeroX)(void* user_data,
                        loom::SequenceBuilder& seq,
                        loom::PassKey pass_key,
                        int32_t level);

    // Pre-smoothing sweeps on `level`.
    void (*EmitMgPreSmooth)(void* user_data,
                            loom::SequenceBuilder& seq,
                            loom::PassKey pass_key,
                            int32_t level,
                            int32_t sweeps);

    // Post-smoothing sweeps on `level`.
    void (*EmitMgPostSmooth)(void* user_data,
                             loom::SequenceBuilder& seq,
                             loom::PassKey pass_key,
                             int32_t level,
                             int32_t sweeps);

    // Optional: residual r = b - A x on `level`. May be nullptr if EmitMgRestrict fuses residual+restrict.
    void (*EmitMgResidual)(void* user_data,
                           loom::GraphBuilder& graph,
                           loom::SequenceBuilder& seq,
                           std::string_view pass_prefix,
                           int32_t level);

    // Restricts fine-level residual (or fused residual+restrict) to coarse-level RHS.
    void (*EmitMgRestrict)(void* user_data,
                           loom::SequenceBuilder& seq,
                           loom::PassKey pass_key,
                           int32_t fine_level,
                           int32_t coarse_level);

    // Prolongates coarse-level correction and adds to fine-level MgX.
    void (*EmitMgProlongAdd)(void* user_data,
                             loom::SequenceBuilder& seq,
                             loom::PassKey pass_key,
                             int32_t fine_level,
                             int32_t coarse_level);

    // Coarsest-level direct solve (e.g. 48x48 scalar or 96x96 block2 inverse apply).
    void (*EmitMgCoarsestSolve)(void* user_data,
                                loom::SequenceBuilder& seq,
                                loom::PassKey pass_key,
                                int32_t coarsest_level);

    // Optional: debug-copy hook for Continuum --dump-groups. May be nullptr.
    void (*EmitMgDebugCopy)(void* user_data,
                            loom::GraphBuilder& graph,
                            loom::SequenceBuilder& seq,
                            std::string_view tag,
                            int32_t level,
                            GpuMgDebugPoint point);

    // Optional: outer Dekker double-float residual init (r_outer = b_outer - A x_outer, dx = 0, norms).
    void (*EmitRefineResidual)(void* user_data,
                               loom::GraphBuilder& graph,
                               loom::SequenceBuilder& seq,
                               std::string_view pass_prefix);

    // Optional: outer Dekker double-float solution update (x_outer += dx, recompute outer residual norm).
    void (*EmitRefineAccumulate)(void* user_data,
                                 loom::GraphBuilder& graph,
                                 loom::SequenceBuilder& seq,
                                 std::string_view pass_prefix);

    // Optional: fused Level-0 apply + single dot: y = A x, BicgScalars[slot] = dot(dot_vec, y).
    void (*EmitApplyDot1)(void* user_data,
                          loom::GraphBuilder& graph,
                          loom::SequenceBuilder& seq,
                          std::string_view pass_prefix,
                          loom::ResourceKey<loom::Buffer> x,
                          loom::ResourceKey<loom::Buffer> y,
                          loom::ResourceKey<loom::Buffer> dot_vec,
                          uint32_t slot);

    // Optional: fused Level-0 apply + dual dot: y = A x, BicgScalars[slot_a] = dot(y, dot_vec),
    // BicgScalars[slot_b] = dot(y, y).
    void (*EmitApplyDot2)(void* user_data,
                          loom::GraphBuilder& graph,
                          loom::SequenceBuilder& seq,
                          std::string_view pass_prefix,
                          loom::ResourceKey<loom::Buffer> x,
                          loom::ResourceKey<loom::Buffer> y,
                          loom::ResourceKey<loom::Buffer> dot_vec,
                          uint32_t slot_a,
                          uint32_t slot_b);

    // Optional: fused p update + copy to TopMgB (skips separate CopyPToB).
    void (*EmitBicgUpdatePToMgB)(void* user_data,
                                 loom::SequenceBuilder& seq,
                                 loom::PassKey pass_key,
                                 loom::ResourceKey<loom::Buffer> mg_b);

    // Optional: fused s update + copy to TopMgB (skips separate CopySToB).
    void (*EmitBicgUpdateSToMgB)(void* user_data,
                                 loom::SequenceBuilder& seq,
                                 loom::PassKey pass_key,
                                 loom::ResourceKey<loom::Buffer> mg_b);

    // Optional: fused XR update + dot(r, r) + dot(r0, r) (skips DotRR and next-iter DotR0R).
    void (*EmitBicgUpdateXRDot2)(void* user_data,
                                 loom::GraphBuilder& graph,
                                 loom::SequenceBuilder& seq,
                                 std::string_view pass_prefix,
                                 uint32_t slot_rr,
                                 uint32_t slot_rho_new);
};
}

#endif // !DIAMOND_DOGS_PLANETGEN_SOLVER_GPU_SOLVER_TYPES_HPP
