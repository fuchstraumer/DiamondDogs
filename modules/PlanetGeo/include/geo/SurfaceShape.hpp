#pragma once
#ifndef DIAMOND_DOGS_GEO_SURFACE_SHAPE_HPP
#define DIAMOND_DOGS_GEO_SURFACE_SHAPE_HPP
#include "math/MathDouble.hpp"
#include <cstdint>

// The shape of a body's surface, without its terrain: a set of root quads, a map from a root quad to the base surface,
// and an "up" field. LOD, tiles, the camera and collision use only this interface, so a body need not be a sphere
// (README.md, "Surface shapes").
namespace geo
{
    // A point on one root quad: U and V in [0, 1]
    struct SurfacePoint
    {
        uint32_t Root;
        double U;
        double V;
    };

    // One node of a root quad's quadtree: level 0 is the whole root, level L has 2^L x 2^L nodes
    struct PatchAddress
    {
        uint32_t Root;
        uint32_t Level;
        uint32_t X;
        uint32_t Y;

        constexpr bool operator==(const PatchAddress& rhs) const noexcept = default;
    };

    [[nodiscard]] constexpr PatchAddress PatchParent(const PatchAddress& patch) noexcept
    {
        return PatchAddress{ patch.Root, patch.Level - 1u, patch.X >> 1u, patch.Y >> 1u };
    }

    // child 0..3: bit 0 = +x half, bit 1 = +y half (the nested HEALPix child order)
    [[nodiscard]] constexpr PatchAddress PatchChild(const PatchAddress& patch, uint32_t child) noexcept
    {
        return PatchAddress{ patch.Root, patch.Level + 1u, (patch.X << 1u) | (child & 1u), (patch.Y << 1u) | (child >> 1u) };
    }

    // The surface point at (du, dv) in [0, 1] inside a patch
    [[nodiscard]] constexpr SurfacePoint PatchPoint(const PatchAddress& patch, double du, double dv) noexcept
    {
        const double size = 1.0 / static_cast<double>(uint64_t{ 1 } << patch.Level);
        return SurfacePoint{ patch.Root, (static_cast<double>(patch.X) + du) * size, (static_cast<double>(patch.Y) + dv) * size };
    }

    class SurfaceShape
    {
    public:
        virtual ~SurfaceShape() = default;

        [[nodiscard]] virtual uint32_t RootCount() const noexcept = 0;

        // The base surface point, in the body frame, in metres
        [[nodiscard]] virtual math::Double3 BasePosition(const SurfacePoint& point) const noexcept = 0;

        // The unit up vector at any point of the body frame, on or off the surface. Heights displace along it.
        [[nodiscard]] virtual math::Double3 Up(const math::Double3& bodyPosition) const noexcept = 0;

        // The surface point below (or above) a body-frame position, along the up field
        [[nodiscard]] virtual SurfacePoint Locate(const math::Double3& bodyPosition) const noexcept = 0;

        // The signed distance from the base surface along up (positive = above)
        [[nodiscard]] virtual double Altitude(const math::Double3& bodyPosition) const noexcept = 0;

        // A radius about the body origin that holds the whole base surface, for culling
        [[nodiscard]] virtual double BoundingRadius() const noexcept = 0;
    };

    // A point at `height` metres above the base surface
    [[nodiscard]] math::Double3 SurfacePosition(const SurfaceShape& shape, const SurfacePoint& point, double height) noexcept;
}

#endif // !DIAMOND_DOGS_GEO_SURFACE_SHAPE_HPP
