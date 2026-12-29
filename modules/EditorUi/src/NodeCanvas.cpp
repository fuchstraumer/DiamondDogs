#include "NodeCanvas.hpp"
#include "CanvasGeometry.hpp"
#include "UiFrame.hpp"
#include "UiLayout.hpp"
#include "UiTheme.hpp"
#include "imgui.h"
#include "imgui_internal.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <cfloat>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace dd::ui
{
    struct NodeCanvas::FrameInput
    {
        CanvasPoint AreaMin;
        float Width{ 0.0f };
        float Height{ 0.0f };
        float Scale{ 1.0f };
        CanvasPoint MousePixel;
        CanvasPoint Mouse;
        bool Hovered{ false };
        bool Focused{ false };
    };

    namespace
    {
        constexpr float k_FitMargin = 40.0f;
        constexpr float k_WheelStep = 1.15f;
        // how far from a pin the mouse still takes it, in pixels at a DPI scale of 1
        constexpr float k_PinReach = 11.0f;
        constexpr float k_WireThickness = 2.0f;
        // text below this size is noise
        constexpr float k_MinTextPixels = 6.0f;
        // Margin in canvas units for frustum culling (covers drop shadows and pins).
        constexpr float k_CullMargin = 24.0f;
        constexpr int32_t k_PinCircleSegments = 12;

        struct WireAttempt
        {
            std::optional<ConnectRequest> Request;
            PinRef Target;
        };

        // The wire between the held end and the pin under the mouse. Empty when the two pins face the same way.
        [[nodiscard]] WireAttempt AttemptAt(const CanvasGraph& graph, const PinRef& fixed,
                                            const std::optional<CanvasWire>& taken, CanvasPoint mouse, float reach);
        [[nodiscard]] uint32_t PinColorOf(const CanvasNode& node, PinSide side, int32_t index);
        [[nodiscard]] bool IsConnected(const CanvasGraph& graph, const PinRef& pin);
        [[nodiscard]] bool RectsOverlap(const Rect& a, const Rect& b) noexcept;

        // Draws in canvas units. Sizes of lines do not follow the zoom below 1, so that they stay visible.
        class CanvasPainter
        {
        public:
            CanvasPainter(ImDrawList& draw_list, const CanvasView& canvas_view, CanvasPoint canvas_min, float dpi_scale) noexcept;

            [[nodiscard]] ImVec2 At(CanvasPoint point) const noexcept;
            [[nodiscard]] float Units(float units) const noexcept;
            void Dots(float width, float height, uint32_t minor_color, uint32_t major_color) const;
            void Fill(const Rect& rect, uint32_t color, float rounding, ImDrawFlags flags = 0) const;
            void Outline(const Rect& rect, uint32_t color, float rounding, float thickness) const;
            void Curve(CanvasPoint from, CanvasPoint to, uint32_t color, float thickness_scale = 1.0f) const;
            void Pin(CanvasPoint center, uint32_t color, uint32_t hole, bool filled, float radius) const;
            void Text(TextRole role, const Rect& bounds, uint32_t color, std::string_view text, float align_x) const;
            void WrappedText(TextRole role, const Rect& bounds, uint32_t color, std::string_view text) const;
            // Pass 0: card chrome, shadows, header, pins, and labels (font-atlas batch only, no AddImage).
            void NodeCard(const CanvasGraph& graph, const CanvasNode& node, bool selected, bool hovered,
                          const std::optional<PinRef>& hovered_pin, uint64_t input_connected_mask,
                          uint64_t output_connected_mask) const;
            // Pass 1: preview image quad (batched across all visible nodes sharing one atlas texture).
            void NodePicture(const CanvasNode& node) const;
            // Pass 2: problem message overlay drawn above dimmed previews.
            void NodeMessage(const CanvasNode& node) const;

        private:
            [[nodiscard]] std::optional<ResolvedFont> fontOf(TextRole role) const noexcept;

            ImDrawList* list{ nullptr };
            const CanvasView* view{ nullptr };
            CanvasPoint areaMin;
            float scale{ 1.0f };
        };
    }

    void NodeCanvas::Draw(const char* id, const CanvasGraph& graph, CanvasHost& host)
    {
        rebuildNodeIndex(graph);

        const auto isGone = [this](uint64_t node)
        {
            return !frameNodeIndex.contains(node);
        };
        std::erase_if(selection, isGone);

        const ImVec2 areaMin = ImGui::GetCursorScreenPos();
        const ImVec2 available = ImGui::GetContentRegionAvail();
        const ImVec2 size{ std::max(available.x, 1.0f), std::max(available.y, 1.0f) };
        constexpr ImGuiButtonFlags k_Buttons =
            ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle;
        ImGui::InvisibleButton(id, size, k_Buttons);

        FrameInput input
        {
            .AreaMin = CanvasPoint{ areaMin.x, areaMin.y },
            .Width = size.x,
            .Height = size.y,
            .Scale = Px(1.0f),
            .MousePixel = CanvasPoint{ ImGui::GetIO().MousePos.x, ImGui::GetIO().MousePos.y },
            .Hovered = ImGui::IsItemHovered(),
            .Focused = ImGui::IsWindowFocused(),
        };
        assert(input.Scale > 0.0f && "a canvas needs a DPI scale");
        // the wheel zooms or pans, and must not scroll the parent window
        ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
        ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelX);

        if (fitPending)
        {
            if (const std::optional<Rect> bounds = BoundsOf(graph.Nodes, selection); bounds.has_value())
            {
                view.Fit(*bounds, input.Width, input.Height, k_FitMargin, input.Scale);
                fitPending = false;
            }
        }

        input.Mouse = view.ToCanvas(input.MousePixel, input.AreaMin, input.Scale);
        handleInput(graph, host, input);
        // Pan and zoom move the canvas under the cursor; refresh canvas-space mouse before drawing.
        input.Mouse = view.ToCanvas(input.MousePixel, input.AreaMin, input.Scale);
        drawGraph(graph, host, input);
        released = Idle{};
    }

    void NodeCanvas::FitNextFrame() noexcept
    {
        fitPending = true;
    }

    const CanvasView& NodeCanvas::View() const noexcept
    {
        return view;
    }

    void NodeCanvas::SetView(const CanvasView& new_view) noexcept
    {
        view = new_view;
        view.Zoom = std::clamp(view.Zoom, CanvasView::k_MinZoom, CanvasView::k_MaxZoom);
        fitPending = false;
    }

    CanvasScrollMode NodeCanvas::ScrollMode() const noexcept
    {
        return scrollMode;
    }

    void NodeCanvas::SetScrollMode(CanvasScrollMode mode) noexcept
    {
        if (mode == CanvasScrollMode::Mouse || mode == CanvasScrollMode::Trackpad)
        {
            scrollMode = mode;
        }
    }

    std::span<const uint64_t> NodeCanvas::Selection() const noexcept
    {
        return selection;
    }

    void NodeCanvas::Select(std::span<const uint64_t> nodes)
    {
        selection.assign(nodes.begin(), nodes.end());
        std::ranges::sort(selection);
        const auto duplicates = std::ranges::unique(selection);
        selection.erase(duplicates.begin(), duplicates.end());
    }

    bool NodeCanvas::IsDragging() const noexcept
    {
        return !std::holds_alternative<Idle>(interaction);
    }

    void NodeCanvas::rebuildNodeIndex(const CanvasGraph& graph)
    {
        frameNodeIndex.clear();
        frameNodeIndex.reserve(graph.Nodes.size());

        for (int32_t index = 0; index < static_cast<int32_t>(graph.Nodes.size()); ++index)
        {
            frameNodeIndex.try_emplace(graph.Nodes[static_cast<size_t>(index)].Id, index);
        }
    }

    const CanvasNode* NodeCanvas::findIndexedNode(const CanvasGraph& graph, uint64_t id) const noexcept
    {
        const auto found = frameNodeIndex.find(id);

        if (found == frameNodeIndex.end())
        {
            return nullptr;
        }

        return &graph.Nodes[static_cast<size_t>(found->second)];
    }

    void NodeCanvas::addSelected(uint64_t node)
    {
        const auto pos = std::ranges::lower_bound(selection, node);

        if (pos == selection.end() || *pos != node)
        {
            selection.insert(pos, node);
        }
    }

    void NodeCanvas::handleInput(const CanvasGraph& graph, CanvasHost& host, FrameInput& input)
    {
        const ImGuiIO& io = ImGui::GetIO();

        if (input.Hovered && (io.MouseWheel != 0.0f || io.MouseWheelH != 0.0f))
        {
            constexpr float k_TrackpadPanPixels = 48.0f;
            const bool isZoom =
                io.KeyCtrl || (scrollMode == CanvasScrollMode::Mouse && io.MouseWheel != 0.0f && !io.KeyShift);

            if (isZoom)
            {
                const float step = io.KeyCtrl ? 1.25f : k_WheelStep;
                view.ZoomAt(input.MousePixel, std::pow(step, io.MouseWheel), input.AreaMin, input.Scale);
            }
            else
            {
                const bool shiftWheel = scrollMode == CanvasScrollMode::Mouse && io.KeyShift && io.MouseWheelH == 0.0f;
                const float deltaX = shiftWheel ? io.MouseWheel : io.MouseWheelH;
                const float deltaY = shiftWheel ? 0.0f : io.MouseWheel;
                const float unitsPerTick = k_TrackpadPanPixels / view.Zoom;
                view.Origin.X -= deltaX * unitsPerTick;
                view.Origin.Y -= deltaY * unitsPerTick;
            }

            input.Mouse = view.ToCanvas(input.MousePixel, input.AreaMin, input.Scale);
        }

        if (IsDragging())
        {
            // a drag that the author cancels makes no request
            if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            {
                interaction = Idle{};

                return;
            }

            continueDrag(graph, host, input);

            return;
        }

        const bool onModePill = input.Hovered && input.MousePixel.X >= modePillRect.MinX &&
                                input.MousePixel.X <= modePillRect.MaxX && input.MousePixel.Y >= modePillRect.MinY &&
                                input.MousePixel.Y <= modePillRect.MaxY;

        if (onModePill && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            scrollMode = scrollMode == CanvasScrollMode::Mouse ? CanvasScrollMode::Trackpad : CanvasScrollMode::Mouse;

            return;
        }

        if (input.Hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
            NodeAt(graph.Nodes, input.Mouse) == nullptr &&
            !PinAt(graph.Nodes, input.Mouse, k_PinReach / view.Zoom).has_value())
        {
            host.Push(MenuRequest{ .Position = input.Mouse, .Node = 0u, .WireFrom = std::nullopt });
        }
        else if (input.Hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            startLeftDrag(graph, input);
        }
        else if (input.Hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Middle))
        {
            interaction = Pan{ .Button = ImGuiMouseButton_Middle };
        }
        else if (input.Hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
        {
            interaction = Pan{ .Button = ImGuiMouseButton_Right };
        }
        else if (input.Focused && !io.WantTextInput)
        {
            if (ImGui::IsKeyPressed(ImGuiKey_Delete, false) && !selection.empty())
            {
                host.Push(RemoveNodesRequest{ .Nodes = selection });
            }

            if (ImGui::IsKeyPressed(ImGuiKey_F, false) && !io.KeyCtrl)
            {
                fitPending = true;
            }

            if ((ImGui::IsKeyPressed(ImGuiKey_Space, false) || ImGui::IsKeyPressed(ImGuiKey_Tab, false)) &&
                !io.KeyCtrl && !io.KeyAlt)
            {
                const CanvasPoint at = input.Hovered
                                           ? input.Mouse
                                           : view.ToCanvas(CanvasPoint{ input.AreaMin.X + input.Width * 0.5f,
                                                                        input.AreaMin.Y + input.Height * 0.5f },
                                                           input.AreaMin, input.Scale);
                host.Push(MenuRequest{ .Position = at, .Node = 0u, .WireFrom = std::nullopt });
            }
        }
    }

    void NodeCanvas::startLeftDrag(const CanvasGraph& graph, const FrameInput& input)
    {
        const bool extends = ImGui::GetIO().KeyShift || ImGui::GetIO().KeyCtrl;

        if (const std::optional<PinRef> pin = PinAt(graph.Nodes, input.Mouse, k_PinReach / view.Zoom); pin.has_value())
        {
            const auto endsHere = [&pin](const CanvasWire& wire)
            {
                return pin->Side == PinSide::Input && wire.ToNode == pin->Node && wire.Input == pin->Index;
            };
            const auto taken = std::ranges::find_if(graph.Wires, endsHere);

            if (taken != graph.Wires.end())
            {
                const PinRef source{ .Node = taken->FromNode, .Side = PinSide::Output, .Index = taken->Output };
                interaction = DragWire{ .Fixed = source, .Taken = *taken };
            }
            else
            {
                interaction = DragWire{ .Fixed = *pin, .Taken = std::nullopt };
            }

            return;
        }

        const CanvasNode* const node = NodeAt(graph.Nodes, input.Mouse);

        if (node == nullptr)
        {
            if (!extends)
            {
                selection.clear();
            }

            interaction = BoxSelect{ .Start = input.Mouse, .Before = selection };

            return;
        }

        if (extends && isSelected(node->Id))
        {
            std::erase(selection, node->Id);

            return;
        }

        if (!isSelected(node->Id))
        {
            if (!extends)
            {
                selection.clear();
            }

            addSelected(node->Id);
        }

        interaction = MoveSelection{ .Start = input.Mouse, .Offset = {}, .Clicked = extends ? 0u : node->Id };
    }

    void NodeCanvas::continueDrag(const CanvasGraph& graph, CanvasHost& host, const FrameInput& input)
    {
        if (Pan* const pan = std::get_if<Pan>(&interaction))
        {
            continuePan(graph, host, input, *pan);

            return;
        }

        const bool isReleased = !ImGui::IsMouseDown(ImGuiMouseButton_Left);

        if (MoveSelection* const move = std::get_if<MoveSelection>(&interaction))
        {
            continueMove(graph, host, input, *move, isReleased);

            return;
        }

        if (const BoxSelect* const box = std::get_if<BoxSelect>(&interaction))
        {
            continueBoxSelect(graph, input, *box, isReleased);

            return;
        }

        const DragWire drag = std::get<DragWire>(interaction);
        continueWire(graph, host, input, drag, isReleased);
    }

    void NodeCanvas::continuePan(const CanvasGraph& graph, CanvasHost& host, const FrameInput& input, Pan& pan)
    {
        const ImGuiIO& io = ImGui::GetIO();
        pan.HasMoved = pan.HasMoved || ImGui::IsMouseDragPastThreshold(pan.Button);

        if (!ImGui::IsMouseDown(pan.Button))
        {
            const bool isClick = pan.Button == ImGuiMouseButton_Right && !pan.HasMoved;
            interaction = Idle{};

            if (isClick)
            {
                const CanvasNode* const node = NodeAt(graph.Nodes, input.Mouse);
                host.Push(MenuRequest
                {
                    .Position = input.Mouse,
                    .Node = node != nullptr ? node->Id : 0u,
                    .WireFrom = std::nullopt,
                });
            }
        }
        else if (pan.HasMoved)
        {
            view.Origin.X -= io.MouseDelta.x / (view.Zoom * input.Scale);
            view.Origin.Y -= io.MouseDelta.y / (view.Zoom * input.Scale);
        }
    }

    void NodeCanvas::continueMove(const CanvasGraph& graph, CanvasHost& host, const FrameInput& input,
                                  MoveSelection& move, bool is_released)
    {
        move.HasMoved = move.HasMoved || ImGui::IsMouseDragPastThreshold(ImGuiMouseButton_Left);
        move.Offset = move.HasMoved ? CanvasPoint{ input.Mouse.X - move.Start.X, input.Mouse.Y - move.Start.Y }
                                    : CanvasPoint{};

        if (!is_released)
        {
            return;
        }

        const MoveSelection finished = move;
        interaction = Idle{};
        // rounded as the request is, so the next frame shows the same place
        released = MoveSelection{ .Start = finished.Start,
                                  .Offset = { std::round(finished.Offset.X), std::round(finished.Offset.Y) } };

        if (finished.HasMoved)
        {
            MoveNodesRequest request;
            request.Moves.reserve(selection.size());

            for (const uint64_t id : selection)
            {
                // Round to integer canvas units so serialized positions stay diff-friendly.
                const CanvasPoint position = findIndexedNode(graph, id)->Position;
                request.Moves.push_back(NodeMove
                {
                    .Node = id,
                    .Position = CanvasPoint{ std::round(position.X + finished.Offset.X),
                                             std::round(position.Y + finished.Offset.Y) },
                });
            }

            host.Push(std::move(request));
        }
        else if (finished.Clicked != 0u)
        {
            selection.assign(1u, finished.Clicked);
        }
    }

    void NodeCanvas::continueBoxSelect(const CanvasGraph& graph, const FrameInput& input, const BoxSelect& box,
                                       bool is_released)
    {
        const Rect area{ std::min(box.Start.X, input.Mouse.X), std::min(box.Start.Y, input.Mouse.Y),
                         std::max(box.Start.X, input.Mouse.X), std::max(box.Start.Y, input.Mouse.Y) };
        selection = box.Before;

        for (const CanvasNode& node : graph.Nodes)
        {
            const Rect bounds = NodeBounds(node);
            const bool touches = bounds.MinX < area.MaxX && bounds.MaxX > area.MinX && bounds.MinY < area.MaxY &&
                                 bounds.MaxY > area.MinY;

            if (touches)
            {
                addSelected(node.Id);
            }
        }

        if (is_released)
        {
            interaction = Idle{};
        }
    }

    void NodeCanvas::continueWire(const CanvasGraph& graph, CanvasHost& host, const FrameInput& input,
                                  const DragWire& drag, bool is_released)
    {
        if (findIndexedNode(graph, drag.Fixed.Node) == nullptr)
        {
            interaction = Idle{};
        }
        else if (is_released)
        {
            const DragWire finished = drag;
            interaction = Idle{};
            released = finished;
            finishWire(graph, host, input, finished);
        }
    }

    void NodeCanvas::finishWire(const CanvasGraph& graph, CanvasHost& host, const FrameInput& input, const DragWire& drag)
    {
        const WireAttempt attempt =
            AttemptAt(graph, drag.Fixed, drag.Taken, input.Mouse, k_PinReach / view.Zoom);

        if (attempt.Request.has_value())
        {
            const bool isBack = drag.Taken.has_value() && attempt.Request->Wire == *drag.Taken;

            if (!isBack && host.RefusalOf(*attempt.Request).empty())
            {
                host.Push(*attempt.Request);
            }

            return;
        }

        // A wire that is pulled off an input and dropped goes away. Dropped on another pin by mistake, it stays.
        if (drag.Taken.has_value())
        {
            if (attempt.Target.Side == PinSide::Invalid)
            {
                host.Push(DisconnectRequest{ .Wire = *drag.Taken });
            }

            return;
        }

        // a click on a pin without a move ends on that pin, and is not a drop
        const bool isOnCanvas = input.Hovered && NodeAt(graph.Nodes, input.Mouse) == nullptr &&
                                !PinAt(graph.Nodes, input.Mouse, k_PinReach / view.Zoom).has_value();

        if (isOnCanvas)
        {
            host.Push(MenuRequest{ .Position = input.Mouse, .Node = 0u, .WireFrom = drag.Fixed });
        }
    }

    void NodeCanvas::drawGraph(const CanvasGraph& graph, const CanvasHost& host, const FrameInput& input)
    {
        const UiColors& colors = CurrentTheme().Colors;
        ImDrawList& list = *ImGui::GetWindowDrawList();
        const ImVec2 areaMin{ input.AreaMin.X, input.AreaMin.Y };
        const ImVec2 areaMax{ areaMin.x + input.Width, areaMin.y + input.Height };
        const CanvasPainter painter{ list, view, input.AreaMin, input.Scale };
        list.PushClipRect(areaMin, areaMax, true);
        list.AddRectFilled(areaMin, areaMax, colors.Chrome);
        painter.Dots(input.Width, input.Height, WithAlpha(colors.LineWeak, 0.75f), WithAlpha(colors.LineStrong, 0.45f));

        inputConnectedMasks.assign(graph.Nodes.size(), 0u);
        outputConnectedMasks.assign(graph.Nodes.size(), 0u);

        // Active drags only offset visual positions; the host receives one request on release.
        const Interaction& shownDrag = std::holds_alternative<Idle>(released) ? interaction : released;
        const MoveSelection* const move = std::get_if<MoveSelection>(&shownDrag);
        const DragWire* const wireDrag = std::get_if<DragWire>(&shownDrag);
        const auto shownNode = [this, move](const CanvasNode& node)
        {
            CanvasNode shown = node;

            if (move != nullptr && isSelected(node.Id))
            {
                shown.Position.X += move->Offset.X;
                shown.Position.Y += move->Offset.Y;
            }

            return shown;
        };

        const float invPixels = 1.0f / (view.Zoom * input.Scale);
        const Rect viewRect
        {
            view.Origin.X - k_CullMargin,
            view.Origin.Y - k_CullMargin,
            view.Origin.X + input.Width * invPixels + k_CullMargin,
            view.Origin.Y + input.Height * invPixels + k_CullMargin,
        };

        const bool checkHover = input.Hovered && !IsDragging();
        const std::optional<PinRef> hoveredPin =
            checkHover ? PinAt(graph.Nodes, input.Mouse, k_PinReach / view.Zoom) : std::nullopt;
        const CanvasNode* const hoveredNode =
            checkHover && !hoveredPin.has_value() ? NodeAt(graph.Nodes, input.Mouse) : nullptr;
        const uint64_t hoveredNodeId = hoveredNode != nullptr ? hoveredNode->Id : 0u;

        // Pass 0a: wires (culled to viewRect; all font-atlas primitives batch together).
        for (const CanvasWire& wire : graph.Wires)
        {
            const auto fromIter = frameNodeIndex.find(wire.FromNode);
            const auto toIter = frameNodeIndex.find(wire.ToNode);

            if (fromIter == frameNodeIndex.end() || toIter == frameNodeIndex.end())
            {
                continue;
            }

            const size_t fromIndex = static_cast<size_t>(fromIter->second);
            const size_t toIndex = static_cast<size_t>(toIter->second);

            if (wire.Output >= 0 && wire.Output < 64)
            {
                outputConnectedMasks[fromIndex] |= uint64_t{ 1 } << wire.Output;
            }

            if (wire.Input >= 0 && wire.Input < 64)
            {
                inputConnectedMasks[toIndex] |= uint64_t{ 1 } << wire.Input;
            }

            const bool isHeld = wireDrag != nullptr && wireDrag->Taken.has_value() && *wireDrag->Taken == wire;

            if (isHeld)
            {
                continue;
            }

            const CanvasNode& from = graph.Nodes[fromIndex];
            const CanvasNode& to = graph.Nodes[toIndex];
            const CanvasPoint start = PinPosition(shownNode(from), PinSide::Output, wire.Output);
            const CanvasPoint end = PinPosition(shownNode(to), PinSide::Input, wire.Input);
            const Rect wireBox
            {
                std::min(start.X, end.X) - 160.0f,
                std::min(start.Y, end.Y) - 16.0f,
                std::max(start.X, end.X) + 160.0f,
                std::max(start.Y, end.Y) + 16.0f,
            };

            if (!RectsOverlap(wireBox, viewRect))
            {
                continue;
            }

            const uint32_t color = PinColorOf(from, PinSide::Output, wire.Output);
            const bool isLit = isSelected(wire.FromNode) || isSelected(wire.ToNode) ||
                               wire.FromNode == hoveredNodeId || wire.ToNode == hoveredNodeId;
            painter.Curve(start, end, WithAlpha(color, isLit ? 1.0f : 0.65f), isLit ? 1.25f : 1.0f);
        }

        // Collect visible nodes once so Pass 0b (chrome), Pass 1 (preview images), and Pass 2 (overlays)
        // share the culled list without interleaving texture binds (3 draw calls total instead of 2N+1).
        visibleNodes.clear();

        for (size_t index = 0; index < graph.Nodes.size(); ++index)
        {
            const CanvasNode shown = shownNode(graph.Nodes[index]);

            if (RectsOverlap(NodeBounds(shown), viewRect))
            {
                visibleNodes.push_back(index);
                painter.NodeCard(graph, shown, isSelected(shown.Id), shown.Id == hoveredNodeId, hoveredPin,
                                 inputConnectedMasks[index], outputConnectedMasks[index]);
            }
        }

        // Pass 1: all visible preview thumbnails in one batched atlas draw call.
        for (const size_t index : visibleNodes)
        {
            const CanvasNode shown = shownNode(graph.Nodes[index]);

            if (shown.Picture.has_value() && shown.Picture->Texture != 0u)
            {
                painter.NodePicture(shown);
            }
        }

        // Pass 2: problem messages over dimmed previews, active drags, selection box, and zoom badge.
        for (const size_t index : visibleNodes)
        {
            const CanvasNode shown = shownNode(graph.Nodes[index]);

            if (shown.State == CanvasNodeState::Incomplete || shown.State == CanvasNodeState::Failed)
            {
                painter.NodeMessage(shown);
            }
        }

        if (hoveredPin.has_value())
        {
            if (const CanvasNode* const pinNode = findIndexedNode(graph, hoveredPin->Node); pinNode != nullptr)
            {
                const std::span<const CanvasPin> pins =
                    hoveredPin->Side == PinSide::Output ? pinNode->Outputs : pinNode->Inputs;

                if (hoveredPin->Index >= 0 && static_cast<size_t>(hoveredPin->Index) < pins.size())
                {
                    const CanvasPin& pin = pins[static_cast<size_t>(hoveredPin->Index)];
                    ImGui::SetTooltip("%.*s (%.*s)", static_cast<int>(pin.Name.size()), pin.Name.data(),
                                      static_cast<int>(pin.Color.size()), pin.Color.data());
                }
            }
        }

        if (graph.Loose.has_value())
        {
            const PinRef& fixed = graph.Loose->Fixed;

            if (const CanvasNode* const node = findIndexedNode(graph, fixed.Node); node != nullptr)
            {
                const CanvasPoint pin = PinPosition(*node, fixed.Side, fixed.Index);
                const bool isFromOutput = fixed.Side == PinSide::Output;
                painter.Curve(isFromOutput ? pin : graph.Loose->End, isFromOutput ? graph.Loose->End : pin,
                              PinColorOf(*node, fixed.Side, fixed.Index), 1.25f);
            }
        }

        if (wireDrag != nullptr)
        {
            drawDraggedWire(graph, host, input, *wireDrag);
        }

        if (const BoxSelect* const box = std::get_if<BoxSelect>(&interaction))
        {
            const Rect area{ std::min(box->Start.X, input.Mouse.X), std::min(box->Start.Y, input.Mouse.Y),
                             std::max(box->Start.X, input.Mouse.X), std::max(box->Start.Y, input.Mouse.Y) };
            painter.Fill(area, WithAlpha(colors.Accent, 0.1f), 0.0f);
            painter.Outline(area, WithAlpha(colors.Accent, 0.7f), 0.0f, 1.0f);
        }

        // Subtle zoom readout and scroll-mode toggle pills at bottom-right of the canvas.
        {
            const ResolvedFont font = ResolveFont(TextRole::Unit);
            ImFont* const drawFont = font.Font != nullptr ? font.Font : ImGui::GetFont();
            std::array<char, 16> zoomBuf{};
            const int32_t percent = static_cast<int32_t>(std::round(view.Zoom * 100.0f));
            const auto [endPtr, ec] = std::to_chars(zoomBuf.data(), zoomBuf.data() + zoomBuf.size() - 1u, percent);
            *endPtr = '%';
            const std::string_view zoomText{ zoomBuf.data(), static_cast<size_t>((endPtr + 1) - zoomBuf.data()) };
            const ImVec2 zoomSize = drawFont->CalcTextSizeA(font.Size, FLT_MAX, 0.0f, zoomText.data(),
                                                            zoomText.data() + zoomText.size());
            const float padX = Px(8.0f);
            const float padY = Px(4.0f);
            const float margin = Px(12.0f);
            const float gap = Px(6.0f);
            const float pillRadius = Px(CurrentTheme().Spacing.Radius);

            const ImVec2 zoomMax{ areaMax.x - margin, areaMax.y - margin };
            const ImVec2 zoomMin{ zoomMax.x - zoomSize.x - padX * 2.0f, zoomMax.y - zoomSize.y - padY * 2.0f };
            list.AddRectFilled(zoomMin, zoomMax, WithAlpha(colors.Surface, 0.85f), pillRadius);
            list.AddRect(zoomMin, zoomMax, colors.LineWeak, pillRadius, 1.0f);
            list.AddText(drawFont, font.Size, ImVec2{ zoomMin.x + padX, zoomMin.y + padY }, colors.TextHint,
                         zoomText.data(), zoomText.data() + zoomText.size());

            const std::string_view modeText = scrollMode == CanvasScrollMode::Trackpad ? "Trackpad" : "Mouse";
            const ImVec2 modeSize = drawFont->CalcTextSizeA(font.Size, FLT_MAX, 0.0f, modeText.data(),
                                                            modeText.data() + modeText.size());
            const ImVec2 modeMax{ zoomMin.x - gap, zoomMax.y };
            const ImVec2 modeMin{ modeMax.x - modeSize.x - padX * 2.0f, zoomMin.y };
            modePillRect = Rect{ modeMin.x, modeMin.y, modeMax.x, modeMax.y };
            const bool modeHovered = input.Hovered && input.MousePixel.X >= modeMin.x &&
                                     input.MousePixel.X <= modeMax.x && input.MousePixel.Y >= modeMin.y &&
                                     input.MousePixel.Y <= modeMax.y;
            list.AddRectFilled(modeMin, modeMax, WithAlpha(colors.Surface, modeHovered ? 0.95f : 0.85f), pillRadius);
            list.AddRect(modeMin, modeMax, modeHovered ? colors.LineStrong : colors.LineWeak, pillRadius, 1.0f);
            list.AddText(drawFont, font.Size, ImVec2{ modeMin.x + padX, modeMin.y + padY },
                         modeHovered ? colors.TextValue : colors.TextHint, modeText.data(),
                         modeText.data() + modeText.size());

            if (modeHovered)
            {
                ImGui::SetTooltip("%s", scrollMode == CanvasScrollMode::Trackpad
                                            ? "Trackpad mode: two-finger pan, pinch to zoom (click for Mouse)"
                                            : "Mouse mode: wheel zooms, Shift+wheel pans (click for Trackpad)");
            }
        }

        list.PopClipRect();
    }

    void NodeCanvas::drawDraggedWire(const CanvasGraph& graph, const CanvasHost& host, const FrameInput& input,
                                     const DragWire& drag) const
    {
        const CanvasNode* const fixedNode = findIndexedNode(graph, drag.Fixed.Node);

        if (fixedNode == nullptr)
        {
            return;
        }

        const UiColors& colors = CurrentTheme().Colors;
        const CanvasPainter painter{ *ImGui::GetWindowDrawList(), view, input.AreaMin, input.Scale };
        const WireAttempt attempt = AttemptAt(graph, drag.Fixed, drag.Taken, input.Mouse, k_PinReach / view.Zoom);
        const std::string refusal = attempt.Request.has_value() ? host.RefusalOf(*attempt.Request) : std::string{};
        const CanvasPoint fixedPoint = PinPosition(*fixedNode, drag.Fixed.Side, drag.Fixed.Index);
        CanvasPoint loose = input.Mouse;
        uint32_t color = PinColorOf(*fixedNode, drag.Fixed.Side, drag.Fixed.Index);

        if (!refusal.empty())
        {
            color = colors.Warning;
            ImGui::SetTooltip("%s", refusal.c_str());
        }

        if (attempt.Request.has_value())
        {
            // Snap the loose end to the candidate pin for visual confirmation.
            const CanvasNode& target = *findIndexedNode(graph, attempt.Target.Node);
            loose = PinPosition(target, attempt.Target.Side, attempt.Target.Index);
            painter.Pin(loose, color, colors.Surface, true, k_CanvasPinRadius * 1.6f);
        }

        const bool isFromOutput = drag.Fixed.Side == PinSide::Output;
        painter.Curve(isFromOutput ? fixedPoint : loose, isFromOutput ? loose : fixedPoint, color);
    }

    bool NodeCanvas::isSelected(uint64_t node) const noexcept
    {
        return std::ranges::binary_search(selection, node);
    }

    namespace
    {
        WireAttempt AttemptAt(const CanvasGraph& graph, const PinRef& fixed, const std::optional<CanvasWire>& taken,
                              CanvasPoint mouse, float reach)
        {
            const std::optional<PinRef> target = PinAt(graph.Nodes, mouse, reach);

            if (!target.has_value() || *target == fixed)
            {
                return WireAttempt{};
            }

            if (target->Side == fixed.Side)
            {
                return WireAttempt{ .Request = std::nullopt, .Target = *target };
            }

            const PinRef& output = fixed.Side == PinSide::Output ? fixed : *target;
            const PinRef& pinIn = fixed.Side == PinSide::Output ? *target : fixed;

            return WireAttempt
            {
                .Request = ConnectRequest
                {
                    .Wire = CanvasWire{ output.Node, output.Index, pinIn.Node, pinIn.Index },
                    .Replaces = taken,
                },
                .Target = *target,
            };
        }

        uint32_t PinColorOf(const CanvasNode& node, PinSide side, int32_t index)
        {
            const std::span<const CanvasPin> pins = side == PinSide::Output ? node.Outputs : node.Inputs;

            return DataColor(pins[static_cast<size_t>(index)].Color);
        }

        bool IsConnected(const CanvasGraph& graph, const PinRef& pin)
        {
            const auto touches = [&pin](const CanvasWire& wire)
            {
                return pin.Side == PinSide::Output ? wire.FromNode == pin.Node && wire.Output == pin.Index
                                                   : wire.ToNode == pin.Node && wire.Input == pin.Index;
            };

            return std::ranges::any_of(graph.Wires, touches);
        }

        bool RectsOverlap(const Rect& a, const Rect& b) noexcept
        {
            return a.MinX < b.MaxX && a.MaxX > b.MinX && a.MinY < b.MaxY && a.MaxY > b.MinY;
        }

        CanvasPainter::CanvasPainter(ImDrawList& draw_list, const CanvasView& canvas_view, CanvasPoint canvas_min,
                                     float dpi_scale) noexcept :
            list{ &draw_list },
            view{ &canvas_view },
            areaMin{ canvas_min },
            scale{ dpi_scale }
        {
        }

        ImVec2 CanvasPainter::At(CanvasPoint point) const noexcept
        {
            const CanvasPoint pixel = view->ToScreen(point, areaMin, scale);

            return ImVec2{ pixel.X, pixel.Y };
        }

        float CanvasPainter::Units(float units) const noexcept
        {
            return units * view->Zoom * scale;
        }

        void CanvasPainter::Dots(float width, float height, uint32_t minor_color, uint32_t major_color) const
        {
            constexpr float k_Spacing = 24.0f;
            constexpr float k_MinPixels = 20.0f;
            constexpr int32_t k_MajorInterval = 4;
            float spacing = k_Spacing;

            while (Units(spacing) < k_MinPixels * scale)
            {
                spacing *= 2.0f;
            }

            const float step = Units(spacing);
            const int32_t firstCellX = static_cast<int32_t>(std::floor(view->Origin.X / spacing));
            const int32_t firstCellY = static_cast<int32_t>(std::floor(view->Origin.Y / spacing));
            const ImVec2 first = At(CanvasPoint{ static_cast<float>(firstCellX) * spacing,
                                                 static_cast<float>(firstCellY) * spacing });
            const float minorSize = std::max(1.0f, std::round(scale));
            const float majorSize = std::max(2.0f, std::round(scale * 1.5f));

            int32_t cellY = firstCellY;

            for (float y = first.y; y < areaMin.Y + height; y += step, ++cellY)
            {
                const bool majorY = (cellY % k_MajorInterval) == 0;
                int32_t cellX = firstCellX;

                for (float x = first.x; x < areaMin.X + width; x += step, ++cellX)
                {
                    const bool isMajor = majorY && (cellX % k_MajorInterval) == 0;
                    const float size = isMajor ? majorSize : minorSize;
                    const ImVec2 corner{ std::floor(x), std::floor(y) };
                    list->AddRectFilled(corner, ImVec2{ corner.x + size, corner.y + size },
                                        isMajor ? major_color : minor_color);
                }
            }
        }

        void CanvasPainter::Fill(const Rect& rect, uint32_t color, float rounding, ImDrawFlags flags) const
        {
            list->AddRectFilled(At({ rect.MinX, rect.MinY }), At({ rect.MaxX, rect.MaxY }), color, Units(rounding), flags);
        }

        void CanvasPainter::Outline(const Rect& rect, uint32_t color, float rounding, float thickness) const
        {
            list->AddRect(At({ rect.MinX, rect.MinY }), At({ rect.MaxX, rect.MaxY }), color, Units(rounding),
                          thickness * scale);
        }

        void CanvasPainter::Curve(CanvasPoint from, CanvasPoint to, uint32_t color, float thickness_scale) const
        {
            const std::array<CanvasPoint, 4> points = WireCurve(from, to);
            const ImVec2 p0 = At(points[0]);
            const ImVec2 p1 = At(points[1]);
            const ImVec2 p2 = At(points[2]);
            const ImVec2 p3 = At(points[3]);
            const float thickness = std::max(k_WireThickness * thickness_scale * scale * std::min(view->Zoom, 1.5f), 1.0f);
            // Explicit segment cap keeps wire vertex count predictable (~50% fewer vertices than auto-tessellation).
            const int32_t segments = view->Zoom < 0.5f ? 14 : 20;
            // Subtle dark casing under-stroke gives crossing wires clear depth separation.
            list->AddBezierCubic(p0, p1, p2, p3, IM_COL32(8, 10, 13, 210), thickness + 2.5f * scale, segments);
            list->AddBezierCubic(p0, p1, p2, p3, color, thickness, segments);
        }

        void CanvasPainter::Pin(CanvasPoint center, uint32_t color, uint32_t hole, bool filled, float radius) const
        {
            const float pixels = std::max(Units(radius), 2.0f);
            list->AddCircleFilled(At(center), pixels, color, k_PinCircleSegments);

            if (!filled)
            {
                list->AddCircleFilled(At(center), std::max(pixels - std::max(Units(1.5f), 1.0f), 0.0f), hole,
                                      k_PinCircleSegments);
            }
        }

        std::optional<ResolvedFont> CanvasPainter::fontOf(TextRole role) const noexcept
        {
            ResolvedFont font = ResolveFont(role);
            // whole pixels: a font atlas keeps the glyphs of each size, and a zoom goes through many
            font.Size = std::round(font.Size * view->Zoom);

            if (font.Size < k_MinTextPixels * scale)
            {
                return std::nullopt;
            }

            if (font.Font == nullptr)
            {
                font.Font = ImGui::GetFont();
            }

            return font;
        }

        void CanvasPainter::Text(TextRole role, const Rect& bounds, uint32_t color, std::string_view text,
                                 float align_x) const
        {
            const std::optional<ResolvedFont> font = fontOf(role);

            if (!font.has_value() || text.empty())
            {
                return;
            }

            const char* const end = text.data() + text.size();
            const ImVec2 topLeft = At({ bounds.MinX, bounds.MinY });
            const ImVec2 bottomRight = At({ bounds.MaxX, bounds.MaxY });
            const ImVec2 size = font->Font->CalcTextSizeA(font->Size, FLT_MAX, 0.0f, text.data(), end);
            const float room = std::max(bottomRight.x - topLeft.x - size.x, 0.0f);
            const ImVec2 position{ std::floor(topLeft.x + room * align_x),
                                   std::floor((topLeft.y + bottomRight.y - size.y) * 0.5f) };
            const ImVec4 clip{ topLeft.x, topLeft.y, bottomRight.x, bottomRight.y };
            list->AddText(font->Font, font->Size, position, color, text.data(), end, 0.0f, &clip);
        }

        void CanvasPainter::WrappedText(TextRole role, const Rect& bounds, uint32_t color, std::string_view text) const
        {
            const std::optional<ResolvedFont> font = fontOf(role);

            if (!font.has_value() || text.empty())
            {
                return;
            }

            const ImVec2 topLeft = At({ bounds.MinX, bounds.MinY });
            const ImVec2 bottomRight = At({ bounds.MaxX, bounds.MaxY });
            const ImVec4 clip{ topLeft.x, topLeft.y, bottomRight.x, bottomRight.y };
            list->AddText(font->Font, font->Size, topLeft, color, text.data(), text.data() + text.size(),
                          bottomRight.x - topLeft.x, &clip);
        }

        void CanvasPainter::NodeCard(const CanvasGraph& graph, const CanvasNode& node, bool selected, bool hovered,
                                     const std::optional<PinRef>& hovered_pin, uint64_t input_connected_mask,
                                     uint64_t output_connected_mask) const
        {
            const UiTheme& theme = CurrentTheme();
            const UiColors& colors = theme.Colors;
            const float radius = theme.Spacing.Radius;
            const Rect body = NodeBounds(node);
            const Rect picture = PictureBounds(node);
            const bool hasProblem = node.State == CanvasNodeState::Incomplete || node.State == CanvasNodeState::Failed;

            // Two-layer soft drop shadow (same font-atlas batch, zero extra draw calls).
            const Rect outerShadow{ body.MinX + 2.0f, body.MinY + 4.0f, body.MaxX + 4.0f, body.MaxY + 6.0f };
            const Rect innerShadow{ body.MinX + 1.0f, body.MinY + 2.0f, body.MaxX + 2.0f, body.MaxY + 3.0f };
            Fill(outerShadow, IM_COL32(0, 0, 0, 48), radius + 2.0f);
            Fill(innerShadow, IM_COL32(0, 0, 0, 72), radius);

            Fill(body, colors.Surface, radius);

            // Distinct raised header band with optional category accent strip and bottom hairline.
            const Rect header{ body.MinX, body.MinY, body.MaxX, body.MinY + k_CanvasTitleHeight };
            Fill(header, colors.SurfaceRaised, radius, ImDrawFlags_RoundTop);

            if (node.AccentColor != 0u)
            {
                const Rect strip{ body.MinX, body.MinY, body.MaxX, body.MinY + 2.5f };
                Fill(strip, WithAlpha(node.AccentColor, hasProblem ? 0.45f : 0.9f), radius, ImDrawFlags_RoundTop);
            }

            const ImVec2 dividerLeft = At({ body.MinX, header.MaxY });
            const ImVec2 dividerRight = At({ body.MaxX, header.MaxY });
            list->AddLine(dividerLeft, dividerRight, colors.LineWeak, std::max(1.0f, scale));

            const Rect title{ body.MinX + k_CanvasNodePadding, body.MinY + 1.0f, body.MaxX - k_CanvasNodePadding,
                              header.MaxY };
            Text(TextRole::Row, title, hasProblem ? colors.TextLabel : colors.TextValue, node.Title, 0.0f);

            if (node.Picture.has_value())
            {
                Fill(picture, colors.Chrome, 1.5f);
                Outline(picture, colors.LineWeak, 1.5f, 1.0f);
            }

            const auto drawPins = [this, &graph, &node, &colors, &body, &hovered_pin](
                                      PinSide side, std::span<const CanvasPin> pins, uint64_t connected_mask)
            {
                for (int32_t index = 0; index < static_cast<int32_t>(pins.size()); ++index)
                {
                    const CanvasPin& pin = pins[static_cast<size_t>(index)];
                    const CanvasPoint center = PinPosition(node, side, index);
                    const bool isConnected = index < 64
                        ? (connected_mask & (uint64_t{ 1 } << index)) != 0u
                        : IsConnected(graph, PinRef{ .Node = node.Id, .Side = side, .Index = index });
                    const bool isPinHovered = hovered_pin.has_value() && hovered_pin->Node == node.Id &&
                                              hovered_pin->Side == side && hovered_pin->Index == index;
                    const float halfRow = k_CanvasPinRowHeight * 0.5f;
                    const float middle = (body.MinX + body.MaxX) * 0.5f;
                    const float inset = k_CanvasNodePadding + 2.0f;
                    const Rect label = side == PinSide::Input
                                           ? Rect{ body.MinX + inset, center.Y - halfRow, middle, center.Y + halfRow }
                                           : Rect{ middle, center.Y - halfRow, body.MaxX - inset, center.Y + halfRow };
                    const uint32_t pinColor = DataColor(pin.Color);
                    Text(TextRole::Unit, label, isPinHovered ? colors.TextValue : colors.TextLabel, pin.Name,
                         side == PinSide::Input ? 0.0f : 1.0f);

                    if (isPinHovered)
                    {
                        const float halo = std::max(Units(k_CanvasPinRadius * 1.75f), 4.0f);
                        list->AddCircleFilled(At(center), halo, WithAlpha(pinColor, 0.28f), k_PinCircleSegments);
                    }

                    Pin(center, pinColor, colors.Surface, isConnected || isPinHovered,
                        isPinHovered ? k_CanvasPinRadius * 1.2f : k_CanvasPinRadius);
                }
            };

            if (selected)
            {
                Outline(body, colors.Accent, radius, 1.75f);
            }
            else if (node.State == CanvasNodeState::Failed)
            {
                Outline(body, colors.Warning, radius, 1.25f);
            }
            else if (hovered)
            {
                Outline(body, colors.LineStrong, radius, 1.25f);
            }
            else
            {
                Outline(body, colors.LineWeak, radius, 1.0f);
            }

            drawPins(PinSide::Input, node.Inputs, input_connected_mask);
            drawPins(PinSide::Output, node.Outputs, output_connected_mask);

            if (node.State == CanvasNodeState::Working)
            {
                // Animated sliding shimmer along the header bottom edge while GPU evaluation is in flight.
                const float span = body.MaxX - body.MinX - 2.0f * k_CanvasNodePadding;
                const float barWidth = span * 0.35f;
                const float phase = static_cast<float>(std::fmod(CurrentFrame().TimeSeconds * 0.9, 1.0));
                const float startX = body.MinX + k_CanvasNodePadding + (span - barWidth) * phase;
                const Rect track{ body.MinX + k_CanvasNodePadding, header.MaxY - 2.0f,
                                  body.MaxX - k_CanvasNodePadding, header.MaxY - 0.5f };
                const Rect bar{ startX, header.MaxY - 2.0f, startX + barWidth, header.MaxY - 0.5f };
                Fill(track, WithAlpha(colors.Accent, 0.2f), 0.0f);
                Fill(bar, colors.Accent, 0.0f);
            }
        }

        void CanvasPainter::NodePicture(const CanvasNode& node) const
        {
            if (!node.Picture.has_value() || node.Picture->Texture == 0u)
            {
                return;
            }

            const Rect picture = PictureBounds(node);
            const Rect& uv = node.Picture->Uv;
            const bool hasProblem = node.State == CanvasNodeState::Incomplete || node.State == CanvasNodeState::Failed;
            // Keep stale previews dimmed while a node is incomplete or failed.
            const uint32_t tint = hasProblem ? IM_COL32(255, 255, 255, 50) : IM_COL32_WHITE;
            list->AddImage(static_cast<ImTextureID>(node.Picture->Texture), At({ picture.MinX, picture.MinY }),
                           At({ picture.MaxX, picture.MaxY }), ImVec2{ uv.MinX, uv.MinY }, ImVec2{ uv.MaxX, uv.MaxY },
                           tint);
        }

        void CanvasPainter::NodeMessage(const CanvasNode& node) const
        {
            const UiColors& colors = CurrentTheme().Colors;
            const uint32_t problemColor = node.State == CanvasNodeState::Failed ? colors.Warning : colors.TextHint;
            WrappedText(TextRole::Note, MessageBounds(node), problemColor, node.Message);
        }
    }
}
