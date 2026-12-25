#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_STENCIL_SYSTEM_HPP
#define DIAMOND_DOGS_PLANET_GEN_STENCIL_SYSTEM_HPP
#include "ClimateTypes.hpp"
#include <array>
#include <atomic>
#include <cstdint>
#include <span>
#include <thread>
#include <vector>

namespace planet::climate
{
inline constexpr int32_t k_MaxStencilSize = 8;
inline constexpr int32_t k_SolverFloatLanes = 8;
inline constexpr int32_t k_SolverDoubleLanes = 4;
inline constexpr int32_t k_SolverParallelMinBlocks = 8192;
inline constexpr double k_SolverTiny = 1e-30;

// Sparse finite-volume scalar system on nested HEALPix (4-neighbor FV or 8-neighbor cotangent):
// (A x)[i] = Diag[i] * x[i] + sum_{e=0..StencilSize-1} Off[e][i] * x[Nbr[e][i]].
// When ActiveMask is non-empty, 0 marks Dirichlet cells excluded from coarse-level aggregation.
struct ScalarLinearSystem
{
    uint32_t Order{ 0u };
    int32_t CellCount{ 0 };
    int32_t StencilSize{ 4 };
    float CoarseOffScale{ 0.5f };
    std::vector<float> Diag;
    std::array<std::vector<int32_t>, k_MaxStencilSize> Nbr;
    std::array<std::vector<float>, k_MaxStencilSize> Off;
    std::vector<uint8_t> ActiveMask;
};

// Sparse finite-volume 2x2 block system on nested HEALPix (e.g. complex harmonics or 2-species moisture).
// Off-diagonal coupling is per-component only (all cross-component coupling is local in D01/D10):
// (A x)_0[i] = D00[i]*x0[i] + D01[i]*x1[i] + sum_e Off00[e][i]*x0[j]
// (A x)_1[i] = D10[i]*x0[i] + D11[i]*x1[i] + sum_e Off11[e][i]*x1[j].
// When SharedOffDiagonal is true, Off11 is unused and Off00 is shared by both components.
struct Block2LinearSystem
{
    uint32_t Order{ 0u };
    int32_t CellCount{ 0 };
    int32_t StencilSize{ 4 };
    float CoarseOffScale{ 0.5f };
    bool SharedOffDiagonal{ false };
    std::vector<float> D00;
    std::vector<float> D01;
    std::vector<float> D10;
    std::vector<float> D11;
    std::array<std::vector<int32_t>, k_MaxStencilSize> Nbr;
    std::array<std::vector<float>, k_MaxStencilSize> Off00;
    std::array<std::vector<float>, k_MaxStencilSize> Off11;
};

struct ScalarTraits
{
    static constexpr int32_t k_Components = 1;
    static constexpr bool k_SharedOff = true;
    static constexpr int32_t k_DiagFloatsPerLane = 2;
    static constexpr int32_t k_OffMultiplier = 1;
};

struct Block2SharedTraits
{
    static constexpr int32_t k_Components = 2;
    static constexpr bool k_SharedOff = true;
    static constexpr int32_t k_DiagFloatsPerLane = 8;
    static constexpr int32_t k_OffMultiplier = 1;
};

struct Block2SeparateTraits
{
    static constexpr int32_t k_Components = 2;
    static constexpr bool k_SharedOff = false;
    static constexpr int32_t k_DiagFloatsPerLane = 8;
    static constexpr int32_t k_OffMultiplier = 2;
};

// AoSoA-8 packed level layout shared across scalar and 2x2 block multigrid hierarchies.
struct PackedStencilLevel
{
    int32_t CellCount{ 0 };
    int32_t StencilSize{ 0 };
    bool SharedOffDiagonal{ true };
    std::vector<float> DiagAndInv;
    std::vector<int32_t> Nbr;
    std::vector<float> Off;
    std::vector<uint8_t> ActiveMask;
};

using PackedScalarLevel = PackedStencilLevel;
using PackedBlock2Level = PackedStencilLevel;

struct ScalarMgHierarchy
{
    const ScalarLinearSystem* Finest{ nullptr };
    std::vector<PackedScalarLevel> Levels;
};

struct Block2MgHierarchy
{
    const Block2LinearSystem* Finest{ nullptr };
    std::vector<PackedBlock2Level> Levels;
};

struct ScalarSolverWorkspace
{
    std::vector<std::vector<float>> X;
    std::vector<std::vector<float>> Rhs;
    std::vector<std::vector<float>> Scratch;
    std::vector<double> B;
    std::vector<double> R;
    std::vector<double> RHat;
    std::vector<double> P;
    std::vector<double> V;
    std::vector<double> S;
    std::vector<double> T;
    std::vector<double> PHat;
    std::vector<double> SHat;
};

// X01 and Scratch01 interleave (x0, x1) pairs so both components share one cache line on gathers.
struct Block2SolverWorkspace
{
    std::vector<std::vector<float>> X01;
    std::vector<std::vector<float>> Scratch01;
    std::vector<std::vector<float>> Rhs0;
    std::vector<std::vector<float>> Rhs1;
    std::vector<double> B0;
    std::vector<double> B1;
    std::vector<double> R0;
    std::vector<double> R1;
    std::vector<double> RHat0;
    std::vector<double> RHat1;
    std::vector<double> P0;
    std::vector<double> P1;
    std::vector<double> V0;
    std::vector<double> V1;
    std::vector<double> S0;
    std::vector<double> S1;
    std::vector<double> T0;
    std::vector<double> T1;
    std::vector<double> PHat0;
    std::vector<double> PHat1;
    std::vector<double> SHat0;
    std::vector<double> SHat1;
};

using BlockRangeFn = void (*)(const void*, int32_t, int32_t) noexcept;

// Lock-free fork-join worker team using atomics with spin-wait and atomic::wait.
class SolverTeam final
{
public:
    explicit SolverTeam(int32_t thread_count);
    ~SolverTeam();

    SolverTeam(const SolverTeam&) = delete;
    SolverTeam& operator=(const SolverTeam&) = delete;

    void RunBlocks(int32_t block_count, BlockRangeFn fn, const void* ctx) noexcept;

private:
    void workerLoop(int32_t worker_idx) noexcept;

    int32_t workerCount{ 1 };
    std::atomic<int32_t> generation{ 0 };
    std::atomic<int32_t> doneCount{ 0 };
    std::atomic<bool> stop{ false };
    BlockRangeFn taskFn{ nullptr };
    const void* taskCtx{ nullptr };
    int32_t totalBlocks{ 0 };
    std::vector<std::jthread> workers;
};

template<typename Traits>
[[nodiscard]] PackedStencilLevel PackLevel(const ScalarLinearSystem& sys);

template<typename Traits>
[[nodiscard]] PackedStencilLevel PackBlock2LevelImpl(const Block2LinearSystem& sys);

[[nodiscard]] ScalarMgHierarchy BuildScalarHierarchyImpl(const ScalarLinearSystem& sys,
                                                         const SolverParams& params);

[[nodiscard]] Block2MgHierarchy BuildBlock2HierarchyImpl(const Block2LinearSystem& sys,
                                                         const SolverParams& params);

void ApplyScalarDoubleUnpacked(const ScalarLinearSystem& sys,
                               std::span<const double> x,
                               std::span<double> out_ax) noexcept;

void ApplyBlock2DoubleUnpacked(const Block2LinearSystem& sys,
                               std::span<const double> x0,
                               std::span<const double> x1,
                               std::span<double> out_ax0,
                               std::span<double> out_ax1) noexcept;

template<typename Traits>
void ApplyDoublePacked(const PackedStencilLevel& lv,
                       std::array<std::span<const double>, Traits::k_Components> x,
                       std::array<std::span<double>, Traits::k_Components> out_ax,
                       SolverTeam& team) noexcept;

template<typename Traits>
void DampedJacobiPacked(const PackedStencilLevel& lv,
                        std::array<std::span<const float>, Traits::k_Components> rhs,
                        std::vector<float>& io_x,
                        std::vector<float>& io_scratch,
                        int32_t sweeps,
                        float omega,
                        bool zero_initial,
                        SolverTeam& team) noexcept;

template<typename Traits>
void ResidualAndRestrictPacked(const PackedStencilLevel& lv,
                               std::array<std::span<const float>, Traits::k_Components> rhs,
                               std::span<const float> x,
                               std::array<std::span<float>, Traits::k_Components> out_coarse_rhs,
                               SolverTeam& team) noexcept;

template<typename Traits>
void ProlongAddPacked(std::span<const float> coarse,
                      std::span<float> fine,
                      std::span<const uint8_t> fine_active_mask) noexcept;

void WidenInterleavedToDouble(std::span<const float> src01,
                              std::span<double> out0,
                              std::span<double> out1) noexcept;

void PrecondScalarImpl(const ScalarMgHierarchy& hierarchy,
                       ScalarSolverWorkspace& ws,
                       const SolverParams& params,
                       std::span<const double> in,
                       std::span<double> out,
                       SolverTeam& team) noexcept;

void PrecondBlock2Impl(const Block2MgHierarchy& hierarchy,
                       Block2SolverWorkspace& ws,
                       const SolverParams& params,
                       std::span<const double> in0,
                       std::span<const double> in1,
                       std::span<double> out0,
                       std::span<double> out1,
                       SolverTeam& team) noexcept;
}

#endif // !DIAMOND_DOGS_PLANET_GEN_STENCIL_SYSTEM_HPP
