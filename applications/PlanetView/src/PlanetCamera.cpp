#include "PlanetCamera.hpp"
#include "math/MathDouble.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <numbers>

namespace planet_view
{
    namespace
    {
        constexpr double k_MaxDistanceInRadii = 10.0;
        // the near plane follows the eye's altitude, so depth precision follows the scale of the view
        constexpr double k_NearPerAltitude = 0.05;
        constexpr double k_MinNear = 1.0;
        constexpr double k_MaxNear = 50000.0;

        [[nodiscard]] Double4x4 StoreMatrix(const math::DoubleMatrix& matrix) noexcept;

        Double4x4 StoreMatrix(const math::DoubleMatrix& matrix) noexcept
        {
            Double4x4 result;

            for (size_t row = 0u; row < 4u; ++row)
            {
                matrix.GetRow(row).Store(result[row].data());
            }

            return result;
        }
    }

    math::DoubleMatrix LoadMatrix(const Double4x4& matrix) noexcept
    {
        return math::DoubleMatrix
        {
            math::DoubleVector::Load(matrix[0].data()),
            math::DoubleVector::Load(matrix[1].data()),
            math::DoubleVector::Load(matrix[2].data()),
            math::DoubleVector::Load(matrix[3].data()),
        };
    }

    Double4x4 Multiply(const Double4x4& lhs, const Double4x4& rhs) noexcept
    {
        const math::DoubleMatrix product = LoadMatrix(lhs) * LoadMatrix(rhs);
        return StoreMatrix(product);
    }

    Double4x4 Inverse(const Double4x4& matrix) noexcept
    {
        const math::DoubleMatrix source = LoadMatrix(matrix);

        if (source.Determinant() == 0.0)
        {
            return Double4x4{};
        }

        return StoreMatrix(source.Inverse());
    }

    PlanetCamera::PlanetCamera(double planet_radius, const State& initial) noexcept : radius{ planet_radius }, state{ initial }
    {
        clamp();
    }

    void PlanetCamera::Drag(double dx_pixels, double dy_pixels, double viewport_height) noexcept
    {
        // one pixel covers this many metres at the target, so the ground follows the cursor
        const double metresPerPixel = 2.0 * state.Distance * std::tan(0.5 * k_FovY) / std::max(viewport_height, 1.0);
        const double radiansPerPixel = metresPerPixel / radius;
        const math::DoubleVector target = math::ToDoubleVector(state.TargetDirection);
        const Basis basis = basisAt(target);
        const double cosHeading = std::cos(state.Heading);
        const double sinHeading = std::sin(state.Heading);
        const math::DoubleVector forward = basis.North * cosHeading + basis.East * sinHeading;
        const math::DoubleVector right = basis.East * cosHeading - basis.North * sinHeading;
        const math::DoubleVector moved =
            target - right * (dx_pixels * radiansPerPixel) + forward * (dy_pixels * radiansPerPixel);

        state.TargetDirection = math::FromDoubleVector<math::Double3>(moved);
        clamp();
    }

    void PlanetCamera::Turn(double d_heading, double d_tilt) noexcept
    {
        state.Heading += d_heading;
        state.Tilt += d_tilt;
        clamp();
    }

    void PlanetCamera::Zoom(double amount) noexcept
    {
        state.Distance *= std::exp(-amount);
        clamp();
    }

    const PlanetCamera::State& PlanetCamera::Current() const noexcept
    {
        return state;
    }

    math::Double3 PlanetCamera::EyePlanet() const noexcept
    {
        return math::FromDoubleVector<math::Double3>(eyeBehind(viewAxes().Forward));
    }

    CameraFrame PlanetCamera::Frame(double aspect) const noexcept
    {
        using math::DoubleVector;

        const ViewAxes axes = viewAxes();
        const DoubleVector eye = eyeBehind(axes.Forward);
        const Basis below = basisAt(eye.Normalize<3>());
        const DoubleVector origin = below.Up * radius;
        const math::DoubleMatrix rotation{ below.East, below.Up, -below.North, DoubleVector::Zero() };
        const DoubleVector eyeView = rotation.Rotate3(eye - origin);

        const DoubleVector back = -rotation.Rotate3(axes.Forward);
        const DoubleVector up = rotation.Rotate3(axes.Up);
        const DoubleVector right = up.Cross(back).Normalize<3>();
        const DoubleVector trueUp = back.Cross(right);

        // the view rows are (axis, -axis . eye)
        const DoubleVector offset =
            -math::DoubleMatrix{ right, trueUp, back, DoubleVector::Zero() }.Rotate3(eyeView);
        const DoubleVector unitW{ 0.0, 0.0, 0.0, 1.0 };
        const DoubleVector viewRight = offset.SplatX().MultiplyAdd(unitW, right);
        const DoubleVector viewUp = offset.SplatY().MultiplyAdd(unitW, trueUp);
        const DoubleVector viewBack = offset.SplatZ().MultiplyAdd(unitW, back);

        CameraFrame result{};
        result.Frame.Origin = math::FromDoubleVector<math::Double3>(origin);
        result.Frame.Rotation =
        {
            math::FromDoubleVector<math::Double3>(rotation.GetRow(0u)),
            math::FromDoubleVector<math::Double3>(rotation.GetRow(1u)),
            math::FromDoubleVector<math::Double3>(rotation.GetRow(2u)),
        };
        result.EyeView = math::FromDoubleVector<math::Double3>(eyeView);

        const double altitude = std::max(eye.Length<3>() - radius, 0.0);
        result.NearPlane = std::clamp(altitude * k_NearPerAltitude, k_MinNear, k_MaxNear);
        const double focal = 1.0 / std::tan(0.5 * k_FovY);

        // projection * view with a reverse-Z, infinite far projection: depth = near / distance, 1 at the near
        // plane and 0 at infinity
        (viewRight * (focal / aspect)).Store(result.ViewProjection[0].data());
        (viewUp * focal).Store(result.ViewProjection[1].data());
        (unitW * result.NearPlane).Store(result.ViewProjection[2].data());
        (-viewBack).Store(result.ViewProjection[3].data());
        return result;
    }

    PlanetCamera::Basis PlanetCamera::basisAt(math::DoubleVector up) noexcept
    {
        // east = pole x up; near a pole the planet x axis stands in for the pole
        const math::DoubleVector pole = (std::abs(up.z()) > 0.999999) ? math::DoubleVector(1.0, 0.0, 0.0)
                                                                      : math::DoubleVector(0.0, 0.0, 1.0);
        const math::DoubleVector east = pole.Cross(up).Normalize<3>();
        return Basis{ .Up = up, .East = east, .North = up.Cross(east) };
    }

    PlanetCamera::ViewAxes PlanetCamera::viewAxes() const noexcept
    {
        const Basis basis = basisAt(math::ToDoubleVector(state.TargetDirection));
        const math::DoubleVector heading =
            basis.North * std::cos(state.Heading) + basis.East * std::sin(state.Heading);
        const double cosTilt = std::cos(state.Tilt);
        const double sinTilt = std::sin(state.Tilt);

        return ViewAxes
        {
            .Forward = heading * sinTilt - basis.Up * cosTilt,
            .Up = heading * cosTilt + basis.Up * sinTilt,
        };
    }

    math::DoubleVector PlanetCamera::eyeBehind(math::DoubleVector view_forward) const noexcept
    {
        return math::ToDoubleVector(state.TargetDirection) * radius - view_forward * state.Distance;
    }

    void PlanetCamera::clamp() noexcept
    {
        const math::DoubleVector direction = math::ToDoubleVector(state.TargetDirection).Normalize<3>();
        state.TargetDirection = math::FromDoubleVector<math::Double3>(direction);
        state.Distance = std::clamp(state.Distance, k_MinDistance, k_MaxDistanceInRadii * radius);
        state.Tilt = std::clamp(state.Tilt, 0.0, k_MaxTilt);
        state.Heading = std::remainder(state.Heading, 2.0 * std::numbers::pi);
    }

    PlanetCamera::State StateFromPose(const CameraPose& pose) noexcept
    {
        constexpr double toRadians = std::numbers::pi / 180.0;
        const double latitude = pose.LatitudeDeg * toRadians;
        const double longitude = pose.LongitudeDeg * toRadians;

        return PlanetCamera::State
        {
            .TargetDirection = math::Double3(std::cos(latitude) * std::cos(longitude),
                                             std::cos(latitude) * std::sin(longitude), std::sin(latitude)),
            .Distance = pose.DistanceKm * 1000.0,
            .Heading = pose.HeadingDeg * toRadians,
            .Tilt = pose.TiltDeg * toRadians,
        };
    }

    CameraPose PoseFromState(const PlanetCamera::State& state) noexcept
    {
        constexpr double toDegrees = 180.0 / std::numbers::pi;
        const math::Double3 target = state.TargetDirection.Normalized();

        return CameraPose
        {
            .LatitudeDeg = std::asin(std::clamp(target.z, -1.0, 1.0)) * toDegrees,
            .LongitudeDeg = std::atan2(target.y, target.x) * toDegrees,
            .DistanceKm = state.Distance / 1000.0,
            .HeadingDeg = state.Heading * toDegrees,
            .TiltDeg = state.Tilt * toDegrees,
        };
    }
}
