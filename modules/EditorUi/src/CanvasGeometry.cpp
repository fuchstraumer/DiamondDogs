#include "CanvasGeometry.hpp"
#include <algorithm>
#include <cmath>
#include <ranges>

namespace dd::ui
{
    namespace
    {
        // The space of a picture stays the same for each aspect up to this, so a node never becomes a tower.
        constexpr float k_MaxPictureHeight = k_CanvasNodeWidth * 1.5f;

        [[nodiscard]] bool Contains(const Rect& rect, CanvasPoint point) noexcept;
        [[nodiscard]] float PinRowsTop(const CanvasNode& node) noexcept;
    }

    CanvasPoint CanvasView::ToScreen(CanvasPoint point, CanvasPoint area_min, float scale) const noexcept
    {
        const float pixels = Zoom * scale;

        return CanvasPoint{ area_min.X + (point.X - Origin.X) * pixels, area_min.Y + (point.Y - Origin.Y) * pixels };
    }

    CanvasPoint CanvasView::ToCanvas(CanvasPoint pixel, CanvasPoint area_min, float scale) const noexcept
    {
        const float pixels = Zoom * scale;

        return CanvasPoint{ Origin.X + (pixel.X - area_min.X) / pixels, Origin.Y + (pixel.Y - area_min.Y) / pixels };
    }

    Rect CanvasView::ToScreen(const Rect& rect, CanvasPoint area_min, float scale) const noexcept
    {
        const CanvasPoint topLeft = ToScreen(CanvasPoint{ rect.MinX, rect.MinY }, area_min, scale);
        const CanvasPoint bottomRight = ToScreen(CanvasPoint{ rect.MaxX, rect.MaxY }, area_min, scale);

        return Rect{ topLeft.X, topLeft.Y, bottomRight.X, bottomRight.Y };
    }

    void CanvasView::ZoomAt(CanvasPoint pixel, float factor, CanvasPoint area_min, float scale) noexcept
    {
        const CanvasPoint before = ToCanvas(pixel, area_min, scale);
        Zoom = std::clamp(Zoom * factor, k_MinZoom, k_MaxZoom);
        const CanvasPoint after = ToCanvas(pixel, area_min, scale);
        Origin.X += before.X - after.X;
        Origin.Y += before.Y - after.Y;
    }

    void CanvasView::Fit(const Rect& content, float area_width, float area_height, float margin, float scale) noexcept
    {
        const float width = std::max(area_width / scale, 1.0f);
        const float height = std::max(area_height / scale, 1.0f);
        const float contentWidth = std::max(content.Width() + 2.0f * margin, 1.0f);
        const float contentHeight = std::max(content.Height() + 2.0f * margin, 1.0f);

        Zoom = std::clamp(std::min(width / contentWidth, height / contentHeight), k_MinZoom, 1.0f);
        Origin.X = (content.MinX + content.MaxX - width / Zoom) * 0.5f;
        Origin.Y = (content.MinY + content.MaxY - height / Zoom) * 0.5f;
    }

    Rect NodeBounds(const CanvasNode& node) noexcept
    {
        const size_t rows = std::max(node.Inputs.size(), node.Outputs.size());
        const float bottom = PinRowsTop(node) + static_cast<float>(rows) * k_CanvasPinRowHeight + k_CanvasNodePadding * 0.5f;

        return Rect{ node.Position.X, node.Position.Y, node.Position.X + k_CanvasNodeWidth, bottom };
    }

    Rect PictureBounds(const CanvasNode& node) noexcept
    {
        if (!node.Picture.has_value())
        {
            return Rect{};
        }

        const float width = k_CanvasNodeWidth - 2.0f * k_CanvasNodePadding;
        const float height = std::min(width / std::max(node.Picture->Aspect, 0.01f), k_MaxPictureHeight);
        const float left = node.Position.X + k_CanvasNodePadding;
        const float top = node.Position.Y + k_CanvasTitleHeight;

        return Rect{ left, top, left + width, top + height };
    }

    Rect MessageBounds(const CanvasNode& node) noexcept
    {
        const bool hasProblem = node.State == CanvasNodeState::Incomplete || node.State == CanvasNodeState::Failed;

        if (!hasProblem || node.Message.empty())
        {
            return Rect{};
        }

        if (node.Picture.has_value())
        {
            return PictureBounds(node).Inset(k_CanvasNodePadding, k_CanvasNodePadding);
        }

        const float top = node.Position.Y + k_CanvasTitleHeight;

        return Rect{ node.Position.X + k_CanvasNodePadding, top, node.Position.X + k_CanvasNodeWidth - k_CanvasNodePadding,
                     top + k_CanvasMessageHeight };
    }

    CanvasPoint PinPosition(const CanvasNode& node, PinSide side, int32_t index) noexcept
    {
        const float x = side == PinSide::Output ? node.Position.X + k_CanvasNodeWidth : node.Position.X;

        return CanvasPoint{ x, PinRowsTop(node) + (static_cast<float>(index) + 0.5f) * k_CanvasPinRowHeight };
    }

    std::optional<Rect> BoundsOf(std::span<const CanvasNode> nodes, std::span<const uint64_t> only) noexcept
    {
        std::optional<Rect> bounds;

        for (const CanvasNode& node : nodes)
        {
            if (!only.empty() && !std::ranges::contains(only, node.Id))
            {
                continue;
            }

            const Rect own = NodeBounds(node);

            if (!bounds.has_value())
            {
                bounds = own;
                continue;
            }

            bounds->MinX = std::min(bounds->MinX, own.MinX);
            bounds->MinY = std::min(bounds->MinY, own.MinY);
            bounds->MaxX = std::max(bounds->MaxX, own.MaxX);
            bounds->MaxY = std::max(bounds->MaxY, own.MaxY);
        }

        return bounds;
    }

    const CanvasNode* FindNode(std::span<const CanvasNode> nodes, uint64_t id) noexcept
    {
        const auto found = std::ranges::find(nodes, id, &CanvasNode::Id);

        return found != nodes.end() ? &*found : nullptr;
    }

    const CanvasNode* NodeAt(std::span<const CanvasNode> nodes, CanvasPoint point) noexcept
    {
        for (const CanvasNode& node : std::views::reverse(nodes))
        {
            if (Contains(NodeBounds(node), point))
            {
                return &node;
            }
        }

        return nullptr;
    }

    std::optional<PinRef> PinAt(std::span<const CanvasNode> nodes, CanvasPoint point, float reach) noexcept
    {
        std::optional<PinRef> nearest;
        float nearestSquared = reach * reach;

        // From the top down: a node hides the pins below it.
        for (const CanvasNode& node : std::views::reverse(nodes))
        {
            const auto visit = [&](PinSide side, size_t count)
            {
                for (int32_t index = 0; index < static_cast<int32_t>(count); ++index)
                {
                    const CanvasPoint pin = PinPosition(node, side, index);
                    const float deltaX = pin.X - point.X;
                    const float deltaY = pin.Y - point.Y;
                    const float squared = deltaX * deltaX + deltaY * deltaY;

                    if (squared <= nearestSquared)
                    {
                        nearestSquared = squared;
                        nearest = PinRef{ .Node = node.Id, .Side = side, .Index = index };
                    }
                }
            };

            visit(PinSide::Input, node.Inputs.size());
            visit(PinSide::Output, node.Outputs.size());

            if (Contains(NodeBounds(node), point))
            {
                break;
            }
        }

        return nearest;
    }

    std::array<CanvasPoint, 4> WireCurve(CanvasPoint from, CanvasPoint to) noexcept
    {
        constexpr float k_MinReach = 24.0f;
        constexpr float k_MaxReach = 160.0f;

        // A wire that goes back to the left needs a longer reach, or it folds onto itself.
        const float distance = std::hypot(to.X - from.X, to.Y - from.Y);
        const float reach = std::clamp(distance * 0.45f, k_MinReach, k_MaxReach);

        return { from, CanvasPoint{ from.X + reach, from.Y }, CanvasPoint{ to.X - reach, to.Y }, to };
    }

    namespace
    {
        bool Contains(const Rect& rect, CanvasPoint point) noexcept
        {
            return point.X >= rect.MinX && point.X < rect.MaxX && point.Y >= rect.MinY && point.Y < rect.MaxY;
        }

        float PinRowsTop(const CanvasNode& node) noexcept
        {
            if (node.Picture.has_value())
            {
                return PictureBounds(node).MaxY + k_CanvasNodePadding * 0.5f;
            }

            return node.Position.Y + k_CanvasTitleHeight + MessageBounds(node).Height();
        }
    }
}
