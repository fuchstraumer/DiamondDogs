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

// Sparse finite-volume 2x2 block system on nested HEALPix (e.g. complex harmonics as (Re, Im)):
// (A x)_0[i] = D00[i]*x0[i] + D01[i]*x1[i] + sum_e (Off00[e][i]*x0[j] + Off01[e][i]*x1[j])
// (A x)_1[i] = D10[i]*x0[i] + D11[i]*x1[i] + sum_e (Off10[e][i]*x0[j] + Off11[e][i]*x1[j]).
struct Block2LinearSystem
{
    uint32_t Order{ 0u };
    int32_t CellCount{ 0 };
    int32_t StencilSize{ 4 };
    float CoarseOffScale{ 0.5f };
    std::vector<float> D00;
    std::vector<float> D01;
    std::vector<float> D10;
    std::vector<float> D11;
    std::array<std::vector<int32_t>, k_MaxStencilSize> Nbr;
    std::array<std::vector<float>, k_MaxStencilSize> Off00;
    std::array<std::vector<float>, k_MaxStencilSize> Off01;
    std::array<std::vector<float>, k_MaxStencilSize> Off10;
    std::array<std::vector<float>, k_MaxStencilSize> Off11;
};

/** Computes A * x for a scalar 4-neighbor finite-volume operator. */
void ApplyScalar(const ScalarLinearSystem& sys, std::span<const float> x, std::span<float> out_ax) noexcept;

/** Computes A * x for a 2x2 block 4-neighbor finite-volume operator. */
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
