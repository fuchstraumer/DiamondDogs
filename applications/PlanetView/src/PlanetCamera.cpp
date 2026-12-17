#include "PlanetCamera.hpp"
#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace planet_view
{
    namespace
    {
        constexpr double k_MaxDistanceInRadii = 10.0;
        // the near plane follows the eye's altitude, so depth precision follows the scale of the view
        constexpr double k_NearPerAltitude = 0.05;
        constexpr double k_MinNear = 1.0;
        constexpr double k_MaxNear = 50000.0;

        [[nodiscard]] math::Double3 Rotate(const Double3x3& rows, const math::Double3& value) noexcept
        {
            return math::Double3(rows[0].Dot(value), rows[1].Dot(value), rows[2].Dot(value));
        }
    }

    Double4x4 Multiply(const Double4x4& lhs, const Double4x4& rhs) noexcept
    {
        Double4x4 result{};

        for (size_t row = 0u; row < 4u; ++row)
        {
            for (size_t column = 0u; column < 4u; ++column)
            {
                double sum = 0.0;

                for (size_t k = 0u; k < 4u; ++k)
                {
                    sum += lhs[row][k] * rhs[k][column];
                }

                result[row][column] = sum;
            }
        }

        return result;
    }

    Double4x4 Inverse(const Double4x4& matrix) noexcept
    {
        Double4x4 left = matrix;
        Double4x4 right{};

        for (size_t i = 0u; i < 4u; ++i)
        {
            right[i][i] = 1.0;
        }

        for (size_t column = 0u; column < 4u; ++column)
        {
            size_t pivot = column;

            for (size_t row = column + 1u; row < 4u; ++row)
            {
                if (std::abs(left[row][column]) > std::abs(left[pivot][column]))
                {
                    pivot = row;
                }
            }

            if (left[pivot][column] == 0.0)
            {
                return Double4x4{};
            }

            std::swap(left[column], left[pivot]);
            std::swap(right[column], right[pivot]);
            const double scale = 1.0 / left[column][column];

            for (size_t k = 0u; k < 4u; ++k)
            {
                left[column][k] *= scale;
                right[column][k] *= scale;
            }

            for (size_t row = 0u; row < 4u; ++row)
            {
                if (row == column)
                {
                    continue;
                }

                const double factor = left[row][column];

                for (size_t k = 0u; k < 4u; ++k)
                {
                    left[row][k] -= factor * left[column][k];
                    right[row][k] -= factor * right[column][k];
                }
            }
        }

        return right;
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
        const Basis basis = basisAt(state.TargetDirection);
        const math::Double3 forward = basis.North * std::cos(state.Heading) + basis.East * std::sin(state.Heading);
        const math::Double3 right = basis.East * std::cos(state.Heading) - basis.North * std::sin(state.Heading);

        state.TargetDirection = state.TargetDirection - right * (dx_pixels * radiansPerPixel) +
                                forward * (dy_pixels * radiansPerPixel);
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
        return state.TargetDirection * radius - viewDirection() * state.Distance;
    }

    CameraFrame PlanetCamera::Frame(double aspect) const noexcept
    {
        const math::Double3 eye = EyePlanet();
        const Basis below = basisAt(eye.Normalized());
        const math::Double3 south = -below.North;

        CameraFrame result{};
        result.Frame.Origin = below.Up * radius;
        result.Frame.Rotation = Double3x3{ below.East, below.Up, south };
        result.EyeView = Rotate(result.Frame.Rotation, eye - result.Frame.Origin);

        const math::Double3 back = -Rotate(result.Frame.Rotation, viewDirection());
        const math::Double3 up = Rotate(result.Frame.Rotation, cameraUp());
        const math::Double3 right = up.Cross(back).Normalized();
        const math::Double3 trueUp = back.Cross(right);

        const Double4x4 view
        {{
            { right.x, right.y, right.z, -right.Dot(result.EyeView) },
            { trueUp.x, trueUp.y, trueUp.z, -trueUp.Dot(result.EyeView) },
            { back.x, back.y, back.z, -back.Dot(result.EyeView) },
            { 0.0, 0.0, 0.0, 1.0 },
        }};

        const double altitude = std::max(eye.Length() - radius, 0.0);
        result.NearPlane = std::clamp(altitude * k_NearPerAltitude, k_MinNear, k_MaxNear);
        const double focal = 1.0 / std::tan(0.5 * k_FovY);

        // reverse-Z, infinite far: depth = near / distance, 1 at the near plane and 0 at infinity
        const Double4x4 projection
        {{
            { focal / aspect, 0.0, 0.0, 0.0 },
            { 0.0, focal, 0.0, 0.0 },
            { 0.0, 0.0, 0.0, result.NearPlane },
            { 0.0, 0.0, -1.0, 0.0 },
        }};

        result.ViewProjection = Multiply(projection, view);
        return result;
    }

    PlanetCamera::Basis PlanetCamera::basisAt(const math::Double3& up) noexcept
    {
        // east = pole x up; near a pole the planet x axis stands in for the pole
        const math::Double3 pole = (std::abs(up.z) > 0.999999) ? math::Double3(1.0, 0.0, 0.0) : math::Double3(0.0, 0.0, 1.0);
        const math::Double3 east = pole.Cross(up).Normalized();
        return Basis{ .Up = up, .East = east, .North = up.Cross(east) };
    }

    math::Double3 PlanetCamera::viewDirection() const noexcept
    {
        const Basis basis = basisAt(state.TargetDirection);
        const math::Double3 forward = basis.North * std::cos(state.Heading) + basis.East * std::sin(state.Heading);
        return forward * std::sin(state.Tilt) - basis.Up * std::cos(state.Tilt);
    }

    math::Double3 PlanetCamera::cameraUp() const noexcept
    {
        const Basis basis = basisAt(state.TargetDirection);
        const math::Double3 forward = basis.North * std::cos(state.Heading) + basis.East * std::sin(state.Heading);
        return forward * std::cos(state.Tilt) + basis.Up * std::sin(state.Tilt);
    }

    void PlanetCamera::clamp() noexcept
    {
        state.TargetDirection = state.TargetDirection.Normalized();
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
