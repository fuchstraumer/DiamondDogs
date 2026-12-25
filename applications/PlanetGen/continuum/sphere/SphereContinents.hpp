#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_CONTINENTS_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_CONTINENTS_HPP

#include "SphereTypes.hpp"
#include <cstdint>

namespace continuum::sphere
{

// Writes the crust thickness, the trait mass and the oceanic plateaus of noise_earth into the scene.
void SeedNoiseContinents(const SphereMeshData& mesh,
                         uint32_t seed,
                         double land_fraction,
                         bool traits_enabled,
                         double craton_interior_km,
                         int32_t terrane_count,
                         const TraitFieldSpec& trait_field,
                         SphereSceneData& scene);

}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_CONTINENTS_HPP
