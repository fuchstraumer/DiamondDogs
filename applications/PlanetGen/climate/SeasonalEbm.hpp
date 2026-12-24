#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_SEASONAL_EBM_HPP
#define DIAMOND_DOGS_PLANET_GEN_SEASONAL_EBM_HPP
#include "ClimateTypes.hpp"
#include <cstdint>
#include <span>
#include <vector>

namespace planet::climate
{
/** Returns effective latitudinal diffusivity D (W m^-2 K^-1) with optional moist MSE factor,
 * Vladilo (2015) genotype scaling, and the global-Hadley length cap. */
[[nodiscard]] double ComputeEffectiveDiffusivityD(const GenotypeParams& params, double t0_mean_c) noexcept;

/** Returns the albedo of snow and ice in the light of a star. Ice is bright in visible light and dark in
 * infrared light, so it absorbs more of the light of a red star. The value for the Sun is the calibrated one. */
[[nodiscard]] double ComputeIceAlbedo(double star_temperature_k) noexcept;

/** Runs the coupled M2 global climate pipeline: insolation harmonics, Stommel/Ekman ocean,
 * Picard-iterated seasonal EBM (k=0,1,2), 12 monthly winds, and one outer feedback pass. */
[[nodiscard]] ClimateResult<ClimateStateM2> SolveGlobalClimateM2(const SphereMeshFV& mesh,
                                                                 const ClimateMask& mask,
                                                                 const GenotypeParams& params,
                                                                 const SolverParams& solver_params);

/** Solves a pure harmonic EBM (k=0,1,2) with prescribed heat capacity and albedo harmonics. */
[[nodiscard]] ClimateError SolveSeasonalEbmHarmonic(const SphereMeshFV& mesh,
                                                    const GenotypeParams& params,
                                                    const SolverParams& solver_params,
                                                    double diffusivity_d,
                                                    std::span<const float> heat_cap_j_m2_k,
                                                    std::span<const float> f0,
                                                    std::span<const float> f1_re,
                                                    std::span<const float> f1_im,
                                                    std::span<const float> f2_re,
                                                    std::span<const float> f2_im,
                                                    std::vector<float>& out_t0_c,
                                                    std::vector<float>& out_t1_re,
                                                    std::vector<float>& out_t1_im,
                                                    std::vector<float>& out_t2_re,
                                                    std::vector<float>& out_t2_im);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_SEASONAL_EBM_HPP
