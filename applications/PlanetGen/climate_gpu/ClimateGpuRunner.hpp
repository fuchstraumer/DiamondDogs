#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_CLIMATE_GPU_RUNNER_HPP
#define DIAMOND_DOGS_PLANETGEN_CLIMATE_GPU_RUNNER_HPP

#include "ClimateGpuContext.hpp"
#include "ClimateTypes.hpp"
#include "SphereSolver.hpp"
#include <cstdint>
#include <span>
#include <vector>

namespace planet::climate::gpu
{
// Implements pure-CPU SolverBackendHooks backed by a persistent ClimateGpuContext.
class ClimateGpuRunner final
{
public:
    explicit ClimateGpuRunner(ClimateGpuContext& context) noexcept;

    [[nodiscard]] SolverBackendHooks MakeBackendHooks() noexcept;

    [[nodiscard]] bool SolveScalar(const ScalarLinearSystem& sys,
                                   std::span<const float> rhs,
                                   std::span<double> x,
                                   const SolverParams& params,
                                   bool reuse_hierarchy,
                                   SolveStats& out_stats);

    [[nodiscard]] bool SolveBlock2(const Block2LinearSystem& sys,
                                   std::span<const float> rhs0,
                                   std::span<const float> rhs1,
                                   std::span<double> x0,
                                   std::span<double> x1,
                                   const SolverParams& params,
                                   bool reuse_hierarchy,
                                   SolveStats& out_stats);

    /** Runs the entire 12-month LFPM moisture stage GPU-resident (zero monthly PCIe matrix uploads). */
    [[nodiscard]] ClimateResult<MoistureState> SolveMoistureLfpmOnGpu(const SphereMeshFV& mesh,
                                                                      const ClimateMask& mask,
                                                                      const ClimateStateM2& base_state,
                                                                      const GenotypeParams& params,
                                                                      const SolverParams& solver_params);

    /** Runs the full M2 (Stommel, EBM Picard, 12-mo winds) + M3 (LFPM moisture) pipeline GPU-resident. */
    [[nodiscard]] ClimateResult<ClimateStateM3> SolveGlobalClimateM3OnGpu(const SphereMeshFV& mesh,
                                                                          const ClimateMask& mask,
                                                                          const GenotypeParams& params,
                                                                          const SolverParams& solver_params);

private:
    bool uploadScalarUniforms(const ScalarLinearSystem& sys, const SolverParams& params);
    bool uploadScalarUniformsRaw(int32_t stencil_size,
                                 bool use_active_mask,
                                 float coarse_off_scale,
                                 float jacobi_omega,
                                 bool use_alu_healpix);
    bool uploadBlock2Uniforms(const Block2LinearSystem& sys, const SolverParams& params);
    bool uploadBlock2UniformsRaw(int32_t stencil_size,
                                 bool shared_off,
                                 float coarse_off_scale,
                                 float jacobi_omega,
                                 bool use_alu_healpix);
    [[nodiscard]] ClimateResult<MoistureState> runMoistureLfpmOnGpu(const SphereMeshFV& mesh,
                                                                    const ClimateMask& mask,
                                                                    const ClimateStateM2* base_state,
                                                                    const GenotypeParams& params,
                                                                    const SolverParams& solver_params);
    [[nodiscard]] ClimateResult<ClimateStateM3> solveGlobalClimateM3SinglePassOnGpu(
        const SphereMeshFV& mesh,
        const ClimateMask& mask,
        const GenotypeParams& params,
        const SolverParams& solver_params);

    ClimateGpuContext& ctx;
    std::vector<uint32_t> nbr03Scratch;
    std::vector<uint32_t> nbr47Scratch;
    std::vector<float> off03Scratch;
    std::vector<float> off47Scratch;
    std::vector<float> off11_03Scratch;
    std::vector<float> off11_47Scratch;
    std::vector<float> diagScratch;
    std::vector<uint32_t> activeMaskScratch;
    std::vector<float> dekkerScratch;
    std::vector<float> rhsInterleavedScratch;
    bool scalarSetupValid{ false };
    const ScalarLinearSystem* lastScalarSys{ nullptr };
};
}

#endif // !DIAMOND_DOGS_PLANETGEN_CLIMATE_GPU_RUNNER_HPP
