#pragma once
#ifndef DIAMOND_DOGS_EDITOR_UI_CANVAS_GEOMETRY_HPP
#define DIAMOND_DOGS_EDITOR_UI_CANVAS_GEOMETRY_HPP
#include "UiLayout.hpp"
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

// What a node canvas shows, and where it is. No ImGui and no state, so that every rule here has a test with no window.
namespace dd::ui
{
    struct CanvasPoint
    {
        float X{ 0.0f };
        float Y{ 0.0f };

        friend constexpr bool operator==(const CanvasPoint&, const CanvasPoint&) noexcept = default;
    };

    enum class CanvasNodeState : uint8_t
    {
        Invalid = 0,
        Ready,
        Working,
        // the author still has to do something, for example fill a slot. Not an error
        Incomplete,
        Failed,
    };

    struct CanvasPin
    {
        std::string_view Name;
        // The name of a data color (DataColorRegistry). Pins of one type have one color.
        std::string_view Color;
    };

    struct CanvasPicture
    {
        // An ImTextureID. 0 means that there is no picture yet, and the canvas keeps the space.
        uint64_t Texture{ 0u };
        Rect Uv{ 0.0f, 0.0f, 1.0f, 1.0f };
        // width / height
        float Aspect{ 1.0f };
    };

    /** One node, as the application describes it for one frame. The canvas stores none of it. */
    struct CanvasNode
    {
        // not 0, and unique in the graph
        uint64_t Id{ 0u };
        std::string_view Title;
        // the top left corner, in canvas units: pixels at a zoom and a DPI scale of 1
        CanvasPoint Position;
        std::span<const CanvasPin> Inputs;
        std::span<const CanvasPin> Outputs;
        CanvasNodeState State{ CanvasNodeState::Ready };
        // shown for a node that is Incomplete or Failed: over its picture, or in lines of its own without a picture
        std::string_view Message;
        std::optional<CanvasPicture> Picture;
        // Optional category tint (IM_COL32) for the header accent strip; 0 uses a neutral raised header.
        uint32_t AccentColor{ 0u };
    };

    struct CanvasWire
    {
        uint64_t FromNode{ 0u };
        int32_t Output{ 0 };
        uint64_t ToNode{ 0u };
        int32_t Input{ 0 };

        friend constexpr bool operator==(const CanvasWire&, const CanvasWire&) noexcept = default;
    };

    enum class PinSide : uint8_t
    {
        Invalid = 0,
        Input,
        Output,
    };

    struct PinRef
    {
        uint64_t Node{ 0u };
        PinSide Side{ PinSide::Invalid };
        int32_t Index{ 0 };

        friend constexpr bool operator==(const PinRef&, const PinRef&) noexcept = default;
    };

    /** A wire with one end on a pin and the other on the empty canvas. */
    struct LooseWire
    {
        PinRef Fixed;
        CanvasPoint End;
    };

    /** Later nodes are drawn above earlier ones. */
    struct CanvasGraph
    {
        std::span<const CanvasNode> Nodes;
        std::span<const CanvasWire> Wires;
        // drawn only: the wire that waits while the author chooses a node for its end
        std::optional<LooseWire> Loose;
    };

    /** The part of the canvas that is on the screen. */
    struct CanvasView
    {
        static constexpr float k_MinZoom{ 0.15f };
        static constexpr float k_MaxZoom{ 3.0f };

        // the canvas point at the top left corner of the area
        CanvasPoint Origin;
        float Zoom{ 1.0f };

        // area_min is the top left corner of the canvas on the screen, and scale is the DPI scale.
        [[nodiscard]] CanvasPoint ToScreen(CanvasPoint point, CanvasPoint area_min, float scale) const noexcept;
        [[nodiscard]] CanvasPoint ToCanvas(CanvasPoint pixel, CanvasPoint area_min, float scale) const noexcept;
        [[nodiscard]] Rect ToScreen(const Rect& rect, CanvasPoint area_min, float scale) const noexcept;
        /** Changes the zoom so that the canvas point under pixel stays there. */
        void ZoomAt(CanvasPoint pixel, float factor, CanvasPoint area_min, float scale) noexcept;
        /** Shows content in the middle of an area of this size in pixels. Never zooms in beyond 1. */
        void Fit(const Rect& content, float area_width, float area_height, float margin, float scale) noexcept;
    };

    inline constexpr float k_CanvasNodeWidth{ 176.0f };
    inline constexpr float k_CanvasTitleHeight{ 28.0f };
    inline constexpr float k_CanvasPinRowHeight{ 20.0f };
    inline constexpr float k_CanvasNodePadding{ 8.0f };
    inline constexpr float k_CanvasPinRadius{ 4.5f };
    inline constexpr float k_CanvasMessageHeight{ 36.0f };

    /** In canvas units: the title, then the picture or the message, then a row for each pin with inputs left and outputs
     * right. */
    [[nodiscard]] Rect NodeBounds(const CanvasNode& node) noexcept;
    /** Empty for a node without a picture. */
    [[nodiscard]] Rect PictureBounds(const CanvasNode& node) noexcept;
    /** The space of the message. Empty when the node has no problem to show. */
    [[nodiscard]] Rect MessageBounds(const CanvasNode& node) noexcept;
    [[nodiscard]] CanvasPoint PinPosition(const CanvasNode& node, PinSide side, int32_t index) noexcept;
    /** The bounds of all nodes, or of the ones in only if it is not empty. Null when there is no such node. */
    [[nodiscard]] std::optional<Rect> BoundsOf(std::span<const CanvasNode> nodes, std::span<const uint64_t> only) noexcept;

    /** Returns null if no node has this id. */
    [[nodiscard]] const CanvasNode* FindNode(std::span<const CanvasNode> nodes, uint64_t id) noexcept;
    /** The node on top at this canvas point, or null. */
    [[nodiscard]] const CanvasNode* NodeAt(std::span<const CanvasNode> nodes, CanvasPoint point) noexcept;
    /** The nearest pin within reach of this canvas point. A pin below another node does not count. */
    [[nodiscard]] std::optional<PinRef> PinAt(std::span<const CanvasNode> nodes, CanvasPoint point, float reach) noexcept;

    /** The four control points of the wire from an output to an input. */
    [[nodiscard]] std::array<CanvasPoint, 4> WireCurve(CanvasPoint from, CanvasPoint to) noexcept;
}

#endif // !DIAMOND_DOGS_EDITOR_UI_CANVAS_GEOMETRY_HPP
