#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_MOISTURE_LFPM_HPP
#define DIAMOND_DOGS_PLANET_GEN_MOISTURE_LFPM_HPP
#include "ClimateTypes.hpp"

namespace planet::climate
{
/** Solves the 12-month flux-form sphere LFPM two-component moisture model on a solved M2 climate state. */
[[nodiscard]] ClimateResult<MoistureState> SolveMoistureLfpm(const SphereMeshFV& mesh,
                                                             const ClimateMask& mask,
                                                             const ClimateStateM2& base_state,
                                                             const GenotypeParams& params,
                                                             const SolverParams& solver_params);

/** Runs the M3 global climate pipeline: M2 seasonal EBM/ocean/winds plus 12-month LFPM moisture. */
[[nodiscard]] ClimateResult<ClimateStateM3> SolveGlobalClimateM3(const SphereMeshFV& mesh,
                                                                 const ClimateMask& mask,
                                                                 const GenotypeParams& params,
                                                                 const SolverParams& solver_params);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_MOISTURE_LFPM_HPP
