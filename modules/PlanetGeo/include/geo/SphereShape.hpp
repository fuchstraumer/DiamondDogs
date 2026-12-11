#pragma once
#ifndef DIAMOND_DOGS_GEO_SPHERE_SHAPE_HPP
#define DIAMOND_DOGS_GEO_SPHERE_SHAPE_HPP
#include "geo/SurfaceShape.hpp"
#include <cstdint>

namespace geo
{
    // What the GPU needs to place a patch's vertices (README.md, "GPU"): the patch centre rounded to float face
    // coordinates, the small remainder from that rounded point to the true centre, and the exact position of the
    // rounded point. A vertex at (du, dv) in [0, 1] of the patch has
    //   delta = CenterFromRef + ((du, dv) - 0.5) / 2^level
    //   position = Position + radius * HealpixFaceOffset(Face, RefXY, delta)    (ddHealpix.slang)
    struct SpherePatchReference
    {
        uint32_t Face;
        math::Float2 RefXY;
        math::Float2 CenterFromRef;
        math::Double3 Position;
    };

    // A sphere on the 12 HEALPix base faces: root = face, (U, V) = the face's (x, y). A patch at level L is the nested
    // HEALPix pixel at order L, so sphere tiles and simulation cells share one address.
    class SphereShape final : public SurfaceShape
    {
    public:
        explicit SphereShape(double radius_m) noexcept;

        [[nodiscard]] uint32_t RootCount() const noexcept override;
        [[nodiscard]] math::Double3 BasePosition(const SurfacePoint& point) const noexcept override;
        [[nodiscard]] math::Double3 Up(const math::Double3& bodyPosition) const noexcept override;
        [[nodiscard]] SurfacePoint Locate(const math::Double3& bodyPosition) const noexcept override;
        [[nodiscard]] double Altitude(const math::Double3& bodyPosition) const noexcept override;
        [[nodiscard]] double BoundingRadius() const noexcept override;

        [[nodiscard]] double Radius() const noexcept;
        [[nodiscard]] SpherePatchReference PatchReference(const PatchAddress& patch) const noexcept;

        [[nodiscard]] static uint64_t ToHealpix(const PatchAddress& patch) noexcept;
        [[nodiscard]] static PatchAddress FromHealpix(uint64_t index, uint32_t order) noexcept;

    private:
        double radius_m;
    };
}

#endif // !DIAMOND_DOGS_GEO_SPHERE_SHAPE_HPP
