#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_EROSION_AMPLIFY_PREP_HPP
#define DIAMOND_DOGS_PLANET_GEN_EROSION_AMPLIFY_PREP_HPP
#include "ErosionTypes.hpp"

namespace planet::erosion
{
    // Computes the uniforms of the GPU AmplifyGroup pre-pass, with the RMS uplift of the plains.
    void PrepareAmplifyInputs(const RunOptions& options,
                              const PatchData& patch,
                              AmpUniformsHost& out_uniforms);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_AMPLIFY_PREP_HPP
