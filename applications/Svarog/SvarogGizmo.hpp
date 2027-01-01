#pragma once
#ifndef DIAMOND_DOGS_SVAROG_SVAROG_GIZMO_HPP
#define DIAMOND_DOGS_SVAROG_SVAROG_GIZMO_HPP
#include "ArcballCamera.hpp"
#include "math/MathDouble.hpp"
#include "math/MathStorage.hpp"
#include <array>
#include <cstdint>

struct ImDrawList;

namespace svarog
{
enum class GizmoMode : uint8_t
{
    Invalid = 0,
    Select = 1,
    Translate = 2,
    Rotate = 3,
};

enum class GizmoAxis : uint8_t
{
    Invalid = 0,
    None = 1,
    X = 2,
    Y = 3,
    Z = 4,
};

enum class GizmoEvent : uint8_t
{
    Invalid = 0,
    None = 1,
    Preview = 2,
    Commit = 3,
    Cancel = 4,
};

struct GizmoTransform
{
    math::Double3 Position{ 0.0, 0.0, 0.0 };
    std::array<float, 4> Rotation{ 0.0f, 0.0f, 0.0f, 1.0f };
};

struct GizmoInput
{
    // pixels from the viewport's top-left corner
    math::Float2 Cursor;
    bool LeftDown{ false };
    bool LeftPressed{ false };
    bool CancelPressed{ false };
    bool ViewportHovered{ false };
};

/** @brief Where the gizmo draws: the camera, the viewport size and its position on screen. */
struct GizmoView
{
    const ArcballCamera& Camera;
    CameraViewport Viewport;
    math::Float2 ScreenOrigin;
};

struct GizmoResult
{
    GizmoEvent Event{ GizmoEvent::None };
    GizmoTransform Transform;
    // the gizmo has the pointer, so a click must not pick
    bool Engaged{ false };
};

/** @brief Translate and rotate handles for one transform, drawn as an ImGui overlay. */
class SvarogGizmo
{
public:
    void SetMode(GizmoMode new_mode) noexcept;
    [[nodiscard]] GizmoMode Mode() const noexcept;
    /** @brief Draws the handles for item, and processes hover and drag. */
    [[nodiscard]] GizmoResult UpdateAndDraw(ImDrawList* draw_list,
                                            const GizmoView& view,
                                            const GizmoInput& gizmo_input,
                                            const GizmoTransform& item);

private:
    [[nodiscard]] GizmoAxis pickAxis(const GizmoView& view,
                                     const math::Float3& origin,
                                     float length,
                                     const math::Float2& cursor) const noexcept;
    void beginDrag(const GizmoView& view, const math::Float2& cursor, const GizmoTransform& item) noexcept;
    void updateDrag(const GizmoView& view, const math::Float2& cursor) noexcept;
    void draw(ImDrawList* draw_list, const GizmoView& view, const math::Float3& origin, float length) const;

    GizmoMode mode{ GizmoMode::Translate };
    GizmoAxis hoveredAxis{ GizmoAxis::None };
    GizmoAxis activeAxis{ GizmoAxis::None };
    GizmoTransform dragStart;
    GizmoTransform current;
    // along the axis when translating, around it in radians when rotating
    float dragStartValue{ 0.0f };
};
} // namespace svarog

#endif // !DIAMOND_DOGS_SVAROG_SVAROG_GIZMO_HPP
