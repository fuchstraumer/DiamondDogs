#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_ATMOSPHERE_WINDS_HPP
#define DIAMOND_DOGS_PLANET_GEN_ATMOSPHERE_WINDS_HPP
#include "ClimateTypes.hpp"
#include <cstdint>
#include <span>

namespace planet::climate
{
/** Returns the Hadley cell width in degrees: min(30 * sqrt(Omega_E / Omega), 90). */
[[nodiscard]] double ComputeHadleyWidthDeg(double rotation_rate_rad_s) noexcept;

/** Returns the Rhines zonal belt band count scaled with sqrt(Omega / Omega_E). */
[[nodiscard]] int32_t ComputeBandCount(double rotation_rate_rad_s) noexcept;

/** Computes an initial annual-mean surface wind field before the first ocean solve. */
[[nodiscard]] ClimateResult<WindState> ComputeInitialAnnualWinds(const SphereMeshFV& mesh,
                                                                 const ClimateMask& mask,
                                                                 const GenotypeParams& params);

/** Computes 12 monthly ITCZ positions, surface pressure fields, and frictional-geostrophic winds. */
[[nodiscard]] ClimateResult<WindState> ComputeMonthlyWinds(const SphereMeshFV& mesh,
                                                           const ClimateMask& mask,
                                                           std::span<const float> temp_monthly_c,
                                                           const GenotypeParams& params);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_ATMOSPHERE_WINDS_HPP
