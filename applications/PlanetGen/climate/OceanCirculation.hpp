#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_OCEAN_CIRCULATION_HPP
#define DIAMOND_DOGS_PLANET_GEN_OCEAN_CIRCULATION_HPP
#include "ClimateTypes.hpp"
#include <cstdint>
#include <span>
#include <vector>

namespace planet::climate
{
struct ClimateConstants;

/** Computes wind stress tau = rho_air * c_D * |u| * u on connected ocean cells. */
void ComputeWindStress(const SphereMeshFV& mesh,
                       std::span<const uint8_t> connected_ocean,
                       std::span<const float> wind_east,
                       std::span<const float> wind_north,
                       double rho_air_kg_m3,
                       std::vector<float>& out_tau_east,
                       std::vector<float>& out_tau_north);

/** Computes the Cullum et al. (2014) Omega^(-1/3) basin meridional overturning heat transport in PW. */
[[nodiscard]] double ComputeCullum2014MocPW(const ClimateConstants& constants,
                                            double delta_t_k,
                                            double basin_width_m) noexcept;

/** Evaluates the Bhatnagar et al. (2026) two-layer dynamical slab ocean with damped Ekman transport,
 * equatorial Sverdrup blend, Gent-McWilliams eddy flux, conservative 3D anti-symmetric face fluxes,
 * convective adjustment, and optional Cullum et al. (2014) basin MOC heat transport. */
[[nodiscard]] ClimateResult<OceanState> SolveOceanCirculation(const SphereMeshFV& mesh,
                                                              const ClimateMask& mask,
                                                              std::span<const float> wind_east,
                                                              std::span<const float> wind_north,
                                                              std::span<const float> surface_temp_c,
                                                              const GenotypeParams& params,
                                                              std::span<const float> prev_deep_temp_c);

/** Evaluates the two-layer dynamical slab ocean starting from a cold-abyss initial deep temperature. */
[[nodiscard]] ClimateResult<OceanState> SolveOceanCirculation(const SphereMeshFV& mesh,
                                                              const ClimateMask& mask,
                                                              std::span<const float> wind_east,
                                                              std::span<const float> wind_north,
                                                              std::span<const float> surface_temp_c,
                                                              const GenotypeParams& params);

/** Integrates the meridional ocean heat transport profile (PW) by latitude ring from ocean heat flux divergence. */
void ComputeMeridionalOhtProfile(const SphereMeshFV& mesh,
                                 std::span<const uint8_t> connected_ocean,
                                 std::span<const float> ocean_heat_flux_w_m2,
                                 std::vector<float>& out_oht_pw,
                                 double& out_peak_abs_pw);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_OCEAN_CIRCULATION_HPP
