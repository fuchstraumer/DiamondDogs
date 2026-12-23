#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_INSOLATION_HPP
#define DIAMOND_DOGS_PLANET_GEN_INSOLATION_HPP
#include "ClimateTypes.hpp"
#include <cstdint>
#include <span>

namespace planet::climate
{
/** Computes exact daily-mean insolation harmonics per ring, or per-cell tidal-lock insolation. */
[[nodiscard]] ClimateResult<InsolationHarmonics> ComputeInsolationHarmonics(const SphereMeshFV& mesh,
                                                                            const GenotypeParams& params,
                                                                            int32_t samples_per_year);

/** Projects absorbed insolation S(ring, t) * (1 - alpha(cell, t)) onto harmonics k = 0, 1, 2. */
[[nodiscard]] ClimateError ProjectSeasonalForcing(const SphereMeshFV& mesh,
                                                  const InsolationHarmonics& harmonics,
                                                  std::span<const float> cell_albedo_12months,
                                                  std::span<float> out_f0,
                                                  std::span<float> out_f1_re,
                                                  std::span<float> out_f1_im,
                                                  std::span<float> out_f2_re,
                                                  std::span<float> out_f2_im);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_INSOLATION_HPP
