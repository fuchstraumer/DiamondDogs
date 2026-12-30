#pragma once
#ifndef DIAMOND_DOGS_EDITOR_UI_NODE_CANVAS_HPP
#define DIAMOND_DOGS_EDITOR_UI_NODE_CANVAS_HPP
#include "CanvasGeometry.hpp"
#include "containers/DenseHashMap.hpp"
#include "containers/SmallVector.hpp"
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace dd::ui
{
    struct NodeMove
    {
        uint64_t Node{ 0u };
        CanvasPoint Position;
    };

    /** One request for the whole selection, when the author releases the mouse. */
    struct MoveNodesRequest
    {
        std::vector<NodeMove> Moves;
    };

    struct RemoveNodesRequest
    {
        std::vector<uint64_t> Nodes;
    };

    struct ConnectRequest
    {
        CanvasWire Wire;
        // The end that the author took off another input. The application removes it in the same undo step.
        std::optional<CanvasWire> Replaces;
    };

    struct DisconnectRequest
    {
        CanvasWire Wire;
    };

    /** A right click, or a new wire that the author dropped on the empty canvas: the application can open a menu. */
    struct MenuRequest
    {
        CanvasPoint Position;
        // 0 on the empty canvas
        uint64_t Node{ 0u };
        // the pin that the dropped wire comes from
        std::optional<PinRef> WireFrom;
    };

    using CanvasRequest =
        std::variant<MoveNodesRequest, RemoveNodesRequest, ConnectRequest, DisconnectRequest, MenuRequest>;

    /** What a canvas asks of its application. */
    class CanvasHost
    {
    public:
        virtual ~CanvasHost() = default;
        /** Returns why this wire is not possible, as a text for the author. Empty means that it is possible. Called in
         * each frame while the end of a wire is over a pin, and must change nothing. */
        [[nodiscard]] virtual std::string RefusalOf(const ConnectRequest& request) const = 0;
        /** An edit that the author made. The canvas changes nothing itself: it shows what the next frame describes. */
        virtual void Push(CanvasRequest request) = 0;
    };

    enum class CanvasScrollMode : uint8_t
    {
        Invalid = 0,
        // Wheel zooms; horizontal wheel or Shift+wheel pans.
        Mouse,
        // Two-finger scroll free-pans in 2D; pinch (Ctrl+wheel) zooms.
        Trackpad,
    };

    /** A pannable, zoomable view of a node graph. It reads a description of the graph in each frame and returns the
     * edits as requests. It keeps only the view, the selection and the drag in progress. */
    class NodeCanvas
    {
    public:
        /** Draws into the rest of the current ImGui window. Needs an open FrameScope for the theme and the pin colors. */
        void Draw(const char* id, const CanvasGraph& graph, CanvasHost& host);

        /** Shows the selection, or the whole graph if nothing is selected, at the next Draw(). */
        void FitNextFrame() noexcept;
        [[nodiscard]] const CanvasView& View() const noexcept;
        // A zoom outside of the limits is moved to the nearest one.
        void SetView(const CanvasView& new_view) noexcept;
        [[nodiscard]] CanvasScrollMode ScrollMode() const noexcept;
        void SetScrollMode(CanvasScrollMode mode) noexcept;

        // In no order. Ids of nodes that are gone are removed at the next Draw().
        [[nodiscard]] std::span<const uint64_t> Selection() const noexcept;
        void Select(std::span<const uint64_t> nodes);
        /** True while the author holds something. The application redraws in each frame then. */
        [[nodiscard]] bool IsDragging() const noexcept;

    private:
        struct Idle
        {
        };

        struct Pan
        {
            int32_t Button{ 0 };
            bool HasMoved{ false };
        };

        struct MoveSelection
        {
            CanvasPoint Start;
            CanvasPoint Offset;
            // a click without a move on one node of a selection selects only this node
            uint64_t Clicked{ 0u };
            bool HasMoved{ false };
        };

        struct BoxSelect
        {
            CanvasPoint Start;
            std::vector<uint64_t> Before;
        };

        struct DragWire
        {
            PinRef Fixed;
            // the wire whose end the author took from an input
            std::optional<CanvasWire> Taken;
        };

        using Interaction = std::variant<Idle, Pan, MoveSelection, BoxSelect, DragWire>;

        struct FrameInput;

        void rebuildNodeIndex(const CanvasGraph& graph);
        [[nodiscard]] const CanvasNode* findIndexedNode(const CanvasGraph& graph, uint64_t id) const noexcept;
        void addSelected(uint64_t node);
        void handleInput(const CanvasGraph& graph, CanvasHost& host, FrameInput& input);
        void startLeftDrag(const CanvasGraph& graph, const FrameInput& input);
        void continueDrag(const CanvasGraph& graph, CanvasHost& host, const FrameInput& input);
        void continuePan(const CanvasGraph& graph, CanvasHost& host, const FrameInput& input, Pan& pan);
        void continueMove(const CanvasGraph& graph, CanvasHost& host, const FrameInput& input, MoveSelection& move,
                          bool is_released);
        void continueBoxSelect(const CanvasGraph& graph, const FrameInput& input, const BoxSelect& box,
                               bool is_released);
        void continueWire(const CanvasGraph& graph, CanvasHost& host, const FrameInput& input, const DragWire& drag,
                          bool is_released);
        void finishWire(const CanvasGraph& graph, CanvasHost& host, const FrameInput& input, const DragWire& drag);
        void drawGraph(const CanvasGraph& graph, const CanvasHost& host, const FrameInput& input);
        void drawDraggedWire(const CanvasGraph& graph, const CanvasHost& host, const FrameInput& input,
                             const DragWire& drag) const;
        [[nodiscard]] bool isSelected(uint64_t node) const noexcept;

        CanvasView view;
        CanvasScrollMode scrollMode{ CanvasScrollMode::Mouse };
        Rect modePillRect;
        // Kept sorted for O(log S) lookup during draw and drag.
        std::vector<uint64_t> selection;
        Interaction interaction;
        // The move or wire that ended in this frame. The graph still describes the state before the request, so we draw the
        // drag once more. Otherwise a node jumps back to its old place for one frame.
        Interaction released;
        bool fitPending{ true };
        // Per-frame lookup tables reused across frames to avoid O(N*W) scans and steady-state allocations.
        foundation::DenseHashMap<uint64_t, int32_t> frameNodeIndex;
        foundation::SmallVector<uint64_t, 64> inputConnectedMasks;
        foundation::SmallVector<uint64_t, 64> outputConnectedMasks;
        foundation::SmallVector<size_t, 64> visibleNodes;
    };
}

#endif // !DIAMOND_DOGS_EDITOR_UI_NODE_CANVAS_HPP
