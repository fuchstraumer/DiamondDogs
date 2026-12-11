#include "geo/SphereShape.hpp"
#include "geo/Healpix.hpp"

namespace geo
{
    math::Double3 SurfacePosition(const SurfaceShape& shape, const SurfacePoint& point, double height) noexcept
    {
        const math::Double3 base = shape.BasePosition(point);
        return base + (shape.Up(base) * height);
    }

    SphereShape::SphereShape(double radius_m) noexcept : radius_m(radius_m) {}

    uint32_t SphereShape::RootCount() const noexcept
    {
        return k_HealpixFaceCount;
    }

    math::Double3 SphereShape::BasePosition(const SurfacePoint& point) const noexcept
    {
        const HealpixFacePoint facePoint{ .Face = point.Root, .X = point.U, .Y = point.V };
        return HealpixFaceToDirection(facePoint) * radius_m;
    }

    math::Double3 SphereShape::Up(const math::Double3& bodyPosition) const noexcept
    {
        // the centre has no up: use +z there
        if (bodyPosition.LengthSquared() == 0.0)
        {
            return math::Double3(0.0, 0.0, 1.0);
        }

        return bodyPosition.Normalized();
    }

    SurfacePoint SphereShape::Locate(const math::Double3& bodyPosition) const noexcept
    {
        const math::Double3 direction = Up(bodyPosition);
        const HealpixFacePoint facePoint = HealpixDirectionToFace(direction);
        return SurfacePoint{ .Root = facePoint.Face, .U = facePoint.X, .V = facePoint.Y };
    }

    double SphereShape::Altitude(const math::Double3& bodyPosition) const noexcept
    {
        return bodyPosition.Length() - radius_m;
    }

    double SphereShape::BoundingRadius() const noexcept
    {
        return radius_m;
    }

    double SphereShape::Radius() const noexcept
    {
        return radius_m;
    }

    uint64_t SphereShape::ToHealpix(const PatchAddress& patch) noexcept
    {
        const HealpixFacePixel pixel{ .Face = patch.Root, .X = patch.X, .Y = patch.Y };
        return HealpixFromFacePixel(pixel, patch.Level);
    }

    PatchAddress SphereShape::FromHealpix(uint64_t index, uint32_t order) noexcept
    {
        const HealpixFacePixel pixel = HealpixToFacePixel(index, order);
        return PatchAddress{ .Root = pixel.Face, .Level = order, .X = pixel.X, .Y = pixel.Y };
    }
}
