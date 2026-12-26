#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_CONTINENTS_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_CONTINENTS_HPP

#include "SphereTypes.hpp"
#include <cstdint>
#include <vector>

namespace continuum::sphere
{

struct StartPreviewMetrics
{
    double LandFraction{ 0.0 };
    double CoastRoughness{ 0.0 };     // total coastline length / sqrt(total land area)
    double MinLandThickKm{ 0.0 };
    double MaxLandThickKm{ 0.0 };
    double MeanLandThickKm{ 0.0 };
    double MobileLandFraction{ 0.0 }; // share of land cells with trait < 0
};

// Writes the crust thickness, the trait mass and the oceanic plateaus of noise_earth into the scene.
void SeedNoiseContinents(const SphereMeshData& mesh,
                         uint32_t seed,
                         double land_fraction,
                         double craton_interior_km,
                         int32_t terrane_count,
                         const ContinentShapeSpec& continent_shape,
                         const TraitFieldSpec& trait_field,
                         SphereSceneData& scene);

// Runs SeedNoiseContinents, records each cell's nearest craton index (-1 for ocean), and computes start metrics.
[[nodiscard]] StartPreviewMetrics SeedNoiseContinentsPreview(const SphereMeshData& mesh,
                                                             uint32_t seed,
                                                             double land_fraction,
                                                             double craton_interior_km,
                                                             int32_t terrane_count,
                                                             const ContinentShapeSpec& continent_shape,
                                                             const TraitFieldSpec& trait_field,
                                                             SphereSceneData& scene,
                                                             std::vector<int32_t>& out_craton_id);

}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_CONTINENTS_HPP
