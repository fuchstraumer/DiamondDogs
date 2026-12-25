#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_MESH_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_MESH_HPP

#include "SphereTypes.hpp"
#include <cstdint>

namespace continuum::sphere
{
    // Returns the +Z pole for a vector with no length.
    [[nodiscard]] math::Double3 NormalizedOrPole(const math::Double3& vec) noexcept;
    [[nodiscard]] math::Double3 ProjectToTangent(const math::Double3& vec, const math::Double3& up) noexcept;
    // Returns from rotated by angle_rad towards the direction toward, which is normal to it.
    [[nodiscard]] math::Double3 PointOnArc(const math::Double3& from, const math::Double3& toward, double angle_rad) noexcept;
    [[nodiscard]] double GeodesicKm(const math::Double3& from,
                                    const math::Double3& to,
                                    double radius_km) noexcept;

    [[nodiscard]] SphereMeshData BuildSphereMesh(uint32_t order, double radius_km);
    [[nodiscard]] MultigridData BuildMultigridData(const SphereMeshData& fine);
}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_MESH_HPP
