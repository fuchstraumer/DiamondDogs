#include "InputFrame.hpp"
#include "InputTypes.hpp"
#include <algorithm>
#include <cstdint>
#include <span>

namespace
{
    bool IsInsideControlSpace(input::ControlId control) noexcept;

    bool IsButtonOrAxis(input::InputEventKind kind) noexcept;

    bool CanFold(const input::InputEvent& last, const input::InputEvent& event) noexcept;

    void Fold(input::InputEvent& last, const input::InputEvent& event) noexcept;

    input::CaptureFlags CaptureFlagFor(input::DeviceKind device) noexcept;
}

namespace input
{
    std::span<const InputEvent> InputFrame::Events() const noexcept
    {
        return events;
    }

    std::span<const uint32_t> InputFrame::Text() const noexcept
    {
        return text;
    }

    const ControlState& InputFrame::State(ControlId control) const noexcept
    {
        return states[static_cast<size_t>(control)];
    }

    float InputFrame::CursorX() const noexcept
    {
        return cursorX;
    }

    float InputFrame::CursorY() const noexcept
    {
        return cursorY;
    }

    bool InputFrame::HasFocus() const noexcept
    {
        return hasFocus;
    }

    CaptureFlags InputFrame::Capture() const noexcept
    {
        return capture;
    }

    bool InputFrame::IsCaptured(ControlId control) const noexcept
    {
        const CaptureFlags controlFlag = CaptureFlagFor(DeviceOf(control));

        return Any(capture & controlFlag);
    }

    std::span<const PointerState> InputFrame::Pointers() const noexcept
    {
        return pointers;
    }

    int32_t InputFrame::ActivePointerCount() const noexcept
    {
        return activePointerCount;
    }

    bool InputFrame::IsTouchCaptured() const noexcept
    {
        return Any(capture & CaptureFlags::Touch);
    }

    int32_t InputFrame::DroppedEventCount() const noexcept
    {
        return droppedEventCount;
    }

    int32_t InputFrame::DroppedTextCount() const noexcept
    {
        return droppedTextCount;
    }

    FrameAssembler::FrameAssembler(int32_t event_capacity, int32_t text_capacity) :
      states{},
      eventCapacity{ event_capacity },
      textCapacity{ text_capacity },
      cursorX{ 0.0f },
      cursorY{ 0.0f },
      hasFocus{ true },
      capture{ CaptureFlags::Invalid },
      droppedEventCount{ 0 },
      droppedTextCount{ 0 }
    {
        events.reserve(static_cast<size_t>(event_capacity));
        text.reserve(static_cast<size_t>(text_capacity));
    }

    void FrameAssembler::StartFrame() noexcept
    {
        events.clear();
        text.clear();
        droppedEventCount = 0;
        droppedTextCount = 0;
        capture = CaptureFlags::Invalid;

        for (ControlState& state : states)
        {
            state.PressedThisFrame = false;
            state.ReleasedThisFrame = false;
            state.Delta = 0.0f;
        }

        int32_t writeIndex = 0;

        for (int32_t readIndex = 0; readIndex < pointerCount; ++readIndex)
        {
            const PointerState& source = pointers[static_cast<size_t>(readIndex)];

            if (!source.Active)
            {
                continue;
            }

            PointerState& destination = pointers[static_cast<size_t>(writeIndex)];
            destination = source;
            destination.PreviousX = destination.X;
            destination.PreviousY = destination.Y;
            destination.PressedThisFrame = false;
            destination.ReleasedThisFrame = false;
            destination.CanceledThisFrame = false;
            ++writeIndex;
        }

        pointerCount = writeIndex;
    }

    void FrameAssembler::Append(const InputEvent& event) noexcept
    {
        if (IsButtonOrAxis(event.Kind) && !IsInsideControlSpace(event.Control))
        {
            ++droppedEventCount;
            return;
        }

        if (event.Kind == InputEventKind::PointerDown)
        {
            if (!applyPointerDown(event))
            {
                ++droppedEventCount;
                return;
            }

            storeEvent(event);
            return;
        }

        applyToState(event);
        storeEvent(event);

        if (event.Kind == InputEventKind::FocusLost)
        {
            releaseHeldControls(event.TimestampNs);
            cancelActivePointers(event.TimestampNs);
        }
    }

    void FrameAssembler::SetCapture(CaptureFlags flags) noexcept
    {
        capture = flags;
    }

    const InputFrame& FrameAssembler::FinishFrame() noexcept
    {
        int32_t activeCount = 0;

        for (int32_t pointerIndex = 0; pointerIndex < pointerCount; ++pointerIndex)
        {
            if (pointers[static_cast<size_t>(pointerIndex)].Active)
            {
                ++activeCount;
            }
        }

        frame.events = events;
        frame.text = text;
        frame.states = states;
        frame.pointers = std::span<const PointerState>{ pointers.data(), static_cast<size_t>(pointerCount) };
        frame.activePointerCount = activeCount;
        frame.cursorX = cursorX;
        frame.cursorY = cursorY;
        frame.hasFocus = hasFocus;
        frame.capture = capture;
        frame.droppedEventCount = droppedEventCount;
        frame.droppedTextCount = droppedTextCount;

        return frame;
    }

    void FrameAssembler::applyToState(const InputEvent& event) noexcept
    {
        switch (event.Kind)
        {
        case InputEventKind::ButtonDown:
            applyButtonDown(event);
            break;
        case InputEventKind::ButtonUp:
            applyButtonUp(event);
            break;
        case InputEventKind::AxisValue:
            states[static_cast<size_t>(event.Control)].Value = event.X;
            break;
        case InputEventKind::AxisDelta:
            states[static_cast<size_t>(event.Control)].Delta += event.X;
            break;
        case InputEventKind::Text:
            appendText(event.CodePoint);
            break;
        case InputEventKind::FocusGained:
            hasFocus = true;
            break;
        case InputEventKind::FocusLost:
            hasFocus = false;
            break;
        case InputEventKind::CursorPosition:
            applyCursorPosition(event);
            break;
        case InputEventKind::PointerMove:
            applyPointerMove(event);
            break;
        case InputEventKind::PointerUp:
            applyPointerUp(event);
            break;
        case InputEventKind::PointerCancel:
            applyPointerCancel(event);
            break;
        default:
            break;
        }
    }

    void FrameAssembler::applyButtonDown(const InputEvent& event) noexcept
    {
        ControlState& state = states[static_cast<size_t>(event.Control)];

        // a repeat on a held key changes nothing, so the Hold timing of the first press stays correct
        if (state.Down)
        {
            return;
        }

        state.Down = true;
        state.PressedThisFrame = true;
        state.Value = 1.0f;
        state.LastChangeNs = event.TimestampNs;
    }

    void FrameAssembler::applyButtonUp(const InputEvent& event) noexcept
    {
        ControlState& state = states[static_cast<size_t>(event.Control)];

        if (!state.Down)
        {
            return;
        }

        state.Down = false;
        state.ReleasedThisFrame = true;
        state.Value = 0.0f;
        state.LastChangeNs = event.TimestampNs;
    }

    void FrameAssembler::applyCursorPosition(const InputEvent& event) noexcept
    {
        cursorX = event.X;
        cursorY = event.Y;
    }

    bool FrameAssembler::applyPointerDown(const InputEvent& event) noexcept
    {
        const int32_t existingIndex = findActivePointerIndex(event.PointerId);

        if (existingIndex >= 0)
        {
            PointerState& existing = pointers[static_cast<size_t>(existingIndex)];
            existing.X = event.X;
            existing.Y = event.Y;
            return true;
        }

        if (pointerCount >= k_MaxPointers)
        {
            return false;
        }

        PointerState& added = pointers[static_cast<size_t>(pointerCount)];
        added.Id = event.PointerId;
        added.Device = event.Device;
        added.DownTimestampNs = event.TimestampNs;
        added.StartX = event.X;
        added.StartY = event.Y;
        added.X = event.X;
        added.Y = event.Y;
        added.PreviousX = event.X;
        added.PreviousY = event.Y;
        added.Active = true;
        added.PressedThisFrame = true;
        added.ReleasedThisFrame = false;
        added.CanceledThisFrame = false;
        ++pointerCount;
        return true;
    }

    void FrameAssembler::applyPointerMove(const InputEvent& event) noexcept
    {
        const int32_t index = findActivePointerIndex(event.PointerId);

        if (index < 0)
        {
            return;
        }

        PointerState& pointer = pointers[static_cast<size_t>(index)];
        pointer.X = event.X;
        pointer.Y = event.Y;
    }

    void FrameAssembler::applyPointerUp(const InputEvent& event) noexcept
    {
        const int32_t index = findActivePointerIndex(event.PointerId);

        if (index < 0)
        {
            return;
        }

        PointerState& pointer = pointers[static_cast<size_t>(index)];
        pointer.X = event.X;
        pointer.Y = event.Y;
        pointer.Active = false;
        pointer.ReleasedThisFrame = true;
    }

    void FrameAssembler::applyPointerCancel(const InputEvent& event) noexcept
    {
        const int32_t index = findActivePointerIndex(event.PointerId);

        if (index < 0)
        {
            return;
        }

        PointerState& pointer = pointers[static_cast<size_t>(index)];
        pointer.Active = false;
        pointer.CanceledThisFrame = true;
    }

    int32_t FrameAssembler::findActivePointerIndex(int32_t pointer_id) const noexcept
    {
        for (int32_t pointerIndex = 0; pointerIndex < pointerCount; ++pointerIndex)
        {
            const PointerState& pointer = pointers[static_cast<size_t>(pointerIndex)];

            if (pointer.Active && pointer.Id == pointer_id)
            {
                return pointerIndex;
            }
        }

        return -1;
    }

    void FrameAssembler::appendText(uint32_t code_point) noexcept
    {
        if (std::ssize(text) >= textCapacity)
        {
            ++droppedTextCount;
            return;
        }

        text.push_back(code_point);
    }

    void FrameAssembler::storeEvent(const InputEvent& event) noexcept
    {
        if (std::ssize(events) < eventCapacity)
        {
            events.push_back(event);
            return;
        }

        if (!events.empty() && CanFold(events.back(), event))
        {
            Fold(events.back(), event);
            return;
        }

        ++droppedEventCount;
    }

    void FrameAssembler::releaseHeldControls(int64_t timestamp_ns) noexcept
    {
        for (int32_t controlIndex = 0; controlIndex < k_ControlCount; ++controlIndex)
        {
            if (!states[static_cast<size_t>(controlIndex)].Down)
            {
                continue;
            }

            const ControlId control = static_cast<ControlId>(controlIndex);

            InputEvent release{};
            release.TimestampNs = timestamp_ns;
            release.Control = control;
            release.Kind = InputEventKind::ButtonUp;
            release.Device = DeviceOf(control);
            release.Flags = EventFlags::Synthesized;

            applyButtonUp(release);
            storeEvent(release);
        }
    }

    void FrameAssembler::cancelActivePointers(int64_t timestamp_ns) noexcept
    {
        for (int32_t pointerIndex = 0; pointerIndex < pointerCount; ++pointerIndex)
        {
            const PointerState& pointer = pointers[static_cast<size_t>(pointerIndex)];

            if (!pointer.Active)
            {
                continue;
            }

            InputEvent cancel{};
            cancel.TimestampNs = timestamp_ns;
            cancel.PointerId = pointer.Id;
            cancel.Kind = InputEventKind::PointerCancel;
            cancel.Device = pointer.Device;
            cancel.Flags = EventFlags::Synthesized;

            applyPointerCancel(cancel);
            storeEvent(cancel);
        }
    }
}

namespace
{
    bool IsInsideControlSpace(input::ControlId control) noexcept
    {
        const int32_t value = static_cast<int32_t>(control);

        return value > 0 && value < input::k_ControlCount;
    }

    bool IsButtonOrAxis(input::InputEventKind kind) noexcept
    {
        return kind == input::InputEventKind::ButtonDown || kind == input::InputEventKind::ButtonUp ||
            kind == input::InputEventKind::AxisValue || kind == input::InputEventKind::AxisDelta;
    }

    bool CanFold(const input::InputEvent& last, const input::InputEvent& event) noexcept
    {
        if (last.Kind != event.Kind)
        {
            return false;
        }

        if (event.Kind == input::InputEventKind::PointerMove)
        {
            return last.PointerId == event.PointerId;
        }

        const bool foldableKind = event.Kind == input::InputEventKind::AxisDelta ||
            event.Kind == input::InputEventKind::CursorPosition;

        return foldableKind && last.Control == event.Control;
    }

    void Fold(input::InputEvent& last, const input::InputEvent& event) noexcept
    {
        if (event.Kind == input::InputEventKind::AxisDelta)
        {
            last.X += event.X;
            last.Y += event.Y;
        }
        else
        {
            last.X = event.X;
            last.Y = event.Y;
        }

        last.TimestampNs = std::max(last.TimestampNs, event.TimestampNs);
    }

    input::CaptureFlags CaptureFlagFor(input::DeviceKind device) noexcept
    {
        switch (device)
        {
        case input::DeviceKind::Keyboard:
            return input::CaptureFlags::Keyboard;
        case input::DeviceKind::Mouse:
            return input::CaptureFlags::Mouse;
        case input::DeviceKind::Gamepad:
            return input::CaptureFlags::Gamepad;
        case input::DeviceKind::Touch:
            return input::CaptureFlags::Touch;
        default:
            return input::CaptureFlags::Invalid;
        }
    }
}
