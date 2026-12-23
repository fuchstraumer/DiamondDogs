#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_EROSION_AMPLIFY_PREP_HPP
#define DIAMOND_DOGS_PLANET_GEN_EROSION_AMPLIFY_PREP_HPP
#include "ErosionTypes.hpp"

namespace planet::erosion
{
    // Computes the land percentiles and the RMS uplift scales for the GPU AmplifyGroup pre-pass.
    void PrepareAmplifyInputs(const RunOptions& options,
                              const PatchData& patch,
                              AmpUniformsHost& out_uniforms);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_AMPLIFY_PREP_HPP
