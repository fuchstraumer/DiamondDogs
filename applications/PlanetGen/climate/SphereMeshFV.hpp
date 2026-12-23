#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_SPHERE_MESH_FV_HPP
#define DIAMOND_DOGS_PLANET_GEN_SPHERE_MESH_FV_HPP
#include "ClimateTypes.hpp"
#include <cstdint>
#include <vector>

namespace planet::climate
{
/** Builds a nested-HEALPix finite-volume mesh with exact shared edge lengths and center distances. */
[[nodiscard]] ClimateResult<SphereMeshFV> BuildSphereMeshFV(uint32_t order, double radius_km);

/** Builds a coarsening hierarchy from fine_order down to coarsest_order inclusive. */
[[nodiscard]] ClimateResult<std::vector<SphereMeshFV>> BuildSphereMeshHierarchy(uint32_t fine_order,
                                                                                uint32_t coarsest_order,
                                                                                double radius_km);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_SPHERE_MESH_FV_HPP
