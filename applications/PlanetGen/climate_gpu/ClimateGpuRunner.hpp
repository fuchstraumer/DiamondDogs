#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_CLIMATE_GPU_RUNNER_HPP
#define DIAMOND_DOGS_PLANETGEN_CLIMATE_GPU_RUNNER_HPP

#include "ClimateGpuContext.hpp"
#include "ClimateTypes.hpp"
#include <cstdint>

namespace planet::climate::gpu
{
class ClimateGpuRunner final
{
public:
    explicit ClimateGpuRunner(ClimateGpuContext& context) noexcept;

    /** Runs the entire 12-month LFPM moisture stage GPU-resident (zero monthly PCIe matrix uploads). */
    [[nodiscard]] ClimateResult<MoistureState> SolveMoistureLfpmOnGpu(const SphereMeshFV& mesh,
                                                                      const ClimateMask& mask,
                                                                      const ClimateStateM2& base_state,
                                                                      const GenotypeParams& params,
                                                                      const SolverParams& solver_params);

    /** Runs the full M2 (ocean, EBM Picard, 12-mo winds) + M3 (LFPM moisture) pipeline GPU-resident. */
    [[nodiscard]] ClimateResult<ClimateStateM3> SolveGlobalClimateM3OnGpu(const SphereMeshFV& mesh,
                                                                          const ClimateMask& mask,
                                                                          const GenotypeParams& params,
                                                                          const SolverParams& solver_params);

private:
    bool uploadScalarUniformsRaw(int32_t stencil_size,
                                 bool use_active_mask,
                                 float coarse_off_scale,
                                 float jacobi_omega,
                                 bool use_alu_healpix);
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
};
}

#endif // !DIAMOND_DOGS_PLANETGEN_CLIMATE_GPU_RUNNER_HPP
