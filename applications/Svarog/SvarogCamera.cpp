#include "SvarogCamera.hpp"
#include "ArcballCamera.hpp"
#include "ArcballController.hpp"
#include "InputFrame.hpp"
#include "InputTypes.hpp"
#include "math/MathDouble.hpp"
#include "math/MathStorage.hpp"
#include "world/WorldTypes.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>

namespace svarog
{
namespace
{
    constexpr float k_DegToRad = std::numbers::pi_v<float> / 180.0f;
    constexpr float k_RadiansPerPixel = 0.004f;
    constexpr float k_DollyPerPixel = 0.005f;
    constexpr float k_ZoomPerNotch = 0.15f;
    constexpr float k_FlySpeedPerNotch = 1.2f;
    constexpr float k_MinFlySpeed = 0.5f;
    constexpr float k_MaxFlySpeed = 200.0f;
    constexpr float k_FocusSeconds = 0.25f;
    constexpr float k_FovYDegrees = 50.0f;
    // the target distance when the view does not meet the ground, and the most it takes when it does
    constexpr float k_DefaultTargetDistance = 10.0f;
    constexpr float k_MaxPoseTargetDistance = 100.0f;

    [[nodiscard]] bool IsDown(const input::InputFrame& input_frame, input::ControlId control) noexcept;
    [[nodiscard]] float TargetDistance(const math::Float3& eye, const math::Float3& back) noexcept;
} // namespace

SvarogCamera::SvarogCamera() noexcept
{
    camera.FovY = k_FovYDegrees * k_DegToRad;
    SetPose(world::CameraPose
    {
        .Position = math::Double3{ 6.0, 4.5, 9.0 },
        .YawDeg = 35.0f,
        .PitchDeg = -22.0f,
    });
}

void SvarogCamera::Update(const input::InputFrame& input_frame,
                          const CameraViewport& viewport,
                          float delta_seconds,
                          bool viewport_hovered) noexcept
{
    const bool anyButton = IsDown(input_frame, input::ControlId::MouseLeft) ||
                           IsDown(input_frame, input::ControlId::MouseRight) ||
                           IsDown(input_frame, input::ControlId::MouseMiddle);

    if (!anyButton)
    {
        drag = DragKind::None;
    }
    else if (drag == DragKind::None && viewport_hovered)
    {
        startDrag(input_frame);
    }

    if (drag != DragKind::None)
    {
        controller.Stop();
        applyDrag(input_frame, viewport, delta_seconds);
    }

    const float notches = input_frame.State(input::ControlId::WheelY).Delta;

    if (notches != 0.0f && (viewport_hovered || drag == DragKind::Fly))
    {
        applyWheel(notches);
    }

    controller.Update(camera, delta_seconds);
}

void SvarogCamera::Focus(const math::Float3& target) noexcept
{
    ArcballCamera::State goal = camera.Current;
    goal.Target = target;
    controller.TransitionTo(camera, goal, k_FocusSeconds);
}

bool SvarogCamera::IsFlying() const noexcept
{
    return drag == DragKind::Fly;
}

bool SvarogCamera::IsDragging() const noexcept
{
    return drag != DragKind::None;
}

const ArcballCamera& SvarogCamera::Rig() const noexcept
{
    return camera;
}

// A CameraPose pitches up with positive angles, and the rig's pitch is the eye's height above the horizon
void SvarogCamera::SetPose(const world::CameraPose& pose) noexcept
{
    controller.Stop();

    ArcballCamera::State state = camera.Current;
    state.Yaw = pose.YawDeg * k_DegToRad;
    state.Pitch = -pose.PitchDeg * k_DegToRad;
    camera.SetState(state);

    const ArcballCamera::Basis basis = camera.ComputeBasis();
    const math::Float3 eye = pose.Position.ToFloat3();
    state = camera.Current;
    state.Distance = TargetDistance(eye, basis.Back);
    state.Target = eye - basis.Back * state.Distance;
    camera.SetState(state);
}

world::CameraPose SvarogCamera::Pose() const noexcept
{
    const math::Float3 position = camera.Position();
    return world::CameraPose
    {
        .Position = math::Double3{ position.x, position.y, position.z },
        .YawDeg = camera.Current.Yaw / k_DegToRad,
        .PitchDeg = -camera.Current.Pitch / k_DegToRad,
    };
}

void SvarogCamera::startDrag(const input::InputFrame& input_frame) noexcept
{
    const bool alt = IsDown(input_frame, input::ControlId::AltLeft) ||
                     IsDown(input_frame, input::ControlId::AltRight);

    if (input_frame.State(input::ControlId::MouseRight).PressedThisFrame)
    {
        drag = alt ? DragKind::Dolly : DragKind::Fly;
    }
    else if (input_frame.State(input::ControlId::MouseMiddle).PressedThisFrame)
    {
        drag = DragKind::Pan;
    }
    else if (alt && input_frame.State(input::ControlId::MouseLeft).PressedThisFrame)
    {
        drag = DragKind::Orbit;
    }
}

void SvarogCamera::applyDrag(const input::InputFrame& input_frame,
                             const CameraViewport& viewport,
                             float delta_seconds) noexcept
{
    const float deltaX = input_frame.State(input::ControlId::MouseX).Delta;
    const float deltaY = input_frame.State(input::ControlId::MouseY).Delta;
    const float deltaYaw = -deltaX * k_RadiansPerPixel;
    const float deltaPitch = deltaY * k_RadiansPerPixel;

    switch (drag)
    {
    case DragKind::Fly:
    {
        // look around: turn the rig, then put the target back in front of the same eye
        const math::Float3 eye = camera.Position();
        camera.Orbit(deltaYaw, deltaPitch);
        const ArcballCamera::Basis basis = camera.ComputeBasis();
        ArcballCamera::State state = camera.Current;
        state.Target = eye - basis.Back * state.Distance;
        camera.SetState(state);
        applyFlight(input_frame, delta_seconds);
        break;
    }
    case DragKind::Orbit:
        camera.Orbit(deltaYaw, deltaPitch);
        break;
    case DragKind::Dolly:
        camera.ScaleAbout(camera.Current.Target, (deltaX - deltaY) * k_DollyPerPixel);
        break;
    case DragKind::Pan:
        camera.PanViewPlane(deltaX, deltaY, viewport);
        break;
    default:
        break;
    }
}

void SvarogCamera::applyFlight(const input::InputFrame& input_frame, float delta_seconds) noexcept
{
    const ArcballCamera::Basis basis = camera.ComputeBasis();
    const math::Float3 worldUp{ 0.0f, 1.0f, 0.0f };
    math::Float3 direction{ 0.0f, 0.0f, 0.0f };

    if (IsDown(input_frame, input::ControlId::KeyW))
    {
        direction -= basis.Back;
    }

    if (IsDown(input_frame, input::ControlId::KeyS))
    {
        direction += basis.Back;
    }

    if (IsDown(input_frame, input::ControlId::KeyD))
    {
        direction += basis.Right;
    }

    if (IsDown(input_frame, input::ControlId::KeyA))
    {
        direction -= basis.Right;
    }

    if (IsDown(input_frame, input::ControlId::KeyE))
    {
        direction += worldUp;
    }

    if (IsDown(input_frame, input::ControlId::KeyQ))
    {
        direction -= worldUp;
    }

    camera.TranslateTarget(direction * (flySpeed * delta_seconds));
}

void SvarogCamera::applyWheel(float notches) noexcept
{
    // while flying the wheel sets the speed, as in Unreal
    if (drag == DragKind::Fly)
    {
        flySpeed = std::clamp(flySpeed * std::pow(k_FlySpeedPerNotch, notches), k_MinFlySpeed, k_MaxFlySpeed);
        return;
    }

    controller.Stop();
    camera.ScaleAbout(camera.Current.Target, notches * k_ZoomPerNotch);
}

namespace
{
    bool IsDown(const input::InputFrame& input_frame, input::ControlId control) noexcept
    {
        return input_frame.State(control).Down;
    }

    // orbit and zoom act about the target, so it belongs on what the camera looks at and never under the ground
    float TargetDistance(const math::Float3& eye, const math::Float3& back) noexcept
    {
        if (back.y <= 0.0f || eye.y <= 0.0f)
        {
            return k_DefaultTargetDistance;
        }

        return std::min(eye.y / back.y, k_MaxPoseTargetDistance);
    }
} // namespace
} // namespace svarog
