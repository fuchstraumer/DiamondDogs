#pragma once
#ifndef DIAMOND_DOGS_PLANET_VIEW_PLANET_CAMERA_HPP
#define DIAMOND_DOGS_PLANET_VIEW_PLANET_CAMERA_HPP
#include "math/MathDouble.hpp"
#include <array>

// The T0 orbit camera, in double, around the planet centre (README.md, "Camera"; terrain plan T0-1 and T0-9).
namespace planet_view
{
    // Row-major, multiplies column vectors (M[row][column]), as the shaders take four float4 rows
    using Double4x4 = std::array<std::array<double, 4>, 4>;
    using Double3x3 = std::array<math::Double3, 3>;

    [[nodiscard]] math::DoubleMatrix LoadMatrix(const Double4x4& matrix) noexcept;
    [[nodiscard]] Double4x4 Multiply(const Double4x4& lhs, const Double4x4& rhs) noexcept;
    // A matrix with a zero determinant returns the zero matrix.
    [[nodiscard]] Double4x4 Inverse(const Double4x4& matrix) noexcept;

    // The local tangent frame at sea level below the camera: the frame the GPU draws in (+Y up)
    struct ViewFrame
    {
        // the frame origin in the planet frame (m)
        math::Double3 Origin;
        // rows: the frame's X (east), Y (up) and Z (south) axes in the planet frame. Planet -> view: dot with each row.
        Double3x3 Rotation;
    };

    // Everything a frame needs from the camera, in the view frame
    struct CameraFrame
    {
        ViewFrame Frame;
        math::Double3 EyeView;
        // view frame -> clip space, reverse-Z with an infinite far plane, no jitter
        Double4x4 ViewProjection;
        double NearPlane;
    };

    class PlanetCamera
    {
    public:
        struct State
        {
            // the point the camera looks at, as a unit direction from the planet centre (it sits at sea level)
            math::Double3 TargetDirection;
            // metres from the target to the eye
            double Distance;
            // radians around the local up at the target; 0 looks north
            double Heading;
            // radians from straight down; 0 looks straight down at the target
            double Tilt;
        };

        static constexpr double k_MinDistance = 200.0;
        static constexpr double k_MaxTilt = 1.45;
        static constexpr double k_FovY = 0.9;

        PlanetCamera(double planet_radius, const State& state) noexcept;

        // Moves the target over the sphere by a screen drag (pixels), at a speed that follows the distance
        void Drag(double dx_pixels, double dy_pixels, double viewport_height) noexcept;
        void Turn(double d_heading, double d_tilt) noexcept;
        // Positive moves closer: the distance scales by exp(-amount)
        void Zoom(double amount) noexcept;

        [[nodiscard]] const State& Current() const noexcept;
        [[nodiscard]] math::Double3 EyePlanet() const noexcept;
        [[nodiscard]] CameraFrame Frame(double aspect) const noexcept;

    private:
        struct Basis
        {
            math::DoubleVector Up;
            math::DoubleVector East;
            math::DoubleVector North;
        };

        // the camera's view direction and up vector, in the planet frame
        struct ViewAxes
        {
            math::DoubleVector Forward;
            math::DoubleVector Up;
        };

        [[nodiscard]] static Basis basisAt(math::DoubleVector up) noexcept;
        [[nodiscard]] ViewAxes viewAxes() const noexcept;
        [[nodiscard]] math::DoubleVector eyeBehind(math::DoubleVector view_forward) const noexcept;
        void clamp() noexcept;

        double radius;
        State state;
    };

    // The camera in human units, for --camera and the panel. Latitude from the equator to +Z (north), longitude from
    // +X towards +Y; heading clockwise from north; tilt from straight down. Distance is target to eye, so with tilt 0
    // it is the altitude above sea level.
    struct CameraPose
    {
        double LatitudeDeg;
        double LongitudeDeg;
        double DistanceKm;
        double HeadingDeg;
        double TiltDeg;
    };

    [[nodiscard]] PlanetCamera::State StateFromPose(const CameraPose& pose) noexcept;
    [[nodiscard]] CameraPose PoseFromState(const PlanetCamera::State& state) noexcept;
}

#endif // !DIAMOND_DOGS_PLANET_VIEW_PLANET_CAMERA_HPP
