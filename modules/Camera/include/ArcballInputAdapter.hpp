#pragma once
#ifndef DIAMOND_DOGS_OCEAN_ARCBALL_INPUT_ADAPTER_HPP
#define DIAMOND_DOGS_OCEAN_ARCBALL_INPUT_ADAPTER_HPP
#include "ArcballCamera.hpp"
#include "ArcballController.hpp"
#include "InputFrame.hpp"
#include "math/MathStorage.hpp"
#include <array>
#include <cstdint>

struct ArcballInputConfig
{
    float OrbitRadiansPerPixel{ 0.005f };
    float TouchOrbitRadiansPerPixel{ 0.006f };
    float WheelZoomPerNotch{ 0.15f };
    float FocusTransitionSeconds{ 0.35f };
    float TouchDragDeadzonePixels{ 4.0f };
    float DoubleClickMaxDistancePixels{ 16.0f };
    float DoubleTapMaxDistancePixels{ 36.0f };
    int64_t DoubleClickMaxIntervalNs{ 350000000 };
    int64_t TapMaxDurationNs{ 250000000 };
};

/** @brief Translates InputFrame events and pointer state into ArcballController calls. */
class ArcballInputAdapter
{
public:
    ArcballInputConfig Config{};

    /** @brief Applies one frame of touch, mouse, and keyboard input to the camera controller. */
    void Apply(const input::InputFrame& frame,
               ArcballCamera& camera,
               ArcballController& controller,
               const CameraViewport& viewport) noexcept;

    /** @brief Clears tracked pointer, drag, and double-click state. */
    void Reset() noexcept;

private:
    struct OwnedPointer
    {
        int32_t Id{ -1 };
        bool ExceededDeadzone{ false };
    };

    struct TapRecord
    {
        int64_t TimestampNs{ 0 };
        float X{ 0.0f };
        float Y{ 0.0f };
        bool Valid{ false };
    };

    [[nodiscard]] int32_t findOwnedIndex(int32_t pointer_id) const noexcept;
    void removeOwnedAt(int32_t index) noexcept;
    void claimNewPointers(const input::InputFrame& frame) noexcept;
    [[nodiscard]] bool pruneEndedPointers(const input::InputFrame& frame,
                                          int32_t previous_owned_count,
                                          ArcballCamera& camera,
                                          ArcballController& controller,
                                          const CameraViewport& viewport) noexcept;
    void applySingleFingerTouch(std::span<const input::PointerState> pointers,
                                ArcballCamera& camera,
                                ArcballController& controller) noexcept;
    void applyTwoFingerTouch(std::span<const input::PointerState> pointers,
                             ArcballCamera& camera,
                             ArcballController& controller,
                             const CameraViewport& viewport) noexcept;
    [[nodiscard]] bool applyTouch(const input::InputFrame& frame,
                                  ArcballCamera& camera,
                                  ArcballController& controller,
                                  const CameraViewport& viewport) noexcept;
    void applyMouseDrag(const input::InputFrame& frame,
                        ArcballCamera& camera,
                        ArcballController& controller,
                        const CameraViewport& viewport,
                        const math::Float2& cursor,
                        bool mouse_captured) noexcept;
    void handleMouseDoubleClick(const input::InputFrame& frame,
                                ArcballCamera& camera,
                                ArcballController& controller,
                                const CameraViewport& viewport,
                                const math::Float2& cursor) noexcept;
    void applyMouseAndKeyboard(const input::InputFrame& frame,
                               ArcballCamera& camera,
                               ArcballController& controller,
                               const CameraViewport& viewport) noexcept;
    void handleTapRelease(const input::InputFrame& frame,
                          const input::PointerState& pointer,
                          ArcballCamera& camera,
                          ArcballController& controller,
                          const CameraViewport& viewport) noexcept;

    std::array<OwnedPointer, input::k_MaxPointers> ownedPointers{};
    int32_t ownedCount{ 0 };
    bool touchManipulating{ false };
    bool gesture2Active{ false };
    bool wasMultiTouch{ false };
    math::Float2 prevCentroid{ 0.0f, 0.0f };
    float prevSpread{ 0.0f };
    float prevAngle{ 0.0f };

    bool mouseDragging{ false };
    TapRecord lastTap{};
    TapRecord lastClick{};
};

#endif // !DIAMOND_DOGS_OCEAN_ARCBALL_INPUT_ADAPTER_HPP
