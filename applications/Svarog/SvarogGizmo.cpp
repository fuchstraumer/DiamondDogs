#include "SvarogGizmo.hpp"
#include "ArcballCamera.hpp"
#include "imgui.h"
#include "math/Math.hpp"
#include "math/MathDouble.hpp"
#include "math/MathStorage.hpp"
#include "world/WorldTypes.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <optional>

namespace svarog
{
namespace
{
    constexpr float k_AxisLengthScale = 0.16f;
    constexpr float k_MinAxisLength = 0.6f;
    constexpr float k_PickThresholdPixels = 10.0f;
    constexpr float k_ArrowHeadPixels = 11.0f;
    constexpr float k_ArrowHalfWidthPixels = 5.0f;
    constexpr int32_t k_RingSegments = 48;
    constexpr float k_Epsilon = 1.0e-6f;
    constexpr std::array<GizmoAxis, 3> k_Axes{ GizmoAxis::X, GizmoAxis::Y, GizmoAxis::Z };

    [[nodiscard]] math::Float3 AxisVector(GizmoAxis axis) noexcept;
    [[nodiscard]] ImU32 AxisColor(GizmoAxis axis, bool highlighted) noexcept;
    [[nodiscard]] const std::array<math::Float2, k_RingSegments + 1>& RingCosSin() noexcept;
    [[nodiscard]] math::Float3 RingPoint(GizmoAxis axis, int32_t segment) noexcept;
    [[nodiscard]] std::optional<ImVec2> Project(const GizmoView& view, const math::Float3& world) noexcept;
    [[nodiscard]] float DistanceToSegment(ImVec2 point, ImVec2 start, ImVec2 end) noexcept;
    [[nodiscard]] std::optional<float> AxisParameter(const ArcballCamera::Ray& ray,
                                                     const math::Float3& origin,
                                                     const math::Float3& axis) noexcept;
    [[nodiscard]] std::optional<float> AngleAround(const ArcballCamera::Ray& ray,
                                                   const math::Float3& origin,
                                                   GizmoAxis axis) noexcept;
} // namespace

void SvarogGizmo::SetMode(GizmoMode new_mode) noexcept
{
    if (activeAxis == GizmoAxis::None)
    {
        mode = new_mode;
        hoveredAxis = GizmoAxis::None;
    }
}

GizmoMode SvarogGizmo::Mode() const noexcept
{
    return mode;
}

GizmoResult SvarogGizmo::UpdateAndDraw(ImDrawList* draw_list,
                                       const GizmoView& view,
                                       const GizmoInput& gizmo_input,
                                       const GizmoTransform& item)
{
    GizmoResult result{};

    if (mode == GizmoMode::Select)
    {
        return result;
    }

    const bool dragging = activeAxis != GizmoAxis::None;
    const math::Float3 origin = (dragging ? current : item).Position.ToFloat3();
    math::Float3 fromEye = origin - view.Camera.Position();
    const float length = std::max(k_MinAxisLength, fromEye.Length() * k_AxisLengthScale);

    if (!dragging)
    {
        hoveredAxis = gizmo_input.ViewportHovered ? pickAxis(view, origin, length, gizmo_input.Cursor)
                                                  : GizmoAxis::None;

        if (gizmo_input.LeftPressed && hoveredAxis != GizmoAxis::None)
        {
            beginDrag(view, gizmo_input.Cursor, item);
        }
    }
    else if (gizmo_input.CancelPressed)
    {
        activeAxis = GizmoAxis::None;
        result.Event = GizmoEvent::Cancel;
    }
    else if (gizmo_input.LeftDown)
    {
        updateDrag(view, gizmo_input.Cursor);
        result.Event = GizmoEvent::Preview;
        result.Transform = current;
    }
    else
    {
        activeAxis = GizmoAxis::None;
        result.Event = GizmoEvent::Commit;
        result.Transform = current;
    }

    const bool stillDragging = activeAxis != GizmoAxis::None;
    draw(draw_list, view, stillDragging ? current.Position.ToFloat3() : origin, length);
    result.Engaged = stillDragging || hoveredAxis != GizmoAxis::None;
    return result;
}

GizmoAxis SvarogGizmo::pickAxis(const GizmoView& view,
                                const math::Float3& origin,
                                float length,
                                const math::Float2& cursor) const noexcept
{
    const ImVec2 pointer{ view.ScreenOrigin.x + cursor.x, view.ScreenOrigin.y + cursor.y };
    GizmoAxis closest = GizmoAxis::None;
    float closestDistance = k_PickThresholdPixels;

    for (const GizmoAxis axis : k_Axes)
    {
        if (mode == GizmoMode::Translate)
        {
            const std::optional<ImVec2> screenStart = Project(view, origin);
            const std::optional<ImVec2> screenEnd = Project(view, origin + AxisVector(axis) * length);

            if (screenStart.has_value() && screenEnd.has_value())
            {
                const float distance = DistanceToSegment(pointer, *screenStart, *screenEnd);

                if (distance < closestDistance)
                {
                    closestDistance = distance;
                    closest = axis;
                }
            }

            continue;
        }

        std::optional<ImVec2> previous = Project(view, origin + RingPoint(axis, 0) * length);

        for (int32_t segment = 1; segment <= k_RingSegments; ++segment)
        {
            const std::optional<ImVec2> next = Project(view, origin + RingPoint(axis, segment) * length);

            if (previous.has_value() && next.has_value())
            {
                const float distance = DistanceToSegment(pointer, *previous, *next);

                if (distance < closestDistance)
                {
                    closestDistance = distance;
                    closest = axis;
                }
            }

            previous = next;
        }
    }

    return closest;
}

void SvarogGizmo::beginDrag(const GizmoView& view,
                            const math::Float2& cursor,
                            const GizmoTransform& item) noexcept
{
    const ArcballCamera::Ray ray = view.Camera.CursorRay(cursor, view.Viewport);
    const math::Float3 origin = item.Position.ToFloat3();
    const std::optional<float> value = mode == GizmoMode::Translate
                                           ? AxisParameter(ray, origin, AxisVector(hoveredAxis))
                                           : AngleAround(ray, origin, hoveredAxis);

    if (!value.has_value())
    {
        return;
    }

    activeAxis = hoveredAxis;
    dragStartValue = *value;
    dragStart = item;
    current = item;
}

void SvarogGizmo::updateDrag(const GizmoView& view, const math::Float2& cursor) noexcept
{
    const ArcballCamera::Ray ray = view.Camera.CursorRay(cursor, view.Viewport);
    const math::Float3 origin = dragStart.Position.ToFloat3();
    const math::Float3 axis = AxisVector(activeAxis);

    if (mode == GizmoMode::Translate)
    {
        const std::optional<float> value = AxisParameter(ray, origin, axis);

        if (value.has_value())
        {
            const math::Float3 offset = axis * (*value - dragStartValue);
            current.Position = dragStart.Position + math::Double3{ offset.x, offset.y, offset.z };
        }

        return;
    }

    const std::optional<float> angle = AngleAround(ray, origin, activeAxis);

    if (angle.has_value())
    {
        using math::Quaternion;
        const Quaternion start
        {
            dragStart.Rotation[0], dragStart.Rotation[1], dragStart.Rotation[2], dragStart.Rotation[3],
        };
        const Quaternion turn = Quaternion::RotationNormal(math::ToVector(axis), *angle - dragStartValue);
        // Multiply applies its left side first
        const math::Vector rotated = start.Multiply(turn);
        std::array<float, 4> stored{};
        rotated.Store(stored.data());
        current.Rotation = world::CanonicalizeQuaternion(stored);
    }
}

void SvarogGizmo::draw(ImDrawList* draw_list,
                       const GizmoView& view,
                       const math::Float3& origin,
                       float length) const
{
    const GizmoAxis highlighted = activeAxis != GizmoAxis::None ? activeAxis : hoveredAxis;

    for (const GizmoAxis axis : k_Axes)
    {
        const ImU32 color = AxisColor(axis, axis == highlighted);
        const float thickness = axis == highlighted ? 4.0f : 2.4f;

        if (mode == GizmoMode::Rotate)
        {
            std::optional<ImVec2> previous = Project(view, origin + RingPoint(axis, 0) * length);

            for (int32_t segment = 1; segment <= k_RingSegments; ++segment)
            {
                const std::optional<ImVec2> next = Project(view, origin + RingPoint(axis, segment) * length);

                if (previous.has_value() && next.has_value())
                {
                    draw_list->AddLine(*previous, *next, color, thickness);
                }

                previous = next;
            }

            continue;
        }

        const std::optional<ImVec2> start = Project(view, origin);
        const std::optional<ImVec2> end = Project(view, origin + AxisVector(axis) * length);

        if (!start.has_value() || !end.has_value())
        {
            continue;
        }

        draw_list->AddLine(*start, *end, color, thickness);
        const float deltaX = end->x - start->x;
        const float deltaY = end->y - start->y;
        const float screenLength = std::hypot(deltaX, deltaY);

        if (screenLength <= 1.0f)
        {
            continue;
        }

        const float alongX = deltaX / screenLength;
        const float alongY = deltaY / screenLength;
        const ImVec2 base{ end->x - alongX * k_ArrowHeadPixels, end->y - alongY * k_ArrowHeadPixels };
        const ImVec2 left{ base.x - alongY * k_ArrowHalfWidthPixels, base.y + alongX * k_ArrowHalfWidthPixels };
        const ImVec2 right{ base.x + alongY * k_ArrowHalfWidthPixels, base.y - alongX * k_ArrowHalfWidthPixels };
        draw_list->AddTriangleFilled(*end, left, right, color);
    }
}

namespace
{
    math::Float3 AxisVector(GizmoAxis axis) noexcept
    {
        switch (axis)
        {
        case GizmoAxis::X:
            return math::Float3{ 1.0f, 0.0f, 0.0f };
        case GizmoAxis::Y:
            return math::Float3{ 0.0f, 1.0f, 0.0f };
        case GizmoAxis::Z:
            return math::Float3{ 0.0f, 0.0f, 1.0f };
        default:
            return math::Float3{ 0.0f, 0.0f, 0.0f };
        }
    }

    ImU32 AxisColor(GizmoAxis axis, bool highlighted) noexcept
    {
        if (highlighted)
        {
            return IM_COL32(255, 224, 96, 255);
        }

        switch (axis)
        {
        case GizmoAxis::X:
            return IM_COL32(232, 74, 74, 255);
        case GizmoAxis::Y:
            return IM_COL32(92, 212, 110, 255);
        default:
            return IM_COL32(84, 146, 240, 255);
        }
    }

    const std::array<math::Float2, k_RingSegments + 1>& RingCosSin() noexcept
    {
        static const std::array<math::Float2, k_RingSegments + 1> k_Table = []()
        {
            std::array<math::Float2, k_RingSegments + 1> table{};

            for (int32_t segment = 0; segment <= k_RingSegments; ++segment)
            {
                const float angle = 2.0f * std::numbers::pi_v<float> * static_cast<float>(segment) /
                                    static_cast<float>(k_RingSegments);
                table[static_cast<size_t>(segment)] = math::Float2{ std::cos(angle), std::sin(angle) };
            }

            return table;
        }();
        return k_Table;
    }

    // counter-clockwise around the axis, so an angle and a right-handed rotation agree
    math::Float3 RingPoint(GizmoAxis axis, int32_t segment) noexcept
    {
        const int32_t wrapped = segment % k_RingSegments;
        const math::Float2 cs = RingCosSin()[static_cast<size_t>(wrapped)];

        switch (axis)
        {
        case GizmoAxis::X:
            return math::Float3{ 0.0f, cs.x, cs.y };
        case GizmoAxis::Y:
            return math::Float3{ cs.y, 0.0f, cs.x };
        default:
            return math::Float3{ cs.x, cs.y, 0.0f };
        }
    }

    std::optional<ImVec2> Project(const GizmoView& view, const math::Float3& world) noexcept
    {
        const std::optional<math::Float2> pixel = view.Camera.ProjectToScreen(world, view.Viewport);

        if (!pixel.has_value())
        {
            return std::nullopt;
        }

        return ImVec2{ view.ScreenOrigin.x + pixel->x, view.ScreenOrigin.y + pixel->y };
    }

    float DistanceToSegment(ImVec2 point, ImVec2 start, ImVec2 end) noexcept
    {
        const math::Float2 segment{ end.x - start.x, end.y - start.y };
        const math::Float2 toPoint{ point.x - start.x, point.y - start.y };
        const float lengthSquared = segment.Dot(segment);
        const float t = lengthSquared > k_Epsilon
                            ? std::clamp(toPoint.Dot(segment) / lengthSquared, 0.0f, 1.0f)
                            : 0.0f;
        return std::hypot(toPoint.x - segment.x * t, toPoint.y - segment.y * t);
    }

    // the parameter on the axis line that is closest to the ray
    std::optional<float> AxisParameter(const ArcballCamera::Ray& ray,
                                       const math::Float3& origin,
                                       const math::Float3& axis) noexcept
    {
        const math::Float3 offset = origin - ray.Origin;
        const float axisDotRay = axis.Dot(ray.Direction);
        const float denominator = 1.0f - axisDotRay * axisDotRay;

        if (denominator <= k_Epsilon)
        {
            return std::nullopt;
        }

        return (axisDotRay * ray.Direction.Dot(offset) - axis.Dot(offset)) / denominator;
    }

    std::optional<float> AngleAround(const ArcballCamera::Ray& ray,
                                     const math::Float3& origin,
                                     GizmoAxis axis) noexcept
    {
        const math::Float3 normal = AxisVector(axis);
        const float facing = ray.Direction.Dot(normal);

        if (std::abs(facing) <= k_Epsilon)
        {
            return std::nullopt;
        }

        const math::Float3 offset = origin - ray.Origin;
        const float distance = offset.Dot(normal) / facing;

        if (distance < 0.0f)
        {
            return std::nullopt;
        }

        const math::Float3 hit = ray.Origin + ray.Direction * distance;
        const math::Float3 inPlane = hit - origin;
        // the ring's zero and quarter-turn points are the plane's two axes
        const math::Float3 first = RingPoint(axis, 0);
        const math::Float3 second = RingPoint(axis, k_RingSegments / 4);
        return std::atan2(inPlane.Dot(second), inPlane.Dot(first));
    }
} // namespace
} // namespace svarog
