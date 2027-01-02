#pragma once
#ifndef DIAMOND_DOGS_SVAROG_SVAROG_CAMERA_HPP
#define DIAMOND_DOGS_SVAROG_SVAROG_CAMERA_HPP
#include "ArcballCamera.hpp"
#include "ArcballController.hpp"
#include "math/MathStorage.hpp"
#include "world/WorldTypes.hpp"

namespace input
{
class InputFrame;
}

namespace svarog
{
/** @brief Unreal Engine 5 viewport controls over the engine's ArcballCamera. */
class SvarogCamera
{
public:
    SvarogCamera() noexcept;

    /** @brief Applies one frame of input. A drag starts only when the pointer is over the viewport. */
    void Update(const input::InputFrame& input_frame,
                const CameraViewport& viewport,
                float delta_seconds,
                bool viewport_hovered) noexcept;
    /** @brief Moves the view to look at a point, at the current distance. */
    void Focus(const math::Float3& target) noexcept;

    /** @brief True while the right mouse button drives the camera, when WASD and QE fly. */
    [[nodiscard]] bool IsFlying() const noexcept;
    [[nodiscard]] bool IsDragging() const noexcept;
    [[nodiscard]] const ArcballCamera& Rig() const noexcept;

    void SetPose(const world::CameraPose& pose) noexcept;
    [[nodiscard]] world::CameraPose Pose() const noexcept;

private:
    enum class DragKind : uint8_t
    {
        Invalid = 0,
        None = 1,
        Fly = 2,
        Orbit = 3,
        Dolly = 4,
        Pan = 5,
    };

    void startDrag(const input::InputFrame& input_frame) noexcept;
    void applyDrag(const input::InputFrame& input_frame,
                   const CameraViewport& viewport,
                   float delta_seconds) noexcept;
    void applyFlight(const input::InputFrame& input_frame, float delta_seconds) noexcept;
    void applyWheel(float notches) noexcept;

    ArcballCamera camera{};
    ArcballController controller{};
    DragKind drag{ DragKind::None };
    float flySpeed{ 6.0f };
};
} // namespace svarog

#endif // !DIAMOND_DOGS_SVAROG_SVAROG_CAMERA_HPP
