#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_CONTINENTS_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_CONTINENTS_HPP

#include "SphereTypes.hpp"
#include <cstdint>
#include <span>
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

// Gives every cell its terrane at the start and its province (SphereSceneData::TerraneSeed). Cells with the same
// piece_of_cell, not 0, belong to one block of crust. k_WholePieceBit: the piece is one terrane, however large.
inline constexpr uint32_t k_WholePieceBit = 0x80000000u;
void SeedTerraneIds(const SphereMeshData& mesh,
                    uint32_t seed,
                    std::span<const uint32_t> piece_of_cell,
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
