#include "NodeCanvas.hpp"
#include "UiFrame.hpp"
#include "UiTheme.hpp"
#include "imgui.h"
#include "imgui_internal.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <utility>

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

        // Draws in canvas units. Sizes of lines do not follow the zoom below 1, so that they stay visible.
        class CanvasPainter
        {
        public:
            CanvasPainter(ImDrawList& draw_list, const CanvasView& canvas_view, CanvasPoint canvas_min, float dpi_scale) noexcept;

            [[nodiscard]] ImVec2 At(CanvasPoint point) const noexcept;
            [[nodiscard]] float Units(float units) const noexcept;
            void Dots(float width, float height, uint32_t color) const;
            void Fill(const Rect& rect, uint32_t color, float rounding) const;
            void Outline(const Rect& rect, uint32_t color, float rounding, float thickness) const;
            void Curve(CanvasPoint from, CanvasPoint to, uint32_t color) const;
            void Pin(CanvasPoint center, uint32_t color, uint32_t hole, bool filled, float radius) const;
            void Text(TextRole role, const Rect& bounds, uint32_t color, std::string_view text, float align_x) const;
            void WrappedText(TextRole role, const Rect& bounds, uint32_t color, std::string_view text) const;
            void Node(const CanvasGraph& graph, const CanvasNode& node, bool selected, uint64_t input_connected_mask,
                      uint64_t output_connected_mask) const;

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
        // the wheel zooms, and must not scroll the window too
        ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);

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

        if (input.Hovered && io.MouseWheel != 0.0f)
        {
            view.ZoomAt(input.MousePixel, std::pow(k_WheelStep, io.MouseWheel), input.AreaMin, input.Scale);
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

        if (input.Hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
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
        painter.Dots(input.Width, input.Height, colors.LineWeak);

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
            const uint32_t color = PinColorOf(from, PinSide::Output, wire.Output);
            const bool isLit = isSelected(wire.FromNode) || isSelected(wire.ToNode);
            painter.Curve(PinPosition(shownNode(from), PinSide::Output, wire.Output),
                          PinPosition(shownNode(to), PinSide::Input, wire.Input), WithAlpha(color, isLit ? 1.0f : 0.6f));
        }

        for (size_t index = 0; index < graph.Nodes.size(); ++index)
        {
            const CanvasNode& node = graph.Nodes[index];
            painter.Node(graph, shownNode(node), isSelected(node.Id), inputConnectedMasks[index],
                         outputConnectedMasks[index]);
        }

        if (graph.Loose.has_value())
        {
            const PinRef& fixed = graph.Loose->Fixed;

            if (const CanvasNode* const node = findIndexedNode(graph, fixed.Node); node != nullptr)
            {
                const CanvasPoint pin = PinPosition(*node, fixed.Side, fixed.Index);
                const bool isFromOutput = fixed.Side == PinSide::Output;
                painter.Curve(isFromOutput ? pin : graph.Loose->End, isFromOutput ? graph.Loose->End : pin,
                              PinColorOf(*node, fixed.Side, fixed.Index));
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

        void CanvasPainter::Dots(float width, float height, uint32_t color) const
        {
            constexpr float k_Spacing = 24.0f;
            constexpr float k_MinPixels = 18.0f;
            float spacing = k_Spacing;

            while (Units(spacing) < k_MinPixels * scale)
            {
                spacing *= 2.0f;
            }

            const float step = Units(spacing);
            const ImVec2 first = At(CanvasPoint{ std::floor(view->Origin.X / spacing) * spacing,
                                                 std::floor(view->Origin.Y / spacing) * spacing });
            const float size = std::max(1.0f, std::round(scale));

            for (float y = first.y; y < areaMin.Y + height; y += step)
            {
                for (float x = first.x; x < areaMin.X + width; x += step)
                {
                    const ImVec2 corner{ std::floor(x), std::floor(y) };
                    list->AddRectFilled(corner, ImVec2{ corner.x + size, corner.y + size }, color);
                }
            }
        }

        void CanvasPainter::Fill(const Rect& rect, uint32_t color, float rounding) const
        {
            list->AddRectFilled(At({ rect.MinX, rect.MinY }), At({ rect.MaxX, rect.MaxY }), color, Units(rounding));
        }

        void CanvasPainter::Outline(const Rect& rect, uint32_t color, float rounding, float thickness) const
        {
            list->AddRect(At({ rect.MinX, rect.MinY }), At({ rect.MaxX, rect.MaxY }), color, Units(rounding),
                          thickness * scale);
        }

        void CanvasPainter::Curve(CanvasPoint from, CanvasPoint to, uint32_t color) const
        {
            const std::array<CanvasPoint, 4> points = WireCurve(from, to);
            const float thickness = std::max(k_WireThickness * scale * std::min(view->Zoom, 1.5f), 1.0f);
            list->AddBezierCubic(At(points[0]), At(points[1]), At(points[2]), At(points[3]), color, thickness);
        }

        void CanvasPainter::Pin(CanvasPoint center, uint32_t color, uint32_t hole, bool filled, float radius) const
        {
            const float pixels = std::max(Units(radius), 2.0f);
            list->AddCircleFilled(At(center), pixels, color);

            if (!filled)
            {
                list->AddCircleFilled(At(center), std::max(pixels - std::max(Units(1.5f), 1.0f), 0.0f), hole);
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

        void CanvasPainter::Node(const CanvasGraph& graph, const CanvasNode& node, bool selected,
                                 uint64_t input_connected_mask, uint64_t output_connected_mask) const
        {
            const UiTheme& theme = CurrentTheme();
            const UiColors& colors = theme.Colors;
            const float radius = theme.Spacing.Radius;
            const Rect body = NodeBounds(node);
            const Rect picture = PictureBounds(node);
            const bool hasProblem = node.State == CanvasNodeState::Incomplete || node.State == CanvasNodeState::Failed;
            const uint32_t problemColor = node.State == CanvasNodeState::Failed ? colors.Warning : colors.TextHint;

            Fill(body, colors.Surface, radius);

            const Rect title{ body.MinX + k_CanvasNodePadding, body.MinY, body.MaxX - k_CanvasNodePadding,
                              body.MinY + k_CanvasTitleHeight };
            Text(TextRole::Row, title, hasProblem ? colors.TextLabel : colors.TextValue, node.Title, 0.0f);

            if (node.Picture.has_value())
            {
                Fill(picture, colors.Chrome, 0.0f);

                if (node.Picture->Texture != 0u)
                {
                    const Rect& uv = node.Picture->Uv;
                    // Keep stale previews dimmed while a node is incomplete or failed.
                    const uint32_t tint = hasProblem ? IM_COL32(255, 255, 255, 50) : IM_COL32_WHITE;
                    list->AddImage(static_cast<ImTextureID>(node.Picture->Texture), At({ picture.MinX, picture.MinY }),
                                   At({ picture.MaxX, picture.MaxY }), ImVec2{ uv.MinX, uv.MinY },
                                   ImVec2{ uv.MaxX, uv.MaxY }, tint);
                }
            }

            if (hasProblem)
            {
                WrappedText(TextRole::Note, MessageBounds(node), problemColor, node.Message);
            }

            const auto drawPins = [this, &graph, &node, &colors, &body](PinSide side, std::span<const CanvasPin> pins,
                                                                        uint64_t connected_mask)
            {
                for (int32_t index = 0; index < static_cast<int32_t>(pins.size()); ++index)
                {
                    const CanvasPin& pin = pins[static_cast<size_t>(index)];
                    const CanvasPoint center = PinPosition(node, side, index);
                    const bool isConnected = index < 64
                        ? (connected_mask & (uint64_t{ 1 } << index)) != 0u
                        : IsConnected(graph, PinRef{ .Node = node.Id, .Side = side, .Index = index });
                    const float halfRow = k_CanvasPinRowHeight * 0.5f;
                    const float middle = (body.MinX + body.MaxX) * 0.5f;
                    const float inset = k_CanvasNodePadding + 2.0f;
                    const Rect label = side == PinSide::Input
                                           ? Rect{ body.MinX + inset, center.Y - halfRow, middle, center.Y + halfRow }
                                           : Rect{ middle, center.Y - halfRow, body.MaxX - inset, center.Y + halfRow };
                    Text(TextRole::Unit, label, colors.TextLabel, pin.Name, side == PinSide::Input ? 0.0f : 1.0f);
                    Pin(center, DataColor(pin.Color), colors.Surface, isConnected, k_CanvasPinRadius);
                }
            };

            if (selected)
            {
                Outline(body, colors.Accent, radius, 1.5f);
            }
            else
            {
                Outline(body, node.State == CanvasNodeState::Failed ? colors.Warning : colors.LineWeak, radius, 1.0f);
            }

            drawPins(PinSide::Input, node.Inputs, input_connected_mask);
            drawPins(PinSide::Output, node.Outputs, output_connected_mask);

            if (node.State == CanvasNodeState::Working)
            {
                const Rect line{ body.MinX + k_CanvasNodePadding, body.MinY + k_CanvasTitleHeight - 2.0f,
                                 body.MaxX - k_CanvasNodePadding, body.MinY + k_CanvasTitleHeight - 0.5f };
                Fill(line, colors.Accent, 0.0f);
            }
        }
    }
}
