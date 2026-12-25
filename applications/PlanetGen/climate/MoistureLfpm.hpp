#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_MOISTURE_LFPM_HPP
#define DIAMOND_DOGS_PLANET_GEN_MOISTURE_LFPM_HPP
#include "ClimateTypes.hpp"

namespace planet::climate
{
/** Per-column or global-mean OS08 (Eqs. 5-9) and JR18 (Eqs. 7-10) energetic precipitation budget. */
struct EnergyBudgetSample
{
    double PrecipBudgetMS{ 0.0 };
    double PrecipCapMS{ 0.0 };
    double Jr18SensitivityPerK{ 0.0 };
};

/** Evaluates the OS08/JR18 energetic precipitation rate (m/s), surface SW cap (m/s), and d(ln P)/dT_s (1/K). */
[[nodiscard]] EnergyBudgetSample ComputeEnergyLimitedPrecipBudget(double temp_k,
                                                                   double net_sw_w_m2,
                                                                   double olr_w_m2) noexcept;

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
