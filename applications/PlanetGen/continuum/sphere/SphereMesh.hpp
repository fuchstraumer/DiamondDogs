#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_MESH_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_MESH_HPP

#include "SphereTypes.hpp"
#include <cstdint>

namespace continuum::sphere
{
    [[nodiscard]] Vec3d Add3(Vec3d a, Vec3d b) noexcept;
    [[nodiscard]] Vec3d Sub3(Vec3d a, Vec3d b) noexcept;
    [[nodiscard]] Vec3d Scale3(Vec3d a, double s) noexcept;
    [[nodiscard]] double Dot3(Vec3d a, Vec3d b) noexcept;
    [[nodiscard]] Vec3d Cross3(Vec3d a, Vec3d b) noexcept;
    [[nodiscard]] double Len3(Vec3d a) noexcept;
    [[nodiscard]] Vec3d Norm3(Vec3d a) noexcept;
    [[nodiscard]] Vec3d ProjectTangent3(Vec3d v, Vec3d r) noexcept;
    [[nodiscard]] double GeodesicKm(Vec3d a, Vec3d b) noexcept;

    [[nodiscard]] SphereMeshData BuildSphereMesh(uint32_t order);
    [[nodiscard]] MultigridData BuildMultigridData(const SphereMeshData& fine);
}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_MESH_HPP
