#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_SPHERE_SOLVER_HPP
#define DIAMOND_DOGS_PLANET_GEN_SPHERE_SOLVER_HPP
#include "ClimateTypes.hpp"
#include "StencilSystem.hpp"
#include <span>

namespace planet::climate
{
// Optional pure-CPU callback hooks allowing an external backend (e.g. planet_climate_gpu)
// to execute scalar/block2 solves without introducing any RHI/Vulkan dependency into planet_climate.
struct SolverBackendHooks
{
    void* UserData;
    bool (*SolveScalar)(void* user_data,
                        const ScalarLinearSystem& sys,
                        std::span<const float> rhs,
                        std::span<double> x,
                        const SolverParams& params,
                        bool reuse_hierarchy,
                        SolveStats& out_stats);
    bool (*SolveBlock2)(void* user_data,
                        const Block2LinearSystem& sys,
                        std::span<const float> rhs0,
                        std::span<const float> rhs1,
                        std::span<double> x0,
                        std::span<double> x1,
                        const SolverParams& params,
                        bool reuse_hierarchy,
                        SolveStats& out_stats);
};

/** Builds a reusable Galerkin multigrid hierarchy for a scalar operator (stores a pointer to sys). */
[[nodiscard]] ScalarMgHierarchy BuildScalarMgHierarchy(const ScalarLinearSystem& sys,
                                                       const SolverParams& params);

/** Builds a reusable Galerkin multigrid hierarchy for a 2x2 block operator (stores a pointer to sys). */
[[nodiscard]] Block2MgHierarchy BuildBlock2MgHierarchy(const Block2LinearSystem& sys,
                                                       const SolverParams& params);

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

/** Solves A x = b using double-precision BiCGStab preconditioned by AVX2 float32 Galerkin MG cycles. */
[[nodiscard]] SolveStats SolveScalar(const ScalarLinearSystem& sys,
                                     std::span<const float> rhs,
                                     std::span<double> x,
                                     const SolverParams& params);

/** Solves A x = b for a 2x2 block system using double BiCGStab with AVX2 float32 Galerkin MG cycles. */
[[nodiscard]] SolveStats SolveBlock2(const Block2LinearSystem& sys,
                                     std::span<const float> rhs0,
                                     std::span<const float> rhs1,
                                     std::span<double> x0,
                                     std::span<double> x1,
                                     const SolverParams& params);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_SPHERE_SOLVER_HPP
