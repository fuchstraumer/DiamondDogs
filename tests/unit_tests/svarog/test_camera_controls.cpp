#include "SvarogCamera.hpp"
#include "InputFrame.hpp"
#include "InputTypes.hpp"
#include "math/MathDouble.hpp"
#include <gtest/gtest.h>
#include <initializer_list>

// Scripted buttons, keys and mouse motion go through the real FrameAssembler into SvarogCamera
namespace
{
    constexpr CameraViewport k_Viewport{ .Width = 1600.0f, .Height = 900.0f };
    constexpr float k_Tolerance = 1.0e-3f;

    input::InputEvent Button(input::ControlId control, bool down) noexcept;
    input::InputEvent Motion(input::ControlId control, float amount) noexcept;
    float Length(const math::Float3& value) noexcept;

    class SvarogCameraControls : public ::testing::Test
    {
    protected:

        SvarogCameraControls();

        void step(std::initializer_list<input::InputEvent> events, float seconds = 1.0f / 60.0f, bool hovered = true);
        [[nodiscard]] math::Float3 eye() const noexcept;
        [[nodiscard]] math::Float3 target() const noexcept;
        [[nodiscard]] ArcballCamera::Basis basis() const noexcept;
        [[nodiscard]] float distance() const noexcept;

        input::FrameAssembler assembler{ 64, 16 };
        svarog::SvarogCamera camera;
    };

    TEST_F(SvarogCameraControls, StartPoseTargetsTheGround)
    {
        EXPECT_NEAR(target().y, 0.0f, k_Tolerance);
        EXPECT_GT(distance(), ArcballCamera::MinDistance);
        EXPECT_LT(distance(), 20.0f);
    }

    TEST_F(SvarogCameraControls, RightDragLooksFromTheSameEye)
    {
        const math::Float3 startEye = eye();
        const ArcballCamera::Basis start = basis();

        step({ Button(input::ControlId::MouseRight, true) });
        step({ Motion(input::ControlId::MouseX, 50.0f), Motion(input::ControlId::MouseY, 20.0f) });

        EXPECT_TRUE(camera.IsFlying());
        EXPECT_NEAR(Length(eye() - startEye), 0.0f, k_Tolerance);
        // mouse right looks right, and mouse down looks down
        EXPECT_GT((basis().Back * -1.0f).Dot(start.Right), 0.0f);
        EXPECT_GT(basis().Back.y, start.Back.y);

        step({ Button(input::ControlId::MouseRight, false) });
        EXPECT_FALSE(camera.IsDragging());
    }

    TEST_F(SvarogCameraControls, RightDragFliesWithWasdAndQe)
    {
        struct Case
        {
            input::ControlId Key;
            math::Float3 Direction;
        };

        step({ Button(input::ControlId::MouseRight, true) });

        const ArcballCamera::Basis view = basis();
        const math::Float3 up{ 0.0f, 1.0f, 0.0f };
        const Case cases[]
        {
            { input::ControlId::KeyW, view.Back * -1.0f },
            { input::ControlId::KeyS, view.Back },
            { input::ControlId::KeyA, view.Right * -1.0f },
            { input::ControlId::KeyD, view.Right },
            { input::ControlId::KeyE, up },
            { input::ControlId::KeyQ, up * -1.0f },
        };

        for (const Case& test_case : cases)
        {
            const math::Float3 before = eye();
            step({ Button(test_case.Key, true) }, 0.5f);
            step({ Button(test_case.Key, false) });
            const math::Float3 moved = eye() - before;

            EXPECT_GT(Length(moved), 1.0f);
            EXPECT_NEAR(moved.Dot(test_case.Direction), Length(moved), k_Tolerance);
        }
    }

    TEST_F(SvarogCameraControls, WheelWhileFlyingChangesTheSpeed)
    {
        step({ Button(input::ControlId::MouseRight, true) });

        const math::Float3 start = eye();
        step({ Button(input::ControlId::KeyW, true) }, 0.5f);
        const float normal = Length(eye() - start);

        step({ Button(input::ControlId::KeyW, false), Motion(input::ControlId::WheelY, 3.0f) });
        const math::Float3 second = eye();
        step({ Button(input::ControlId::KeyW, true) }, 0.5f);

        EXPECT_GT(Length(eye() - second), normal * 1.5f);
    }

    TEST_F(SvarogCameraControls, KeysDoNotFlyWithoutTheRightButton)
    {
        const math::Float3 start = eye();
        step({ Button(input::ControlId::KeyW, true) }, 0.5f);

        EXPECT_NEAR(Length(eye() - start), 0.0f, k_Tolerance);
    }

    TEST_F(SvarogCameraControls, AltLeftDragOrbitsTheTarget)
    {
        const math::Float3 startTarget = target();
        const math::Float3 startEye = eye();
        const float startDistance = distance();

        step({ Button(input::ControlId::AltLeft, true), Button(input::ControlId::MouseLeft, true) });
        step({ Motion(input::ControlId::MouseX, 80.0f) });

        EXPECT_FALSE(camera.IsFlying());
        EXPECT_NEAR(Length(target() - startTarget), 0.0f, k_Tolerance);
        EXPECT_NEAR(distance(), startDistance, k_Tolerance);
        EXPECT_GT(Length(eye() - startEye), 1.0f);
    }

    TEST_F(SvarogCameraControls, LeftDragWithoutAltDoesNotMoveTheCamera)
    {
        const math::Float3 startEye = eye();

        step({ Button(input::ControlId::MouseLeft, true) });
        step({ Motion(input::ControlId::MouseX, 80.0f) });

        EXPECT_NEAR(Length(eye() - startEye), 0.0f, k_Tolerance);
    }

    TEST_F(SvarogCameraControls, AltRightDragDolliesTowardTheTarget)
    {
        const math::Float3 startTarget = target();
        const float startDistance = distance();

        step({ Button(input::ControlId::AltRight, true), Button(input::ControlId::MouseRight, true) });
        step({ Motion(input::ControlId::MouseX, 60.0f) });

        EXPECT_FALSE(camera.IsFlying());
        EXPECT_LT(distance(), startDistance);
        EXPECT_NEAR(Length(target() - startTarget), 0.0f, k_Tolerance);

        step({ Motion(input::ControlId::MouseX, -120.0f) });
        EXPECT_GT(distance(), startDistance);
    }

    TEST_F(SvarogCameraControls, MiddleDragPansInTheViewPlane)
    {
        const math::Float3 startTarget = target();
        const ArcballCamera::Basis view = basis();

        step({ Button(input::ControlId::MouseMiddle, true) });
        step({ Motion(input::ControlId::MouseX, 100.0f), Motion(input::ControlId::MouseY, 40.0f) });

        const math::Float3 moved = target() - startTarget;
        // the world follows the mouse: the camera goes left for a drag to the right, and up for a drag down
        EXPECT_LT(moved.Dot(view.Right), 0.0f);
        EXPECT_GT(moved.Dot(view.Up), 0.0f);
        EXPECT_NEAR(moved.Dot(view.Back), 0.0f, k_Tolerance);
    }

    TEST_F(SvarogCameraControls, WheelZoomsInAndBackOut)
    {
        const float startDistance = distance();

        step({ Motion(input::ControlId::WheelY, 3.0f) });
        EXPECT_LT(distance(), startDistance);

        step({ Motion(input::ControlId::WheelY, -3.0f) });
        EXPECT_NEAR(distance(), startDistance, k_Tolerance);
    }

    TEST_F(SvarogCameraControls, ADragThatStartsOverAPanelIsIgnored)
    {
        const math::Float3 startEye = eye();

        step({ Button(input::ControlId::MouseRight, true) }, 1.0f / 60.0f, false);
        step({ Motion(input::ControlId::MouseX, 80.0f), Motion(input::ControlId::WheelY, 2.0f) }, 1.0f / 60.0f, false);

        EXPECT_FALSE(camera.IsDragging());
        EXPECT_NEAR(Length(eye() - startEye), 0.0f, k_Tolerance);
    }

    SvarogCameraControls::SvarogCameraControls() = default;

    void SvarogCameraControls::step(std::initializer_list<input::InputEvent> events, float seconds, bool hovered)
    {
        assembler.StartFrame();

        for (const input::InputEvent& event : events)
        {
            assembler.Append(event);
        }

        camera.Update(assembler.FinishFrame(), k_Viewport, seconds, hovered);
    }

    math::Float3 SvarogCameraControls::eye() const noexcept
    {
        return camera.Rig().Position();
    }

    math::Float3 SvarogCameraControls::target() const noexcept
    {
        return camera.Rig().Current.Target;
    }

    ArcballCamera::Basis SvarogCameraControls::basis() const noexcept
    {
        return camera.Rig().ComputeBasis();
    }

    float SvarogCameraControls::distance() const noexcept
    {
        return camera.Rig().Current.Distance;
    }

    input::InputEvent Button(input::ControlId control, bool down) noexcept
    {
        input::InputEvent event{};
        event.Control = control;
        event.Kind = down ? input::InputEventKind::ButtonDown : input::InputEventKind::ButtonUp;
        return event;
    }

    input::InputEvent Motion(input::ControlId control, float amount) noexcept
    {
        input::InputEvent event{};
        event.Control = control;
        event.Kind = input::InputEventKind::AxisDelta;
        event.X = amount;
        return event;
    }

    float Length(const math::Float3& value) noexcept
    {
        return value.Length();
    }
}
