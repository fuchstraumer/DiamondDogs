#include "ArcballInputAdapter.hpp"
#include "ArcballCamera.hpp"
#include "ArcballController.hpp"
#include "InputFrame.hpp"
#include "InputTypes.hpp"
#include "math/Math.hpp"
#include "math/MathStorage.hpp"
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>

namespace
{
    [[nodiscard]] bool IsTouchOrPen(input::DeviceKind device) noexcept;
    [[nodiscard]] float DistancePixels(float ax, float ay, float bx, float by) noexcept;
    [[nodiscard]] const input::PointerState* FindPointer(std::span<const input::PointerState> pointers,
                                                         int32_t pointer_id) noexcept;
    [[nodiscard]] std::optional<int64_t> FindPointerUpTimestamp(std::span<const input::InputEvent> events,
                                                                int32_t pointer_id) noexcept;
}

void ArcballInputAdapter::Apply(const input::InputFrame& frame,
                                ArcballCamera& camera,
                                ArcballController& controller,
                                const CameraViewport& viewport) noexcept
{
    if (applyTouch(frame, camera, controller, viewport))
    {
        return;
    }

    applyMouseAndKeyboard(frame, camera, controller, viewport);
}

void ArcballInputAdapter::Reset() noexcept
{
    ownedPointers = {};
    ownedCount = 0;
    touchManipulating = false;
    gesture2Active = false;
    wasMultiTouch = false;
    prevCentroid = math::Float2{ 0.0f, 0.0f };
    prevSpread = 0.0f;
    prevAngle = 0.0f;
    mouseDragging = false;
    lastTap = TapRecord{};
    lastClick = TapRecord{};
}

int32_t ArcballInputAdapter::findOwnedIndex(int32_t pointer_id) const noexcept
{
    for (int32_t index = 0; index < ownedCount; ++index)
    {
        if (ownedPointers[index].Id == pointer_id)
        {
            return index;
        }
    }

    return -1;
}

void ArcballInputAdapter::removeOwnedAt(int32_t index) noexcept
{
    const int32_t lastIndex = ownedCount - 1;

    if (index < lastIndex)
    {
        ownedPointers[index] = ownedPointers[lastIndex];
    }

    ownedPointers[lastIndex] = OwnedPointer{};
    ownedCount = lastIndex;
}

void ArcballInputAdapter::claimNewPointers(const input::InputFrame& frame) noexcept
{
    if (frame.IsTouchCaptured())
    {
        return;
    }

    for (const input::PointerState& pointer : frame.Pointers())
    {
        if (!IsTouchOrPen(pointer.Device) || !pointer.PressedThisFrame)
        {
            continue;
        }

        if (findOwnedIndex(pointer.Id) < 0 && ownedCount < input::k_MaxPointers)
        {
            ownedPointers[ownedCount] = OwnedPointer{ .Id = pointer.Id, .ExceededDeadzone = false };
            ++ownedCount;
        }
    }
}

bool ArcballInputAdapter::pruneEndedPointers(const input::InputFrame& frame,
                                             int32_t previous_owned_count,
                                             ArcballCamera& camera,
                                             ArcballController& controller,
                                             const CameraViewport& viewport) noexcept
{
    const std::span<const input::PointerState> pointers = frame.Pointers();
    bool endedByCancel = false;

    for (int32_t index = ownedCount - 1; index >= 0; --index)
    {
        const OwnedPointer owned = ownedPointers[index];
        const input::PointerState* pointer = FindPointer(pointers, owned.Id);

        if (pointer == nullptr)
        {
            removeOwnedAt(index);
            continue;
        }

        if (!pointer->ReleasedThisFrame && !pointer->CanceledThisFrame)
        {
            continue;
        }

        if (pointer->CanceledThisFrame)
        {
            endedByCancel = true;
        }
        else if (!owned.ExceededDeadzone && !wasMultiTouch && previous_owned_count == 1 && ownedCount == 1)
        {
            handleTapRelease(frame, *pointer, camera, controller, viewport);
        }

        removeOwnedAt(index);
    }

    return endedByCancel;
}

void ArcballInputAdapter::applySingleFingerTouch(std::span<const input::PointerState> pointers,
                                                 ArcballCamera& camera,
                                                 ArcballController& controller) noexcept
{
    OwnedPointer& owned = ownedPointers[0];
    const input::PointerState* pointer = FindPointer(pointers, owned.Id);

    if (pointer == nullptr)
    {
        return;
    }

    // keep manipulation alive across 2->1 without jumping or re-checking deadzone
    if (gesture2Active)
    {
        gesture2Active = false;
        owned.ExceededDeadzone = true;
        return;
    }

    if (!owned.ExceededDeadzone)
    {
        const float moved = DistancePixels(pointer->StartX, pointer->StartY, pointer->X, pointer->Y);

        if (moved >= Config.TouchDragDeadzonePixels)
        {
            owned.ExceededDeadzone = true;
        }
    }

    if (!owned.ExceededDeadzone)
    {
        return;
    }

    if (!touchManipulating)
    {
        controller.BeginManipulation(camera);
        touchManipulating = true;
    }

    const float deltaX = pointer->X - pointer->PreviousX;
    const float deltaY = pointer->Y - pointer->PreviousY;

    if (deltaX != 0.0f || deltaY != 0.0f)
    {
        controller.Orbit(camera,
                         -deltaX * Config.TouchOrbitRadiansPerPixel,
                         deltaY * Config.TouchOrbitRadiansPerPixel,
                         CameraMotionKind::Drag);
    }
}

void ArcballInputAdapter::applyTwoFingerTouch(std::span<const input::PointerState> pointers,
                                              ArcballCamera& camera,
                                              ArcballController& controller,
                                              const CameraViewport& viewport) noexcept
{
    const input::PointerState* first = FindPointer(pointers, ownedPointers[0].Id);
    const input::PointerState* second = FindPointer(pointers, ownedPointers[1].Id);

    if (first == nullptr || second == nullptr)
    {
        return;
    }

    const math::Float2 centroid
    {
        0.5f * (first->X + second->X),
        0.5f * (first->Y + second->Y),
    };
    const float spanX = second->X - first->X;
    const float spanY = second->Y - first->Y;
    const float spread = std::hypot(spanX, spanY);
    const float angle = std::atan2(spanY, spanX);

    if (!gesture2Active)
    {
        if (!touchManipulating)
        {
            controller.BeginManipulation(camera);
            touchManipulating = true;
        }

        gesture2Active = true;
        wasMultiTouch = true;
        ownedPointers[0].ExceededDeadzone = true;
        ownedPointers[1].ExceededDeadzone = true;
        prevCentroid = centroid;
        prevSpread = spread;
        prevAngle = angle;
        return;
    }

    if (prevSpread > 1.0f && spread > 1.0f)
    {
        const float scaleRatio = spread / prevSpread;
        // screen +Y points down, so negate to make counter-clockwise twist positive
        const float twistRadians = math::ModAngles(-(angle - prevAngle));
        controller.Gesture2(camera, prevCentroid, centroid, scaleRatio, twistRadians, 0.0f, viewport);
    }

    prevCentroid = centroid;
    prevSpread = spread;
    prevAngle = angle;
}

bool ArcballInputAdapter::applyTouch(const input::InputFrame& frame,
                                     ArcballCamera& camera,
                                     ArcballController& controller,
                                     const CameraViewport& viewport) noexcept
{
    const int32_t previousOwnedCount = ownedCount;
    claimNewPointers(frame);
    const bool endedByCancel = pruneEndedPointers(frame, previousOwnedCount, camera, controller, viewport);

    if (ownedCount == 0)
    {
        if (previousOwnedCount == 0)
        {
            return false;
        }

        if (endedByCancel)
        {
            controller.Stop();
        }
        else if (touchManipulating)
        {
            controller.EndManipulation();
        }

        touchManipulating = false;
        gesture2Active = false;
        wasMultiTouch = false;
        return true;
    }

    // cancel any in-progress mouse drag so touch owns manipulation exclusively
    mouseDragging = false;

    if (ownedCount == 1)
    {
        applySingleFingerTouch(frame.Pointers(), camera, controller);
        return true;
    }

    applyTwoFingerTouch(frame.Pointers(), camera, controller, viewport);
    return true;
}

void ArcballInputAdapter::applyMouseDrag(const input::InputFrame& frame,
                                         ArcballCamera& camera,
                                         ArcballController& controller,
                                         const CameraViewport& viewport,
                                         const math::Float2& cursor,
                                         bool mouse_captured) noexcept
{
    const input::ControlState& leftState = frame.State(input::ControlId::MouseLeft);
    const input::ControlState& rightState = frame.State(input::ControlId::MouseRight);
    const input::ControlState& middleState = frame.State(input::ControlId::MouseMiddle);
    const bool anyDragButton = leftState.Down || rightState.Down || middleState.Down;
    const bool anyPressedThisFrame = leftState.PressedThisFrame ||
                                     rightState.PressedThisFrame ||
                                     middleState.PressedThisFrame;

    if (!mouseDragging && anyPressedThisFrame && !mouse_captured)
    {
        controller.BeginManipulation(camera);
        mouseDragging = true;
    }
    else if (mouseDragging && !anyDragButton)
    {
        controller.EndManipulation();
        mouseDragging = false;
    }

    if (!mouseDragging)
    {
        return;
    }

    const float deltaX = frame.State(input::ControlId::MouseX).Delta;
    const float deltaY = frame.State(input::ControlId::MouseY).Delta;

    if (deltaX == 0.0f && deltaY == 0.0f)
    {
        return;
    }

    if (leftState.Down)
    {
        controller.Orbit(camera,
                         -deltaX * Config.OrbitRadiansPerPixel,
                         deltaY * Config.OrbitRadiansPerPixel,
                         CameraMotionKind::Drag);
    }
    else if (rightState.Down || middleState.Down)
    {
        const math::Float2 previousCursor{ cursor.x - deltaX, cursor.y - deltaY };
        controller.PanScreen(camera, previousCursor, cursor, viewport);
    }
}

void ArcballInputAdapter::handleMouseDoubleClick(const input::InputFrame& frame,
                                                 ArcballCamera& camera,
                                                 ArcballController& controller,
                                                 const CameraViewport& viewport,
                                                 const math::Float2& cursor) noexcept
{
    for (const input::InputEvent& event : frame.Events())
    {
        if (event.Kind != input::InputEventKind::ButtonDown || event.Control != input::ControlId::MouseLeft)
        {
            continue;
        }

        const int64_t interval = event.TimestampNs - lastClick.TimestampNs;
        const float distance = DistancePixels(cursor.x, cursor.y, lastClick.X, lastClick.Y);

        if (lastClick.Valid &&
            interval >= 0 &&
            interval <= Config.DoubleClickMaxIntervalNs &&
            distance <= Config.DoubleClickMaxDistancePixels)
        {
            controller.Focus(camera, cursor, viewport, Config.FocusTransitionSeconds);
            lastClick.Valid = false;
        }
        else
        {
            lastClick = TapRecord
            {
                .TimestampNs = event.TimestampNs,
                .X = cursor.x,
                .Y = cursor.y,
                .Valid = true,
            };
        }
    }
}

void ArcballInputAdapter::applyMouseAndKeyboard(const input::InputFrame& frame,
                                                ArcballCamera& camera,
                                                ArcballController& controller,
                                                const CameraViewport& viewport) noexcept
{
    const bool mouseCaptured = frame.IsCaptured(input::ControlId::MouseLeft);
    const math::Float2 cursor{ frame.CursorX(), frame.CursorY() };

    applyMouseDrag(frame, camera, controller, viewport, cursor, mouseCaptured);

    const float wheelY = frame.State(input::ControlId::WheelY).Delta;

    if (wheelY != 0.0f && !frame.IsCaptured(input::ControlId::WheelY))
    {
        controller.ZoomAt(camera, wheelY * Config.WheelZoomPerNotch, cursor, viewport, CameraMotionKind::Step);
    }

    if (!mouseCaptured)
    {
        handleMouseDoubleClick(frame, camera, controller, viewport, cursor);
    }

    const bool keyFPressed = frame.State(input::ControlId::KeyF).PressedThisFrame;

    if (keyFPressed && !frame.IsCaptured(input::ControlId::KeyF) && !mouseCaptured)
    {
        controller.Focus(camera, cursor, viewport, Config.FocusTransitionSeconds);
    }
}

void ArcballInputAdapter::handleTapRelease(const input::InputFrame& frame,
                                           const input::PointerState& pointer,
                                           ArcballCamera& camera,
                                           ArcballController& controller,
                                           const CameraViewport& viewport) noexcept
{
    const std::optional<int64_t> releaseTimestamp = FindPointerUpTimestamp(frame.Events(), pointer.Id);

    if (!releaseTimestamp.has_value())
    {
        return;
    }

    const int64_t duration = *releaseTimestamp - pointer.DownTimestampNs;

    if (duration < 0 || duration > Config.TapMaxDurationNs)
    {
        return;
    }

    const int64_t interval = *releaseTimestamp - lastTap.TimestampNs;
    const float distance = DistancePixels(pointer.X, pointer.Y, lastTap.X, lastTap.Y);

    if (lastTap.Valid &&
        interval >= 0 &&
        interval <= Config.DoubleClickMaxIntervalNs &&
        distance <= Config.DoubleTapMaxDistancePixels)
    {
        controller.Focus(camera, math::Float2{ pointer.X, pointer.Y }, viewport, Config.FocusTransitionSeconds);
        lastTap.Valid = false;
        return;
    }

    lastTap = TapRecord
    {
        .TimestampNs = *releaseTimestamp,
        .X = pointer.X,
        .Y = pointer.Y,
        .Valid = true,
    };
}

namespace
{
    bool IsTouchOrPen(input::DeviceKind device) noexcept
    {
        return device == input::DeviceKind::Touch || device == input::DeviceKind::Pen;
    }

    float DistancePixels(float ax, float ay, float bx, float by) noexcept
    {
        return std::hypot(bx - ax, by - ay);
    }

    const input::PointerState* FindPointer(std::span<const input::PointerState> pointers,
                                           int32_t pointer_id) noexcept
    {
        for (const input::PointerState& pointer : pointers)
        {
            if (pointer.Id == pointer_id)
            {
                return &pointer;
            }
        }

        return nullptr;
    }

    std::optional<int64_t> FindPointerUpTimestamp(std::span<const input::InputEvent> events,
                                                  int32_t pointer_id) noexcept
    {
        for (const input::InputEvent& event : events)
        {
            if (event.Kind == input::InputEventKind::PointerUp && event.PointerId == pointer_id)
            {
                return event.TimestampNs;
            }
        }

        return std::nullopt;
    }
}
