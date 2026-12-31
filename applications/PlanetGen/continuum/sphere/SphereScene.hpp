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
                                                   double span_my,
                                                   double capture_every_my,
                                                   uint32_t seed,
                                                   double land_fraction,
                                                   double craton_interior_km,
                                                   int32_t terrane_count,
                                                   const ContinentShapeSpec& continent_shape,
                                                   const TraitFieldSpec& trait_field,
                                                   const DriveShapeSpec& drive_shape,
                                                   const HeatRiftSpec& heat_rift);
    // The scene that the options describe, on this mesh
    [[nodiscard]] SphereSceneData BuildSceneOfRun(const RunOptions& options, const SphereMeshData& mesh);
    // How many times faster the hot crust of the softest rock at the start flows than average crust
    [[nodiscard]] double SoftestRockFlow(const SphereSceneData& scene, const RunOptions& options) noexcept;
    // The distance (km) over which average crust, and the stiffest crust, hands on a push
    [[nodiscard]] double CrustReachKm(const RunOptions& options) noexcept;
    [[nodiscard]] double PlateReachKm(const RunOptions& options) noexcept;
    [[nodiscard]] UniformsHost MakeUniforms(const SphereMeshData& mesh,
                                            const SphereSceneData& scene,
                                            const RunOptions& options,
                                            int32_t smooth_sweeps,
                                            int32_t channel_substeps);
}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_SCENE_HPP
