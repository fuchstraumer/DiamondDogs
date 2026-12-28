#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_INSOLATION_HPP
#define DIAMOND_DOGS_PLANET_GEN_INSOLATION_HPP
#include "ClimateTypes.hpp"
#include <cstdint>

namespace planet::climate
{
/** Computes exact daily-mean insolation harmonics per ring, or per-cell tidal-lock insolation. */
[[nodiscard]] ClimateResult<InsolationHarmonics> ComputeInsolationHarmonics(const SphereMeshFV& mesh,
                                                                            const GenotypeParams& params,
                                                                            int32_t samples_per_year);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_INSOLATION_HPP
