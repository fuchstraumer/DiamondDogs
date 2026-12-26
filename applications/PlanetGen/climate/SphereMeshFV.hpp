#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_SPHERE_MESH_FV_HPP
#define DIAMOND_DOGS_PLANET_GEN_SPHERE_MESH_FV_HPP
#include "ClimateTypes.hpp"
#include <cstdint>

namespace planet::climate
{
/** Builds a nested-HEALPix finite-volume mesh with exact shared edge lengths and center distances. */
[[nodiscard]] ClimateResult<SphereMeshFV> BuildSphereMeshFV(uint32_t order, double radius_km);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_SPHERE_MESH_FV_HPP
