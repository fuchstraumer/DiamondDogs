#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_ATMOSPHERE_WINDS_HPP
#define DIAMOND_DOGS_PLANET_GEN_ATMOSPHERE_WINDS_HPP
#include "ClimateTypes.hpp"
#include <cstdint>
#include <span>

namespace planet::climate
{
struct ClimateConstants;

/** Returns the Hadley cell width in degrees: min(30 * sqrt(Omega_E / Omega), 90). */
[[nodiscard]] double ComputeHadleyWidthDeg(double rotation_rate_rad_s) noexcept;

/** Solves Held & Hou (1980) Eq. 17 for sin(theta_H) given thermal Rossby number R_t. */
[[nodiscard]] double SolveHeldHouEq17SinLat(double thermal_rossby_rt) noexcept;

/** Returns the supercritical Hadley cell extent in degrees from Held-Hou Eq. 17, Held (2000) theta_BC,
 * and smooth ascent latitude modulation. */
[[nodiscard]] double ComputeSupercriticalHadleyDeg(const ClimateConstants& constants,
                                                   double delta_h,
                                                   double delta_v,
                                                   double ascent_lat_deg) noexcept;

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

/** Returns the part of the annual surface wind that blows along the pressure contours. The part that blows down
 * the pressure gradient returns aloft, so it moves no net air, and the diffusivity already includes its heat
 * transport. */
[[nodiscard]] HeatWind ComputeHeatWind(const SphereMeshFV& mesh,
                                       std::span<const uint8_t> connected_ocean,
                                       const WindState& winds,
                                       double rotation_rate_rad_s);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_ATMOSPHERE_WINDS_HPP
