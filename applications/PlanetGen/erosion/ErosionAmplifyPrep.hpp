#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_EROSION_AMPLIFY_PREP_HPP
#define DIAMOND_DOGS_PLANET_GEN_EROSION_AMPLIFY_PREP_HPP
#include "ErosionTypes.hpp"
#include <cstdint>
#include <vector>

namespace planet::erosion
{
    // Computes land percentiles, RMS uplift reference scales, coastal guard masks,
    // stratovolcano local-maxima sites, and scoria-cone Poisson-thinned sites for the
    // GPU AmplifyGroup pre-pass.
    void PrepareAmplifyInputs(const RunOptions& options,
                              const PatchData& patch,
                              AmpUniformsHost& out_uniforms,
                              std::vector<VolcanoSiteHost>& out_sites,
                              int32_t& out_strato_count,
                              int32_t& out_scoria_count);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_AMPLIFY_PREP_HPP
