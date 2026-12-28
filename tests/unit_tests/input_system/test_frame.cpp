#include "InputFrame.hpp"
#include "InputTypes.hpp"
#include <gtest/gtest.h>
#include <array>
#include <cstdint>

namespace
{
    constexpr int32_t k_EventCapacity = 64;
    constexpr int32_t k_TextCapacity = 16;

    input::InputEvent MakeButton(input::InputEventKind kind, input::ControlId control, int64_t timestamp_ns)
    {
        input::InputEvent event{};
        event.TimestampNs = timestamp_ns;
        event.Control = control;
        event.Kind = kind;
        event.Device = input::DeviceOf(control);

        return event;
    }

    input::InputEvent MakeAxis(input::InputEventKind kind, input::ControlId control, float x, float y)
    {
        input::InputEvent event{};
        event.Control = control;
        event.Kind = kind;
        event.Device = input::DeviceOf(control);
        event.X = x;
        event.Y = y;

        return event;
    }

    input::InputEvent MakeText(uint32_t code_point)
    {
        input::InputEvent event{};
        event.Kind = input::InputEventKind::Text;
        event.CodePoint = code_point;

        return event;
    }

    input::InputEvent MakeKind(input::InputEventKind kind, int64_t timestamp_ns)
    {
        input::InputEvent event{};
        event.TimestampNs = timestamp_ns;
        event.Kind = kind;

        return event;
    }

    input::InputEvent MakePointer(input::InputEventKind kind, int32_t pointer_id, input::DeviceKind device,
        float x, float y, int64_t timestamp_ns)
    {
        input::InputEvent event{};
        event.TimestampNs = timestamp_ns;
        event.Kind = kind;
        event.Device = device;
        event.PointerId = pointer_id;
        event.X = x;
        event.Y = y;

        return event;
    }

    void ExpectReleasedAt(const input::ControlState& state, int64_t timestamp_ns, input::ControlId control)
    {
        EXPECT_FALSE(state.Down) << input::ToString(control);
        EXPECT_TRUE(state.ReleasedThisFrame) << input::ToString(control);
        EXPECT_EQ(state.LastChangeNs, timestamp_ns) << input::ToString(control);
    }

    void ExpectSynthesizedRelease(const input::InputEvent& release, int64_t timestamp_ns)
    {
        EXPECT_EQ(release.Kind, input::InputEventKind::ButtonUp);
        EXPECT_TRUE(input::Any(release.Flags & input::EventFlags::Synthesized));
        EXPECT_EQ(release.TimestampNs, timestamp_ns);
    }

    void ExpectSynthesizedCancel(const input::InputEvent& cancel, int32_t pointer_id, input::DeviceKind device,
        int64_t timestamp_ns)
    {
        EXPECT_EQ(cancel.Kind, input::InputEventKind::PointerCancel);
        EXPECT_EQ(cancel.PointerId, pointer_id);
        EXPECT_EQ(cancel.Device, device);
        EXPECT_EQ(cancel.TimestampNs, timestamp_ns);
        EXPECT_TRUE(input::Any(cancel.Flags & input::EventFlags::Synthesized));
    }

    void ExpectCanceledState(const input::PointerState& pointer)
    {
        EXPECT_FALSE(pointer.Active);
        EXPECT_TRUE(pointer.CanceledThisFrame);
        EXPECT_FALSE(pointer.ReleasedThisFrame);
    }
}

TEST(FrameAssembler, PressSetsDownAndTheEdgeFlag)
{
    input::FrameAssembler assembler(k_EventCapacity, k_TextCapacity);
    assembler.StartFrame();
    assembler.Append(MakeButton(input::InputEventKind::ButtonDown, input::ControlId::KeyW, 100));

    const input::InputFrame& frame = assembler.FinishFrame();
    const input::ControlState& state = frame.State(input::ControlId::KeyW);

    EXPECT_TRUE(state.Down);
    EXPECT_TRUE(state.PressedThisFrame);
    EXPECT_FALSE(state.ReleasedThisFrame);
    EXPECT_EQ(state.LastChangeNs, 100);
    EXPECT_EQ(frame.Events().size(), 1u);
}

TEST(FrameAssembler, ReleaseClearsDownAndSetsTheEdgeFlag)
{
    input::FrameAssembler assembler(k_EventCapacity, k_TextCapacity);
    assembler.StartFrame();
    assembler.Append(MakeButton(input::InputEventKind::ButtonDown, input::ControlId::KeyW, 100));
    assembler.StartFrame();
    assembler.Append(MakeButton(input::InputEventKind::ButtonUp, input::ControlId::KeyW, 200));

    const input::ControlState& state = assembler.FinishFrame().State(input::ControlId::KeyW);

    EXPECT_FALSE(state.Down);
    EXPECT_FALSE(state.PressedThisFrame);
    EXPECT_TRUE(state.ReleasedThisFrame);
    EXPECT_EQ(state.LastChangeNs, 200);
}

TEST(FrameAssembler, PressAndReleaseInOneFrameKeepBothFlags)
{
    input::FrameAssembler assembler(k_EventCapacity, k_TextCapacity);
    assembler.StartFrame();
    assembler.Append(MakeButton(input::InputEventKind::ButtonDown, input::ControlId::Space, 100));
    assembler.Append(MakeButton(input::InputEventKind::ButtonUp, input::ControlId::Space, 150));

    const input::ControlState& state = assembler.FinishFrame().State(input::ControlId::Space);

    EXPECT_FALSE(state.Down);
    EXPECT_TRUE(state.PressedThisFrame);
    EXPECT_TRUE(state.ReleasedThisFrame);
}

TEST(FrameAssembler, DownPersistsAcrossFramesWhileTheFlagsClear)
{
    input::FrameAssembler assembler(k_EventCapacity, k_TextCapacity);
    assembler.StartFrame();
    assembler.Append(MakeButton(input::InputEventKind::ButtonDown, input::ControlId::KeyA, 100));
    assembler.StartFrame();

    const input::InputFrame& frame = assembler.FinishFrame();
    const input::ControlState& state = frame.State(input::ControlId::KeyA);

    EXPECT_TRUE(state.Down);
    EXPECT_FALSE(state.PressedThisFrame);
    EXPECT_EQ(state.LastChangeNs, 100);
    EXPECT_TRUE(frame.Events().empty());
}

TEST(FrameAssembler, KeyRepeatDoesNotPressAgain)
{
    input::FrameAssembler assembler(k_EventCapacity, k_TextCapacity);
    assembler.StartFrame();
    assembler.Append(MakeButton(input::InputEventKind::ButtonDown, input::ControlId::KeyA, 100));
    assembler.StartFrame();
    assembler.Append(MakeButton(input::InputEventKind::ButtonDown, input::ControlId::KeyA, 600));

    const input::ControlState& state = assembler.FinishFrame().State(input::ControlId::KeyA);

    EXPECT_TRUE(state.Down);
    EXPECT_FALSE(state.PressedThisFrame);
    EXPECT_EQ(state.LastChangeNs, 100);
}

TEST(FrameAssembler, DeltasSumInAFrameAndResetAtStartFrame)
{
    input::FrameAssembler assembler(k_EventCapacity, k_TextCapacity);
    assembler.StartFrame();
    assembler.Append(MakeAxis(input::InputEventKind::AxisDelta, input::ControlId::MouseX, 3.0f, 0.0f));
    assembler.Append(MakeAxis(input::InputEventKind::AxisDelta, input::ControlId::MouseX, -1.0f, 0.0f));
    assembler.Append(MakeAxis(input::InputEventKind::AxisDelta, input::ControlId::MouseX, 0.5f, 0.0f));

    EXPECT_FLOAT_EQ(assembler.FinishFrame().State(input::ControlId::MouseX).Delta, 2.5f);

    assembler.StartFrame();

    EXPECT_FLOAT_EQ(assembler.FinishFrame().State(input::ControlId::MouseX).Delta, 0.0f);
}

TEST(FrameAssembler, AxisValuePersistsAcrossFrames)
{
    input::FrameAssembler assembler(k_EventCapacity, k_TextCapacity);
    assembler.StartFrame();
    assembler.Append(MakeAxis(input::InputEventKind::AxisValue, input::ControlId::GamepadLeftStickX, 0.75f, 0.0f));
    assembler.StartFrame();

    EXPECT_FLOAT_EQ(assembler.FinishFrame().State(input::ControlId::GamepadLeftStickX).Value, 0.75f);
}

TEST(FrameAssembler, CursorKeepsTheLastValueAcrossFrames)
{
    input::FrameAssembler assembler(k_EventCapacity, k_TextCapacity);
    assembler.StartFrame();
    assembler.Append(MakeAxis(input::InputEventKind::CursorPosition, input::ControlId::Invalid, 10.0f, 20.0f));
    assembler.Append(MakeAxis(input::InputEventKind::CursorPosition, input::ControlId::Invalid, 30.0f, 40.0f));
    assembler.StartFrame();

    const input::InputFrame& frame = assembler.FinishFrame();

    EXPECT_FLOAT_EQ(frame.CursorX(), 30.0f);
    EXPECT_FLOAT_EQ(frame.CursorY(), 40.0f);
}

TEST(FrameAssembler, FocusLossReleasesEveryHeldControlWithSynthesizedEvents)
{
    input::FrameAssembler assembler(k_EventCapacity, k_TextCapacity);
    assembler.StartFrame();
    assembler.Append(MakeButton(input::InputEventKind::ButtonDown, input::ControlId::KeyW, 100));
    assembler.Append(MakeButton(input::InputEventKind::ButtonDown, input::ControlId::MouseLeft, 110));
    assembler.Append(MakeButton(input::InputEventKind::ButtonDown, input::ControlId::GamepadSouth, 120));
    assembler.StartFrame();
    assembler.Append(MakeKind(input::InputEventKind::FocusLost, 500));

    const input::InputFrame& frame = assembler.FinishFrame();

    EXPECT_FALSE(frame.HasFocus());
    ExpectReleasedAt(frame.State(input::ControlId::KeyW), 500, input::ControlId::KeyW);
    ExpectReleasedAt(frame.State(input::ControlId::MouseLeft), 500, input::ControlId::MouseLeft);
    ExpectReleasedAt(frame.State(input::ControlId::GamepadSouth), 500, input::ControlId::GamepadSouth);

    ASSERT_EQ(frame.Events().size(), 4u);
    ExpectSynthesizedRelease(frame.Events()[1], 500);
    ExpectSynthesizedRelease(frame.Events()[2], 500);
    ExpectSynthesizedRelease(frame.Events()[3], 500);
}

TEST(FrameAssembler, FocusGainedSetsFocus)
{
    input::FrameAssembler assembler(k_EventCapacity, k_TextCapacity);
    assembler.StartFrame();
    assembler.Append(MakeKind(input::InputEventKind::FocusLost, 10));
    assembler.Append(MakeKind(input::InputEventKind::FocusGained, 20));

    EXPECT_TRUE(assembler.FinishFrame().HasFocus());
}

TEST(FrameAssembler, AdjacentDeltasFoldWhenTheEventListIsFull)
{
    input::FrameAssembler assembler(4, k_TextCapacity);
    assembler.StartFrame();
    assembler.Append(MakeButton(input::InputEventKind::ButtonDown, input::ControlId::KeyA, 1));
    assembler.Append(MakeButton(input::InputEventKind::ButtonUp, input::ControlId::KeyA, 2));
    assembler.Append(MakeAxis(input::InputEventKind::AxisDelta, input::ControlId::MouseX, 1.0f, 0.0f));
    assembler.Append(MakeAxis(input::InputEventKind::AxisDelta, input::ControlId::MouseX, 2.0f, 0.0f));

    input::InputEvent late = MakeAxis(input::InputEventKind::AxisDelta, input::ControlId::MouseX, 4.0f, 0.0f);
    late.TimestampNs = 99;
    assembler.Append(late);

    const input::InputFrame& frame = assembler.FinishFrame();

    ASSERT_EQ(frame.Events().size(), 4u);
    EXPECT_FLOAT_EQ(frame.Events()[3].X, 6.0f);
    EXPECT_EQ(frame.Events()[3].TimestampNs, 99);
    EXPECT_EQ(frame.DroppedEventCount(), 0);
    EXPECT_FLOAT_EQ(frame.State(input::ControlId::MouseX).Delta, 7.0f);
}

TEST(FrameAssembler, ButtonDownWhenFullIsDroppedButStillUpdatesState)
{
    input::FrameAssembler assembler(4, k_TextCapacity);
    assembler.StartFrame();
    assembler.Append(MakeAxis(input::InputEventKind::AxisDelta, input::ControlId::MouseX, 1.0f, 0.0f));
    assembler.Append(MakeAxis(input::InputEventKind::AxisDelta, input::ControlId::MouseY, 1.0f, 0.0f));
    assembler.Append(MakeAxis(input::InputEventKind::AxisDelta, input::ControlId::WheelY, 1.0f, 0.0f));
    assembler.Append(MakeAxis(input::InputEventKind::AxisDelta, input::ControlId::WheelX, 1.0f, 0.0f));
    assembler.Append(MakeButton(input::InputEventKind::ButtonDown, input::ControlId::KeyF, 7));

    const input::InputFrame& frame = assembler.FinishFrame();
    const input::ControlState& state = frame.State(input::ControlId::KeyF);

    EXPECT_EQ(frame.Events().size(), 4u);
    EXPECT_EQ(frame.DroppedEventCount(), 1);
    EXPECT_TRUE(state.Down);
    EXPECT_TRUE(state.PressedThisFrame);
}

TEST(FrameAssembler, CursorFoldsIntoTheLastCursorEventWhenFull)
{
    input::FrameAssembler assembler(1, k_TextCapacity);
    assembler.StartFrame();
    assembler.Append(MakeAxis(input::InputEventKind::CursorPosition, input::ControlId::Invalid, 1.0f, 2.0f));
    assembler.Append(MakeAxis(input::InputEventKind::CursorPosition, input::ControlId::Invalid, 5.0f, 6.0f));

    const input::InputFrame& frame = assembler.FinishFrame();

    ASSERT_EQ(frame.Events().size(), 1u);
    EXPECT_FLOAT_EQ(frame.Events()[0].X, 5.0f);
    EXPECT_FLOAT_EQ(frame.Events()[0].Y, 6.0f);
    EXPECT_EQ(frame.DroppedEventCount(), 0);
}

TEST(FrameAssembler, TextBeyondCapacityIsCountedAsDropped)
{
    input::FrameAssembler assembler(k_EventCapacity, 2);
    assembler.StartFrame();
    assembler.Append(MakeText(U'a'));
    assembler.Append(MakeText(U'b'));
    assembler.Append(MakeText(U'c'));
    assembler.Append(MakeText(0x1F600));

    const input::InputFrame& frame = assembler.FinishFrame();

    ASSERT_EQ(frame.Text().size(), 2u);
    EXPECT_EQ(frame.Text()[0], U'a');
    EXPECT_EQ(frame.Text()[1], U'b');
    EXPECT_EQ(frame.DroppedTextCount(), 2);
    EXPECT_EQ(frame.DroppedEventCount(), 0);
}

TEST(FrameAssembler, EachDroppedCodePointCountsOnceInTheTextCounter)
{
    input::FrameAssembler assembler(k_EventCapacity, 1);
    assembler.StartFrame();
    assembler.Append(MakeText(U'a'));

    EXPECT_EQ(assembler.FinishFrame().DroppedTextCount(), 0);

    assembler.Append(MakeText(U'b'));

    EXPECT_EQ(assembler.FinishFrame().DroppedTextCount(), 1);

    assembler.Append(MakeText(U'c'));

    EXPECT_EQ(assembler.FinishFrame().DroppedTextCount(), 2);
    EXPECT_EQ(assembler.FinishFrame().DroppedEventCount(), 0);

    assembler.StartFrame();

    EXPECT_EQ(assembler.FinishFrame().DroppedTextCount(), 0);
}

TEST(FrameAssembler, TextEventOnAFullEventListCountsOnlyAsADroppedEvent)
{
    input::FrameAssembler assembler(1, k_TextCapacity);
    assembler.StartFrame();
    assembler.Append(MakeButton(input::InputEventKind::ButtonDown, input::ControlId::KeyA, 1));
    assembler.Append(MakeText(U'a'));

    const input::InputFrame& frame = assembler.FinishFrame();

    ASSERT_EQ(frame.Text().size(), 1u);
    EXPECT_EQ(frame.DroppedEventCount(), 1);
    EXPECT_EQ(frame.DroppedTextCount(), 0);
}

TEST(FrameAssembler, CaptureFollowsTheDeviceClassOfTheControl)
{
    input::FrameAssembler assembler(k_EventCapacity, k_TextCapacity);
    assembler.StartFrame();
    assembler.SetCapture(input::CaptureFlags::Keyboard);

    const input::InputFrame& frame = assembler.FinishFrame();

    EXPECT_TRUE(frame.IsCaptured(input::ControlId::KeyA));
    EXPECT_FALSE(frame.IsCaptured(input::ControlId::MouseLeft));
    EXPECT_FALSE(frame.IsCaptured(input::ControlId::GamepadSouth));

    assembler.StartFrame();

    EXPECT_EQ(assembler.FinishFrame().Capture(), input::CaptureFlags::Invalid);
}

TEST(FrameAssembler, AControlOutsideTheSpaceIsDroppedAndCounted)
{
    input::FrameAssembler assembler(k_EventCapacity, k_TextCapacity);
    assembler.StartFrame();
    assembler.Append(MakeButton(input::InputEventKind::ButtonDown, static_cast<input::ControlId>(0x0300), 1));

    const input::InputFrame& frame = assembler.FinishFrame();

    EXPECT_TRUE(frame.Events().empty());
    EXPECT_EQ(frame.DroppedEventCount(), 1);
}

TEST(FrameAssembler, MultiPointerLifecycleTracksPositionsAndEdges)
{
    input::FrameAssembler assembler(k_EventCapacity, k_TextCapacity);
    assembler.StartFrame();
    assembler.Append(MakePointer(input::InputEventKind::PointerDown, 1, input::DeviceKind::Touch, 10.0f, 20.0f, 100));
    assembler.Append(MakePointer(input::InputEventKind::PointerDown, 2, input::DeviceKind::Pen, 50.0f, 60.0f, 110));

    {
        const input::InputFrame& frame = assembler.FinishFrame();

        ASSERT_EQ(frame.Pointers().size(), 2u);
        EXPECT_EQ(frame.ActivePointerCount(), 2);

        const input::PointerState& first = frame.Pointers()[0];
        EXPECT_EQ(first.Id, 1);
        EXPECT_EQ(first.Device, input::DeviceKind::Touch);
        EXPECT_EQ(first.DownTimestampNs, 100);
        EXPECT_FLOAT_EQ(first.StartX, 10.0f);
        EXPECT_FLOAT_EQ(first.StartY, 20.0f);
        EXPECT_FLOAT_EQ(first.X, 10.0f);
        EXPECT_FLOAT_EQ(first.Y, 20.0f);
        EXPECT_FLOAT_EQ(first.PreviousX, 10.0f);
        EXPECT_FLOAT_EQ(first.PreviousY, 20.0f);
        EXPECT_TRUE(first.Active);
        EXPECT_TRUE(first.PressedThisFrame);
        EXPECT_FALSE(first.ReleasedThisFrame);
        EXPECT_FALSE(first.CanceledThisFrame);
    }

    assembler.StartFrame();
    assembler.Append(MakePointer(input::InputEventKind::PointerMove, 1, input::DeviceKind::Touch, 15.0f, 25.0f, 200));
    assembler.Append(MakePointer(input::InputEventKind::PointerMove, 1, input::DeviceKind::Touch, 22.0f, 34.0f, 210));
    assembler.Append(MakePointer(input::InputEventKind::PointerUp, 2, input::DeviceKind::Pen, 80.0f, 90.0f, 220));

    {
        const input::InputFrame& frame = assembler.FinishFrame();

        ASSERT_EQ(frame.Pointers().size(), 2u);
        EXPECT_EQ(frame.ActivePointerCount(), 1);

        const input::PointerState& first = frame.Pointers()[0];
        EXPECT_TRUE(first.Active);
        EXPECT_FALSE(first.PressedThisFrame);
        EXPECT_FLOAT_EQ(first.StartX, 10.0f);
        EXPECT_FLOAT_EQ(first.StartY, 20.0f);
        EXPECT_FLOAT_EQ(first.PreviousX, 10.0f);
        EXPECT_FLOAT_EQ(first.PreviousY, 20.0f);
        EXPECT_FLOAT_EQ(first.X, 22.0f);
        EXPECT_FLOAT_EQ(first.Y, 34.0f);

        const input::PointerState& second = frame.Pointers()[1];
        EXPECT_FALSE(second.Active);
        EXPECT_TRUE(second.ReleasedThisFrame);
        EXPECT_FALSE(second.CanceledThisFrame);
        EXPECT_FLOAT_EQ(second.X, 80.0f);
        EXPECT_FLOAT_EQ(second.Y, 90.0f);
    }

    assembler.StartFrame();

    {
        const input::InputFrame& frame = assembler.FinishFrame();

        ASSERT_EQ(frame.Pointers().size(), 1u);
        EXPECT_EQ(frame.ActivePointerCount(), 1);
        EXPECT_EQ(frame.Pointers()[0].Id, 1);
        EXPECT_FLOAT_EQ(frame.Pointers()[0].PreviousX, 22.0f);
        EXPECT_FLOAT_EQ(frame.Pointers()[0].PreviousY, 34.0f);
    }
}

TEST(FrameAssembler, DuplicatePointerDownUpdatesActiveSlotPosition)
{
    input::FrameAssembler assembler(k_EventCapacity, k_TextCapacity);
    assembler.StartFrame();
    assembler.Append(MakePointer(input::InputEventKind::PointerDown, 5, input::DeviceKind::Touch, 10.0f, 20.0f, 100));
    assembler.StartFrame();
    assembler.Append(MakePointer(input::InputEventKind::PointerDown, 5, input::DeviceKind::Touch, 40.0f, 50.0f, 200));

    const input::InputFrame& frame = assembler.FinishFrame();

    ASSERT_EQ(frame.Pointers().size(), 1u);
    EXPECT_EQ(frame.ActivePointerCount(), 1);
    EXPECT_FLOAT_EQ(frame.Pointers()[0].StartX, 10.0f);
    EXPECT_FLOAT_EQ(frame.Pointers()[0].X, 40.0f);
    EXPECT_FLOAT_EQ(frame.Pointers()[0].Y, 50.0f);
    EXPECT_FALSE(frame.Pointers()[0].PressedThisFrame);
}

TEST(FrameAssembler, PointerDownBeyondMaxPointersIsDroppedAndNotStored)
{
    input::FrameAssembler assembler(k_EventCapacity, k_TextCapacity);
    assembler.StartFrame();

    for (int32_t pointerIndex = 0; pointerIndex < input::k_MaxPointers; ++pointerIndex)
    {
        assembler.Append(MakePointer(
            input::InputEventKind::PointerDown,
            pointerIndex + 1,
            input::DeviceKind::Touch,
            static_cast<float>(pointerIndex),
            0.0f,
            100 + pointerIndex));
    }

    assembler.Append(MakePointer(
        input::InputEventKind::PointerDown,
        input::k_MaxPointers + 1,
        input::DeviceKind::Touch,
        99.0f,
        99.0f,
        999));

    const input::InputFrame& frame = assembler.FinishFrame();

    EXPECT_EQ(frame.Pointers().size(), static_cast<size_t>(input::k_MaxPointers));
    EXPECT_EQ(frame.ActivePointerCount(), input::k_MaxPointers);
    EXPECT_EQ(frame.Events().size(), static_cast<size_t>(input::k_MaxPointers));
    EXPECT_EQ(frame.DroppedEventCount(), 1);
}

TEST(FrameAssembler, PointerMoveFoldsWhenEventListIsFullAndMatchesPointerId)
{
    input::FrameAssembler assembler(1, k_TextCapacity);
    assembler.StartFrame();
    assembler.Append(MakePointer(input::InputEventKind::PointerMove, 3, input::DeviceKind::Touch, 1.0f, 2.0f, 10));
    assembler.Append(MakePointer(input::InputEventKind::PointerMove, 3, input::DeviceKind::Touch, 8.0f, 9.0f, 25));
    assembler.Append(MakePointer(input::InputEventKind::PointerMove, 4, input::DeviceKind::Touch, 5.0f, 6.0f, 30));

    const input::InputFrame& frame = assembler.FinishFrame();

    ASSERT_EQ(frame.Events().size(), 1u);
    EXPECT_EQ(frame.Events()[0].PointerId, 3);
    EXPECT_FLOAT_EQ(frame.Events()[0].X, 8.0f);
    EXPECT_FLOAT_EQ(frame.Events()[0].Y, 9.0f);
    EXPECT_EQ(frame.Events()[0].TimestampNs, 25);
    EXPECT_EQ(frame.DroppedEventCount(), 1);
}

TEST(FrameAssembler, FocusLossCancelsEveryActivePointerWithSynthesizedEvents)
{
    input::FrameAssembler assembler(k_EventCapacity, k_TextCapacity);
    assembler.StartFrame();
    assembler.Append(MakePointer(input::InputEventKind::PointerDown, 10, input::DeviceKind::Touch, 1.0f, 2.0f, 10));
    assembler.Append(MakePointer(input::InputEventKind::PointerDown, 20, input::DeviceKind::Pen, 3.0f, 4.0f, 20));
    assembler.StartFrame();
    assembler.Append(MakeKind(input::InputEventKind::FocusLost, 500));

    const input::InputFrame& frame = assembler.FinishFrame();

    EXPECT_FALSE(frame.HasFocus());
    ASSERT_EQ(frame.Pointers().size(), 2u);
    EXPECT_EQ(frame.ActivePointerCount(), 0);
    ExpectCanceledState(frame.Pointers()[0]);
    ExpectCanceledState(frame.Pointers()[1]);

    ASSERT_EQ(frame.Events().size(), 3u);
    EXPECT_EQ(frame.Events()[0].Kind, input::InputEventKind::FocusLost);
    ExpectSynthesizedCancel(frame.Events()[1], 10, input::DeviceKind::Touch, 500);
    ExpectSynthesizedCancel(frame.Events()[2], 20, input::DeviceKind::Pen, 500);
}

TEST(FrameAssembler, CanceledPointersCompactOutOnNextFrame)
{
    input::FrameAssembler assembler(k_EventCapacity, k_TextCapacity);
    assembler.StartFrame();
    assembler.Append(MakePointer(input::InputEventKind::PointerDown, 10, input::DeviceKind::Touch, 1.0f, 2.0f, 10));
    assembler.StartFrame();
    assembler.Append(MakeKind(input::InputEventKind::FocusLost, 500));
    assembler.StartFrame();

    EXPECT_TRUE(assembler.FinishFrame().Pointers().empty());
}

TEST(FrameAssembler, TouchCaptureFlagIsExposedThroughIsTouchCaptured)
{
    input::FrameAssembler assembler(k_EventCapacity, k_TextCapacity);
    assembler.StartFrame();
    EXPECT_FALSE(assembler.FinishFrame().IsTouchCaptured());

    assembler.SetCapture(input::CaptureFlags::Touch | input::CaptureFlags::Mouse);
    const input::InputFrame& frame = assembler.FinishFrame();

    EXPECT_TRUE(frame.IsTouchCaptured());
    EXPECT_TRUE(frame.IsCaptured(input::ControlId::MouseLeft));
    EXPECT_FALSE(frame.IsCaptured(input::ControlId::KeyA));
}
