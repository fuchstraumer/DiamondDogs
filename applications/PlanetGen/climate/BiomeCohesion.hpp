#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_BIOME_COHESION_HPP
#define DIAMOND_DOGS_PLANET_GEN_BIOME_COHESION_HPP
#include "ClimateTypes.hpp"
#include <cstdint>
#include <vector>

namespace planet::climate
{
struct BiomeCohesionParams
{
    int32_t ClusterCount{ 0 };
    double CohesionGamma{ 1.0 };
    double SoftmaxSigma{ 0.75 };
    std::vector<float> TargetTempC;
    std::vector<float> TargetLogAi;
    bool PreserveWaterBudget{ true };
};

struct BiomeCohesionState
{
    std::vector<float> TempEffC;
    std::vector<float> PrecipEffMYr;
    std::vector<float> AridityEff;
    std::vector<int32_t> ClusterId;
    std::vector<uint8_t> ColdCoastFlag;
    std::vector<uint8_t> PlayaFlag;
    std::vector<float> RainAnomalyLog;
    double WaterBudgetRelErr{ 0.0 };
};

/** Applies k-centroid biome cohesion in (T, log AI) space and flags uncompressed micro-facies. */
[[nodiscard]] ClimateResult<BiomeCohesionState> ComputeBiomeCohesion(const SphereMeshFV& mesh,
                                                                     const ClimateMask& mask,
                                                                     const ClimateStateM3& state,
                                                                     const BiomeCohesionParams& params);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_BIOME_COHESION_HPP
