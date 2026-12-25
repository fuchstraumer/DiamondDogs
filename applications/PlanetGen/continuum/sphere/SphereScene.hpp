#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_SCENE_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_SCENE_HPP

#include "SphereConstants.hpp"
#include "SphereTypes.hpp"
#include <cstdint>
#include <span>

namespace continuum::sphere
{
    [[nodiscard]] SphereSceneData BuildSphereScene(SphereSceneKind kind,
                                                   const SphereMeshData& mesh,
                                                   bool traits_enabled,
                                                   double span_my_override,
                                                   double capture_every_my,
                                                   uint32_t seed,
                                                   double land_fraction,
                                                   double craton_interior_km,
                                                   int32_t terrane_count,
                                                   const TraitFieldSpec& trait_field,
                                                   const DriveShapeSpec& drive_shape,
                                                   const HeatRiftSpec& heat_rift);
    [[nodiscard]] UniformsHost MakeUniforms(const SphereMeshData& mesh,
                                            const SphereSceneData& scene,
                                            const RunOptions& options,
                                            int32_t smooth_sweeps,
                                            int32_t channel_substeps);
}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_SCENE_HPP
