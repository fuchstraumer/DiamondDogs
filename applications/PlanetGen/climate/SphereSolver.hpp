#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_SPHERE_SOLVER_HPP
#define DIAMOND_DOGS_PLANET_GEN_SPHERE_SOLVER_HPP
#include "ClimateTypes.hpp"
#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace planet::climate
{
// Sparse finite-volume scalar system on nested HEALPix (4-neighbor FV or 8-neighbor cotangent):
// (A x)[i] = Diag[i] * x[i] + sum_{e=0..StencilSize-1} Off[e][i] * x[Nbr[e][i]].
inline constexpr int32_t k_MaxStencilSize = 8;

struct ScalarLinearSystem
{
    uint32_t Order{ 0u };
    int32_t CellCount{ 0 };
    int32_t StencilSize{ 4 };
    float CoarseOffScale{ 0.5f };
    std::vector<float> Diag;
    std::array<std::vector<int32_t>, k_MaxStencilSize> Nbr;
    std::array<std::vector<float>, k_MaxStencilSize> Off;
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

// AoSoA-8 packed scalar level: collapses 2*StencilSize+2 SoA arrays into 3 sequential streams.
struct PackedScalarLevel
{
    int32_t CellCount{ 0 };
    int32_t StencilSize{ 0 };
    std::vector<float> DiagAndInv;
    std::vector<int32_t> Nbr;
    std::vector<float> Off;
};

// Immutable Galerkin multigrid hierarchy for a scalar operator; safe to share read-only across threads.
struct ScalarMgHierarchy
{
    const ScalarLinearSystem* Finest{ nullptr };
    std::vector<PackedScalarLevel> Levels;
};

// Mutable per-thread scratch buffers for scalar BiCGStab + MG solves.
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

// AoSoA-8 packed 2x2 block level: collapses up to 32 operator arrays into 3 sequential streams.
struct PackedBlock2Level
{
    int32_t CellCount{ 0 };
    int32_t StencilSize{ 0 };
    bool SharedOffDiagonal{ false };
    std::vector<float> DiagAndInv;
    std::vector<int32_t> Nbr;
    // todo-ship: Off is 50 MB of the 76 MB o8 MG operator (~66%); row-scaling the MG preconditioner by D^-1
    // would put Off in [-1, 1] so we can store it as IEEE fp16 and unpack via AVX2 F16C (_mm256_cvtph_ps),
    // cutting o8 DRAM bandwidth per V-cycle by ~33% without affecting the double-precision BiCGStab residual.
    std::vector<float> Off;
};

// Immutable Galerkin multigrid hierarchy for a 2x2 block operator; safe to share read-only across threads.
struct Block2MgHierarchy
{
    const Block2LinearSystem* Finest{ nullptr };
    std::vector<PackedBlock2Level> Levels;
};

// Mutable per-thread scratch buffers for 2x2 block BiCGStab + MG solves.
// X01 and Scratch01 interleave (x0, x1) pairs so both components share one cache line on neighbor gathers.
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

/** Builds a reusable Galerkin multigrid hierarchy for a scalar operator (holds a pointer to sys). */
[[nodiscard]] ScalarMgHierarchy BuildScalarMgHierarchy(const ScalarLinearSystem& sys,
                                                       const SolverParams& params);

/** Builds a reusable Galerkin multigrid hierarchy for a 2x2 block operator (holds a pointer to sys). */
[[nodiscard]] Block2MgHierarchy BuildBlock2MgHierarchy(const Block2LinearSystem& sys,
                                                       const SolverParams& params);

/** Computes A * x for a scalar 4-neighbor finite-volume operator. */
void ApplyScalar(const ScalarLinearSystem& sys, std::span<const float> x, std::span<float> out_ax) noexcept;

/** Computes A * x for a 2x2 block finite-volume operator. */
void ApplyBlock2(const Block2LinearSystem& sys,
                 std::span<const float> x0,
                 std::span<const float> x1,
                 std::span<float> out_ax0,
                 std::span<float> out_ax1) noexcept;

/** Computes the true relative residual ||b - A x||_2 / ||b||_2 in double precision. */
[[nodiscard]] double ComputeTrueRelativeResidualScalar(const ScalarLinearSystem& sys,
                                                       std::span<const double> x,
                                                       std::span<const float> rhs) noexcept;

/** Computes the true relative residual ||b - A x||_2 / ||b||_2 in double precision. */
[[nodiscard]] double ComputeTrueRelativeResidualBlock2(const Block2LinearSystem& sys,
                                                       std::span<const double> x0,
                                                       std::span<const double> x1,
                                                       std::span<const float> rhs0,
                                                       std::span<const float> rhs1) noexcept;

/** Solves A x = b using a prebuilt hierarchy and reusable per-thread workspace. */
[[nodiscard]] SolveStats SolveScalarWithHierarchy(const ScalarMgHierarchy& hierarchy,
                                                  std::span<const float> rhs,
                                                  std::span<double> x,
                                                  const SolverParams& params,
                                                  ScalarSolverWorkspace& workspace);

/** Solves A x = b for a 2x2 block system using a prebuilt hierarchy and reusable per-thread workspace. */
[[nodiscard]] SolveStats SolveBlock2WithHierarchy(const Block2MgHierarchy& hierarchy,
                                                  std::span<const float> rhs0,
                                                  std::span<const float> rhs1,
                                                  std::span<double> x0,
                                                  std::span<double> x1,
                                                  const SolverParams& params,
                                                  Block2SolverWorkspace& workspace);

/** Solves A x = b using double-precision BiCGStab preconditioned by AVX2 float32 Galerkin MG V(nu1, nu2). */
[[nodiscard]] SolveStats SolveScalar(const ScalarLinearSystem& sys,
                                     std::span<const float> rhs,
                                     std::span<double> x,
                                     const SolverParams& params);

/** Solves A x = b for a 2x2 block system using double BiCGStab with AVX2 float32 Galerkin MG V(nu1, nu2). */
[[nodiscard]] SolveStats SolveBlock2(const Block2LinearSystem& sys,
                                     std::span<const float> rhs0,
                                     std::span<const float> rhs1,
                                     std::span<double> x0,
                                     std::span<double> x1,
                                     const SolverParams& params);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_SPHERE_SOLVER_HPP
