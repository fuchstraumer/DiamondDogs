#include "ArcballCamera.hpp"
#include "ArcballController.hpp"
#include "ArcballInputAdapter.hpp"
#include "InputFrame.hpp"
#include <gtest/gtest.h>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <optional>

namespace
{
    using namespace math;

    constexpr CameraViewport k_Viewport{ .Width = 1920.0f, .Height = 1080.0f };
    constexpr int64_t k_FrameStepNs = 16'000'000;

    ArcballCamera MakeDefaultCamera() noexcept
    {
        ArcballCamera camera;
        camera.ReferencePlaneY = 0.0f;
        camera.SetState(ArcballCamera::State
        {
            .Target = Float3{ 10.0f, 0.0f, -5.0f },
            .Yaw = 0.6f,
            .Pitch = 0.35f,
            .Distance = 120.0f,
        });
        return camera;
    }

    input::InputEvent MakeButtonEvent(int64_t timestamp_ns,
                                      input::InputEventKind kind,
                                      input::DeviceKind device,
                                      input::ControlId control) noexcept
    {
        input::InputEvent event{};
        event.TimestampNs = timestamp_ns;
        event.Kind = kind;
        event.Device = device;
        event.Control = control;
        return event;
    }

    input::InputEvent MakeCursorEvent(int64_t timestamp_ns, float x, float y) noexcept
    {
        input::InputEvent event{};
        event.TimestampNs = timestamp_ns;
        event.X = x;
        event.Y = y;
        event.Kind = input::InputEventKind::CursorPosition;
        event.Device = input::DeviceKind::Mouse;
        return event;
    }

    input::InputEvent MakeAxisDeltaEvent(int64_t timestamp_ns, input::ControlId control, float delta) noexcept
    {
        input::InputEvent event{};
        event.TimestampNs = timestamp_ns;
        event.X = delta;
        event.Kind = input::InputEventKind::AxisDelta;
        event.Device = input::DeviceKind::Mouse;
        event.Control = control;
        return event;
    }

    input::InputEvent MakePointerEvent(int64_t timestamp_ns,
                                       input::InputEventKind kind,
                                       input::DeviceKind device,
                                       int32_t pointer_id,
                                       float x,
                                       float y) noexcept
    {
        input::InputEvent event{};
        event.TimestampNs = timestamp_ns;
        event.X = x;
        event.Y = y;
        event.Kind = kind;
        event.Device = device;
        event.PointerId = pointer_id;
        return event;
    }
}

TEST(ArcballInputAdapter, MouseLeftDragOrbitsAndAppliesInertiaOnRelease)
{
    ArcballCamera camera = MakeDefaultCamera();
    ArcballController controller;
    controller.Settings.Cinematic = false;
    controller.Settings.Inertia = true;
    ArcballInputAdapter adapter;
    input::FrameAssembler assembler{ 64, 16 };

    const float startYaw = camera.Current.Yaw;
    const float startPitch = camera.Current.Pitch;

    assembler.StartFrame();
    assembler.Append(MakeCursorEvent(k_FrameStepNs, 960.0f, 540.0f));
    assembler.Append(MakeButtonEvent(k_FrameStepNs, input::InputEventKind::ButtonDown, input::DeviceKind::Mouse, input::ControlId::MouseLeft));
    adapter.Apply(assembler.FinishFrame(), camera, controller, k_Viewport);
    controller.Update(camera, 1.0f / 60.0f);

    assembler.StartFrame();
    assembler.Append(MakeCursorEvent(2 * k_FrameStepNs, 1060.0f, 560.0f));
    assembler.Append(MakeAxisDeltaEvent(2 * k_FrameStepNs, input::ControlId::MouseX, 100.0f));
    assembler.Append(MakeAxisDeltaEvent(2 * k_FrameStepNs, input::ControlId::MouseY, 20.0f));
    adapter.Apply(assembler.FinishFrame(), camera, controller, k_Viewport);
    controller.Update(camera, 1.0f / 60.0f);

    const float expectedYaw = startYaw - (100.0f * adapter.Config.OrbitRadiansPerPixel);
    const float expectedPitch = startPitch + (20.0f * adapter.Config.OrbitRadiansPerPixel);
    EXPECT_NEAR(camera.Current.Yaw, expectedYaw, 1e-4f);
    EXPECT_NEAR(camera.Current.Pitch, expectedPitch, 1e-4f);

    assembler.StartFrame();
    assembler.Append(MakeButtonEvent(3 * k_FrameStepNs, input::InputEventKind::ButtonUp, input::DeviceKind::Mouse, input::ControlId::MouseLeft));
    adapter.Apply(assembler.FinishFrame(), camera, controller, k_Viewport);
    controller.Update(camera, 1.0f / 60.0f);

    EXPECT_TRUE(controller.IsMoving());
    EXPECT_LT(camera.Current.Yaw, expectedYaw);
}

TEST(ArcballInputAdapter, MouseRightDragPansScreen)
{
    ArcballCamera camera = MakeDefaultCamera();
    ArcballController controller;
    controller.Settings.Cinematic = false;
    ArcballInputAdapter adapter;
    input::FrameAssembler assembler{ 64, 16 };

    const Float2 fromCursor{ 900.0f, 600.0f };
    const Float2 toCursor{ 1020.0f, 640.0f };
    const std::optional<Float3> hit = camera.PickPlane(fromCursor, k_Viewport);
    ASSERT_TRUE(hit.has_value());

    assembler.StartFrame();
    assembler.Append(MakeCursorEvent(k_FrameStepNs, fromCursor.x, fromCursor.y));
    assembler.Append(MakeButtonEvent(k_FrameStepNs, input::InputEventKind::ButtonDown, input::DeviceKind::Mouse, input::ControlId::MouseRight));
    adapter.Apply(assembler.FinishFrame(), camera, controller, k_Viewport);

    assembler.StartFrame();
    assembler.Append(MakeCursorEvent(2 * k_FrameStepNs, toCursor.x, toCursor.y));
    assembler.Append(MakeAxisDeltaEvent(2 * k_FrameStepNs, input::ControlId::MouseX, toCursor.x - fromCursor.x));
    assembler.Append(MakeAxisDeltaEvent(2 * k_FrameStepNs, input::ControlId::MouseY, toCursor.y - fromCursor.y));
    adapter.Apply(assembler.FinishFrame(), camera, controller, k_Viewport);

    const std::optional<Float2> projected = camera.ProjectToScreen(*hit, k_Viewport);
    ASSERT_TRUE(projected.has_value());
    EXPECT_NEAR(projected->x, toCursor.x, 0.1f);
    EXPECT_NEAR(projected->y, toCursor.y, 0.1f);
}

TEST(ArcballInputAdapter, MouseWheelZoomsAtCursorAndRespectsCapture)
{
    ArcballCamera camera = MakeDefaultCamera();
    ArcballController controller;
    controller.Settings.SmoothSteps = false;
    controller.Settings.Cinematic = false;
    ArcballInputAdapter adapter;
    input::FrameAssembler assembler{ 64, 16 };

    const float startDistance = camera.Current.Distance;

    assembler.StartFrame();
    assembler.SetCapture(input::CaptureFlags::Mouse);
    assembler.Append(MakeCursorEvent(k_FrameStepNs, 960.0f, 540.0f));
    assembler.Append(MakeAxisDeltaEvent(k_FrameStepNs, input::ControlId::WheelY, 2.0f));
    adapter.Apply(assembler.FinishFrame(), camera, controller, k_Viewport);
    EXPECT_NEAR(camera.Current.Distance, startDistance, 1e-4f);

    assembler.StartFrame();
    assembler.SetCapture(input::CaptureFlags::Invalid);
    assembler.Append(MakeCursorEvent(2 * k_FrameStepNs, 960.0f, 540.0f));
    assembler.Append(MakeAxisDeltaEvent(2 * k_FrameStepNs, input::ControlId::WheelY, 2.0f));
    adapter.Apply(assembler.FinishFrame(), camera, controller, k_Viewport);
    EXPECT_NEAR(camera.Current.Distance, startDistance * std::exp(-2.0f * adapter.Config.WheelZoomPerNotch), 1e-2f);
}

TEST(ArcballInputAdapter, MouseDoubleClickAndKeyFFocus)
{
    ArcballCamera camera = MakeDefaultCamera();
    ArcballController controller;
    ArcballInputAdapter adapter;
    input::FrameAssembler assembler{ 64, 16 };

    const Float2 focusCursor{ 1100.0f, 620.0f };
    const std::optional<Float3> expectedTarget = camera.PickPlane(focusCursor, k_Viewport);
    ASSERT_TRUE(expectedTarget.has_value());

    assembler.StartFrame();
    assembler.Append(MakeCursorEvent(k_FrameStepNs, focusCursor.x, focusCursor.y));
    assembler.Append(MakeButtonEvent(k_FrameStepNs, input::InputEventKind::ButtonDown, input::DeviceKind::Mouse, input::ControlId::MouseLeft));
    adapter.Apply(assembler.FinishFrame(), camera, controller, k_Viewport);

    assembler.StartFrame();
    assembler.Append(MakeButtonEvent(2 * k_FrameStepNs, input::InputEventKind::ButtonUp, input::DeviceKind::Mouse, input::ControlId::MouseLeft));
    adapter.Apply(assembler.FinishFrame(), camera, controller, k_Viewport);

    assembler.StartFrame();
    assembler.Append(MakeCursorEvent(10 * k_FrameStepNs, focusCursor.x + 2.0f, focusCursor.y));
    assembler.Append(MakeButtonEvent(10 * k_FrameStepNs, input::InputEventKind::ButtonDown, input::DeviceKind::Mouse, input::ControlId::MouseLeft));
    adapter.Apply(assembler.FinishFrame(), camera, controller, k_Viewport);

    EXPECT_TRUE(controller.IsMoving());

    for (int32_t frame = 0; frame < 60; ++frame)
    {
        controller.Update(camera, 1.0f / 60.0f);
    }

    EXPECT_NEAR(camera.Current.Target.x, expectedTarget->x, 0.25f);
    EXPECT_NEAR(camera.Current.Target.z, expectedTarget->z, 0.25f);

    ArcballCamera keyCamera = MakeDefaultCamera();
    ArcballController keyController;
    ArcballInputAdapter keyAdapter;

    assembler.StartFrame();
    assembler.SetCapture(input::CaptureFlags::Keyboard);
    assembler.Append(MakeCursorEvent(20 * k_FrameStepNs, focusCursor.x, focusCursor.y));
    assembler.Append(MakeButtonEvent(20 * k_FrameStepNs, input::InputEventKind::ButtonDown, input::DeviceKind::Keyboard, input::ControlId::KeyF));
    keyAdapter.Apply(assembler.FinishFrame(), keyCamera, keyController, k_Viewport);
    EXPECT_FALSE(keyController.IsMoving());

    assembler.StartFrame();
    assembler.Append(MakeButtonEvent(21 * k_FrameStepNs, input::InputEventKind::ButtonUp, input::DeviceKind::Keyboard, input::ControlId::KeyF));
    keyAdapter.Apply(assembler.FinishFrame(), keyCamera, keyController, k_Viewport);

    assembler.StartFrame();
    assembler.SetCapture(input::CaptureFlags::Invalid);
    assembler.Append(MakeCursorEvent(22 * k_FrameStepNs, focusCursor.x, focusCursor.y));
    assembler.Append(MakeButtonEvent(22 * k_FrameStepNs, input::InputEventKind::ButtonDown, input::DeviceKind::Keyboard, input::ControlId::KeyF));
    keyAdapter.Apply(assembler.FinishFrame(), keyCamera, keyController, k_Viewport);
    EXPECT_TRUE(keyController.IsMoving());
}

TEST(ArcballInputAdapter, CapturedMouseClickDoesNotStartDrag)
{
    ArcballCamera camera = MakeDefaultCamera();
    ArcballController controller;
    controller.Settings.Cinematic = false;
    ArcballInputAdapter adapter;
    input::FrameAssembler assembler{ 64, 16 };
    const float startYaw = camera.Current.Yaw;

    assembler.StartFrame();
    assembler.SetCapture(input::CaptureFlags::Mouse);
    assembler.Append(MakeCursorEvent(k_FrameStepNs, 200.0f, 200.0f));
    assembler.Append(MakeButtonEvent(k_FrameStepNs, input::InputEventKind::ButtonDown, input::DeviceKind::Mouse, input::ControlId::MouseLeft));
    adapter.Apply(assembler.FinishFrame(), camera, controller, k_Viewport);

    assembler.StartFrame();
    assembler.SetCapture(input::CaptureFlags::Invalid);
    assembler.Append(MakeCursorEvent(2 * k_FrameStepNs, 400.0f, 200.0f));
    assembler.Append(MakeAxisDeltaEvent(2 * k_FrameStepNs, input::ControlId::MouseX, 200.0f));
    adapter.Apply(assembler.FinishFrame(), camera, controller, k_Viewport);

    EXPECT_NEAR(camera.Current.Yaw, startYaw, 1e-6f);
}

TEST(ArcballInputAdapter, SingleFingerDeadzoneAndOrbit)
{
    ArcballCamera camera = MakeDefaultCamera();
    ArcballController controller;
    controller.Settings.Cinematic = false;
    ArcballInputAdapter adapter;
    input::FrameAssembler assembler{ 64, 16 };
    const float startYaw = camera.Current.Yaw;

    assembler.StartFrame();
    assembler.Append(MakePointerEvent(k_FrameStepNs, input::InputEventKind::PointerDown, input::DeviceKind::Touch, 1, 500.0f, 500.0f));
    adapter.Apply(assembler.FinishFrame(), camera, controller, k_Viewport);

    assembler.StartFrame();
    assembler.Append(MakePointerEvent(2 * k_FrameStepNs, input::InputEventKind::PointerMove, input::DeviceKind::Touch, 1, 502.0f, 501.0f));
    adapter.Apply(assembler.FinishFrame(), camera, controller, k_Viewport);
    EXPECT_NEAR(camera.Current.Yaw, startYaw, 1e-6f);

    assembler.StartFrame();
    assembler.Append(MakePointerEvent(3 * k_FrameStepNs, input::InputEventKind::PointerMove, input::DeviceKind::Touch, 1, 542.0f, 501.0f));
    adapter.Apply(assembler.FinishFrame(), camera, controller, k_Viewport);
    EXPECT_NEAR(camera.Current.Yaw, startYaw - (40.0f * adapter.Config.TouchOrbitRadiansPerPixel), 1e-4f);
}

TEST(ArcballInputAdapter, DoubleTapFocuses)
{
    ArcballCamera camera = MakeDefaultCamera();
    ArcballController controller;
    ArcballInputAdapter adapter;
    input::FrameAssembler assembler{ 64, 16 };

    const Float2 tapPoint{ 1120.0f, 640.0f };
    const Float2 secondTapPoint{ tapPoint.x + 8.0f, tapPoint.y };
    const std::optional<Float3> expectedTarget = camera.PickPlane(secondTapPoint, k_Viewport);
    ASSERT_TRUE(expectedTarget.has_value());

    assembler.StartFrame();
    assembler.Append(MakePointerEvent(k_FrameStepNs, input::InputEventKind::PointerDown, input::DeviceKind::Touch, 1, tapPoint.x, tapPoint.y));
    adapter.Apply(assembler.FinishFrame(), camera, controller, k_Viewport);

    assembler.StartFrame();
    assembler.Append(MakePointerEvent(3 * k_FrameStepNs, input::InputEventKind::PointerUp, input::DeviceKind::Touch, 1, tapPoint.x, tapPoint.y));
    adapter.Apply(assembler.FinishFrame(), camera, controller, k_Viewport);
    EXPECT_FALSE(controller.IsMoving());

    assembler.StartFrame();
    assembler.Append(MakePointerEvent(8 * k_FrameStepNs, input::InputEventKind::PointerDown, input::DeviceKind::Touch, 2, secondTapPoint.x, secondTapPoint.y));
    adapter.Apply(assembler.FinishFrame(), camera, controller, k_Viewport);

    assembler.StartFrame();
    assembler.Append(MakePointerEvent(10 * k_FrameStepNs, input::InputEventKind::PointerUp, input::DeviceKind::Touch, 2, secondTapPoint.x, secondTapPoint.y));
    adapter.Apply(assembler.FinishFrame(), camera, controller, k_Viewport);

    EXPECT_TRUE(controller.IsMoving());

    for (int32_t frame = 0; frame < 60; ++frame)
    {
        controller.Update(camera, 1.0f / 60.0f);
    }

    EXPECT_NEAR(camera.Current.Target.x, expectedTarget->x, 0.25f);
    EXPECT_NEAR(camera.Current.Target.z, expectedTarget->z, 0.25f);
}

TEST(ArcballInputAdapter, TwoFingerPinchPanAndTwist)
{
    ArcballCamera camera = MakeDefaultCamera();
    ArcballController controller;
    controller.Settings.Cinematic = false;
    controller.Settings.SmoothSteps = false;
    ArcballInputAdapter adapter;
    input::FrameAssembler assembler{ 64, 16 };

    const float startDistance = camera.Current.Distance;
    const float startYaw = camera.Current.Yaw;

    assembler.StartFrame();
    assembler.Append(MakePointerEvent(k_FrameStepNs, input::InputEventKind::PointerDown, input::DeviceKind::Touch, 1, 900.0f, 540.0f));
    assembler.Append(MakePointerEvent(k_FrameStepNs, input::InputEventKind::PointerDown, input::DeviceKind::Touch, 2, 1020.0f, 540.0f));
    adapter.Apply(assembler.FinishFrame(), camera, controller, k_Viewport);

    // double spread to zoom in, keep centroid fixed
    assembler.StartFrame();
    assembler.Append(MakePointerEvent(2 * k_FrameStepNs, input::InputEventKind::PointerMove, input::DeviceKind::Touch, 1, 840.0f, 540.0f));
    assembler.Append(MakePointerEvent(2 * k_FrameStepNs, input::InputEventKind::PointerMove, input::DeviceKind::Touch, 2, 1080.0f, 540.0f));
    adapter.Apply(assembler.FinishFrame(), camera, controller, k_Viewport);

    EXPECT_LT(camera.Current.Distance, startDistance * 0.6f);

    // rotate 90 degrees counter-clockwise on screen (screen +Y is down)
    assembler.StartFrame();
    assembler.Append(MakePointerEvent(3 * k_FrameStepNs, input::InputEventKind::PointerMove, input::DeviceKind::Touch, 1, 960.0f, 660.0f));
    assembler.Append(MakePointerEvent(3 * k_FrameStepNs, input::InputEventKind::PointerMove, input::DeviceKind::Touch, 2, 960.0f, 420.0f));
    adapter.Apply(assembler.FinishFrame(), camera, controller, k_Viewport);

    EXPECT_NEAR(math::ModAngles(camera.Current.Yaw - startYaw), -0.5f * std::numbers::pi_v<float>, 1e-2f);
}

TEST(ArcballInputAdapter, TwoToOneTransitionAndCancelStopCleanly)
{
    ArcballCamera camera = MakeDefaultCamera();
    ArcballController controller;
    controller.Settings.Cinematic = false;
    controller.Settings.Inertia = true;
    ArcballInputAdapter adapter;
    input::FrameAssembler assembler{ 64, 16 };

    assembler.StartFrame();
    assembler.Append(MakePointerEvent(k_FrameStepNs, input::InputEventKind::PointerDown, input::DeviceKind::Touch, 1, 900.0f, 540.0f));
    assembler.Append(MakePointerEvent(k_FrameStepNs, input::InputEventKind::PointerDown, input::DeviceKind::Touch, 2, 1020.0f, 540.0f));
    adapter.Apply(assembler.FinishFrame(), camera, controller, k_Viewport);
    const float yawAfterStart = camera.Current.Yaw;

    // lift second finger: remaining finger must not jump
    assembler.StartFrame();
    assembler.Append(MakePointerEvent(2 * k_FrameStepNs, input::InputEventKind::PointerUp, input::DeviceKind::Touch, 2, 1020.0f, 540.0f));
    adapter.Apply(assembler.FinishFrame(), camera, controller, k_Viewport);
    EXPECT_NEAR(camera.Current.Yaw, yawAfterStart, 1e-6f);

    // remaining finger continues orbiting smoothly
    assembler.StartFrame();
    assembler.Append(MakePointerEvent(3 * k_FrameStepNs, input::InputEventKind::PointerMove, input::DeviceKind::Touch, 1, 950.0f, 540.0f));
    adapter.Apply(assembler.FinishFrame(), camera, controller, k_Viewport);
    controller.Update(camera, 1.0f / 60.0f);
    EXPECT_NEAR(camera.Current.Yaw, yawAfterStart - (50.0f * adapter.Config.TouchOrbitRadiansPerPixel), 1e-4f);

    // PointerCancel stops manipulation without inertia
    assembler.StartFrame();
    assembler.Append(MakePointerEvent(4 * k_FrameStepNs, input::InputEventKind::PointerCancel, input::DeviceKind::Touch, 1, 950.0f, 540.0f));
    adapter.Apply(assembler.FinishFrame(), camera, controller, k_Viewport);
    EXPECT_FALSE(controller.IsMoving());
}

TEST(ArcballInputAdapter, TouchCaptureIgnoresUiPointerUntilLift)
{
    ArcballCamera camera = MakeDefaultCamera();
    ArcballController controller;
    controller.Settings.Cinematic = false;
    ArcballInputAdapter adapter;
    input::FrameAssembler assembler{ 64, 16 };
    const float startYaw = camera.Current.Yaw;

    assembler.StartFrame();
    assembler.SetCapture(input::CaptureFlags::Touch);
    assembler.Append(MakePointerEvent(k_FrameStepNs, input::InputEventKind::PointerDown, input::DeviceKind::Touch, 7, 100.0f, 100.0f));
    adapter.Apply(assembler.FinishFrame(), camera, controller, k_Viewport);

    // drag off UI widget with capture cleared: pointer 7 must remain ignored
    assembler.StartFrame();
    assembler.SetCapture(input::CaptureFlags::Invalid);
    assembler.Append(MakePointerEvent(2 * k_FrameStepNs, input::InputEventKind::PointerMove, input::DeviceKind::Touch, 7, 400.0f, 100.0f));
    adapter.Apply(assembler.FinishFrame(), camera, controller, k_Viewport);
    EXPECT_NEAR(camera.Current.Yaw, startYaw, 1e-6f);

    assembler.StartFrame();
    assembler.Append(MakePointerEvent(3 * k_FrameStepNs, input::InputEventKind::PointerUp, input::DeviceKind::Touch, 7, 400.0f, 100.0f));
    adapter.Apply(assembler.FinishFrame(), camera, controller, k_Viewport);

    // a new pointer after lift is claimed normally
    assembler.StartFrame();
    assembler.Append(MakePointerEvent(4 * k_FrameStepNs, input::InputEventKind::PointerDown, input::DeviceKind::Touch, 8, 500.0f, 500.0f));
    adapter.Apply(assembler.FinishFrame(), camera, controller, k_Viewport);

    assembler.StartFrame();
    assembler.Append(MakePointerEvent(5 * k_FrameStepNs, input::InputEventKind::PointerMove, input::DeviceKind::Touch, 8, 550.0f, 500.0f));
    adapter.Apply(assembler.FinishFrame(), camera, controller, k_Viewport);
    EXPECT_NEAR(camera.Current.Yaw, startYaw - (50.0f * adapter.Config.TouchOrbitRadiansPerPixel), 1e-4f);
}
