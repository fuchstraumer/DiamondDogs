#include "CanvasGeometry.hpp"
#include "NodeCanvas.hpp"
#include "UiFrame.hpp"
#include "UiTheme.hpp"
#include "imgui.h"
#include "imgui_internal.h"
#include <gtest/gtest.h>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace
{
    using namespace dd::ui;

    constexpr std::array<CanvasPin, 2> k_TwoPins{ CanvasPin{ "Left", "Test.Field" }, CanvasPin{ "Right", "Test.Field" } };
    constexpr std::array<CanvasPin, 1> k_OnePin{ CanvasPin{ "Field", "Test.Field" } };

    CanvasNode SourceNode(uint64_t id, CanvasPoint position)
    {
        return CanvasNode{ .Id = id, .Title = "Source", .Position = position, .Inputs = {}, .Outputs = k_OnePin };
    }

    CanvasNode AddNode(uint64_t id, CanvasPoint position)
    {
        return CanvasNode{ .Id = id, .Title = "Add", .Position = position, .Inputs = k_TwoPins, .Outputs = k_OnePin };
    }

    class RecordingHost final : public CanvasHost
    {
    public:
        std::string RefusalOf(const ConnectRequest& request) const override
        {
            lastAsked = request;

            return Refusal;
        }

        void Push(CanvasRequest request) override
        {
            Requests.push_back(std::move(request));
        }

        std::string Refusal;
        std::vector<CanvasRequest> Requests;
        mutable std::optional<ConnectRequest> lastAsked;
    };

    // An ImGui with no renderer. The canvas fills a window at (0, 0) and shows canvas units as pixels, so a canvas point
    // is the same number as a mouse position.
    class NodeCanvasTest : public ::testing::Test
    {
    protected:
        NodeCanvasTest() :
            context{ ImGui::CreateContext() },
            nodes{ SourceNode(1, { 50.0f, 50.0f }), SourceNode(2, { 50.0f, 250.0f }), AddNode(3, { 400.0f, 100.0f }) }
        {
            ImGuiIO& io = ImGui::GetIO();
            io.DisplaySize = ImVec2{ 1000.0f, 700.0f };
            io.DeltaTime = 1.0f / 60.0f;
            io.IniFilename = nullptr;
            io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
            canvas.SetView(CanvasView{});
            Frame();
            Frame();
        }

        ~NodeCanvasTest() override
        {
            ImGui::DestroyContext(context);
        }

        void Frame()
        {
            const UiTheme theme = MakeEditorTheme();
            DataColorRegistry dataColors;
            dataColors.Set("Test.Field", IM_COL32(10, 200, 30, 255));
            const dd::ui::Frame frame{ .Theme = &theme, .Fonts = nullptr, .DataColors = &dataColors, .Proposals = nullptr,
                                       .DpiScale = 1.0f, .TimeSeconds = 0.0 };
            ImGui::NewFrame();
            const FrameScope scope{ frame };
            ImGui::SetNextWindowPos(ImVec2{ 0.0f, 0.0f });
            ImGui::SetNextWindowSize(ImVec2{ 1000.0f, 700.0f });
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{ 0.0f, 0.0f });
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
            ImGui::Begin("Canvas", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove);
            canvas.Draw("##canvas", CanvasGraph{ .Nodes = nodes, .Wires = wires }, host);
            ImGui::End();
            ImGui::PopStyleVar(2);
            ImGui::Render();
        }

        void MoveTo(CanvasPoint point)
        {
            ImGui::GetIO().AddMousePosEvent(point.X, point.Y);
            Frame();
        }

        void Button(int button, bool down)
        {
            ImGui::GetIO().AddMouseButtonEvent(button, down);
            Frame();
        }

        void Drag(CanvasPoint from, CanvasPoint to, int button)
        {
            MoveTo(from);
            Button(button, true);
            MoveTo(CanvasPoint{ (from.X + to.X) * 0.5f, (from.Y + to.Y) * 0.5f });
            MoveTo(to);
            Button(button, false);
        }

        void Key(ImGuiKey key)
        {
            ImGui::GetIO().AddKeyEvent(key, true);
            Frame();
            ImGui::GetIO().AddKeyEvent(key, false);
            Frame();
        }

        // How much the last frame drew inside this rectangle, without the background grid dots.
        static int32_t DrawnIn(const Rect& area)
        {
            const UiColors colors = MakeEditorTheme().Colors;
            const uint32_t minorDot = WithAlpha(colors.LineWeak, 0.75f);
            const uint32_t majorDot = WithAlpha(colors.LineStrong, 0.45f);
            int32_t count = 0;

            for (const ImDrawVert& vertex : ImGui::FindWindowByName("Canvas")->DrawList->VtxBuffer)
            {
                const bool isDot = vertex.col == minorDot || vertex.col == majorDot;
                count += vertex.pos.x > area.MinX && vertex.pos.x < area.MaxX && vertex.pos.y > area.MinY &&
                                 vertex.pos.y < area.MaxY && !isDot
                             ? 1
                             : 0;
            }

            return count;
        }

        CanvasPoint Pin(size_t node, PinSide side, int32_t index) const
        {
            return PinPosition(nodes[node], side, index);
        }

        template<typename R>
        const R* OnlyRequest() const
        {
            EXPECT_EQ(host.Requests.size(), 1u);

            return host.Requests.empty() ? nullptr : std::get_if<R>(&host.Requests.front());
        }

        std::vector<uint64_t> Selected() const
        {
            std::vector<uint64_t> ids{ canvas.Selection().begin(), canvas.Selection().end() };
            std::ranges::sort(ids);

            return ids;
        }

        ImGuiContext* context{ nullptr };
        std::vector<CanvasNode> nodes;
        std::vector<CanvasWire> wires;
        RecordingHost host;
        NodeCanvas canvas;
    };
}

TEST(CanvasGeometryTests, AZoomKeepsThePointUnderTheMouse)
{
    CanvasView view{ .Origin = { -30.0f, 12.0f }, .Zoom = 0.8f };
    const CanvasPoint area{ 200.0f, 100.0f };
    const CanvasPoint mouse{ 640.0f, 380.0f };
    const CanvasPoint before = view.ToCanvas(mouse, area, 1.5f);

    view.ZoomAt(mouse, 1.7f, area, 1.5f);

    const CanvasPoint after = view.ToCanvas(mouse, area, 1.5f);
    EXPECT_NEAR(view.Zoom, 1.36f, 1e-5f);
    EXPECT_NEAR(after.X, before.X, 1e-3f);
    EXPECT_NEAR(after.Y, before.Y, 1e-3f);
    const CanvasPoint back = view.ToScreen(after, area, 1.5f);
    EXPECT_NEAR(back.X, mouse.X, 1e-2f);
    EXPECT_NEAR(back.Y, mouse.Y, 1e-2f);

    view.ZoomAt(mouse, 1000.0f, area, 1.5f);
    EXPECT_FLOAT_EQ(view.Zoom, CanvasView::k_MaxZoom);
    view.ZoomAt(mouse, 0.00001f, area, 1.5f);
    EXPECT_FLOAT_EQ(view.Zoom, CanvasView::k_MinZoom);
}

TEST(CanvasGeometryTests, AFitCentersTheContentAndDoesNotEnlargeIt)
{
    CanvasView view;
    const CanvasPoint area{ 10.0f, 20.0f };
    const Rect large{ 100.0f, 100.0f, 2100.0f, 1100.0f };
    view.Fit(large, 800.0f, 600.0f, 50.0f, 1.0f);

    const Rect shown = view.ToScreen(large, area, 1.0f);
    EXPECT_NEAR(shown.MinX - 10.0f, 810.0f - shown.MaxX, 0.01f);
    EXPECT_NEAR(shown.MinY - 20.0f, 620.0f - shown.MaxY, 0.01f);
    EXPECT_GE(shown.MinX, 10.0f);
    EXPECT_NEAR(view.Zoom, 800.0f / 2100.0f, 1e-5f);

    view.Fit(Rect{ 0.0f, 0.0f, 10.0f, 10.0f }, 800.0f, 600.0f, 50.0f, 1.0f);
    EXPECT_FLOAT_EQ(view.Zoom, 1.0f);
}

TEST(CanvasGeometryTests, APictureMakesRoomAboveThePins)
{
    CanvasNode node = AddNode(1, { 0.0f, 0.0f });
    const float pinWithout = PinPosition(node, PinSide::Input, 0).Y;
    node.Picture = CanvasPicture{ .Aspect = 2.0f };
    const Rect picture = PictureBounds(node);

    EXPECT_NEAR(picture.Width() / picture.Height(), 2.0f, 1e-4f);
    EXPECT_GT(PinPosition(node, PinSide::Input, 0).Y, picture.MaxY);
    EXPECT_GT(PinPosition(node, PinSide::Input, 0).Y, pinWithout);
    EXPECT_LT(PinPosition(node, PinSide::Input, 1).Y, NodeBounds(node).MaxY);
    EXPECT_FLOAT_EQ(PinPosition(node, PinSide::Output, 0).X, NodeBounds(node).MaxX);
}

TEST(CanvasGeometryTests, TheTopNodeWinsAndHidesThePinsBelow)
{
    const CanvasNode below = AddNode(1, { 100.0f, 100.0f });
    const CanvasPoint pin = PinPosition(below, PinSide::Output, 0);
    const std::array open{ below, SourceNode(2, { 600.0f, 600.0f }) };
    const std::array covered{ below, SourceNode(2, { pin.X - 40.0f, pin.Y - 14.0f }) };

    EXPECT_EQ(PinAt(open, pin, 8.0f), (PinRef{ .Node = 1, .Side = PinSide::Output, .Index = 0 }));
    EXPECT_FALSE(PinAt(covered, pin, 8.0f).has_value());
    EXPECT_EQ(NodeAt(covered, pin)->Id, 2u);
    EXPECT_FALSE(PinAt(open, CanvasPoint{ pin.X + 9.0f, pin.Y }, 8.0f).has_value());
}

TEST_F(NodeCanvasTest, ADragFromAnOutputToAnInputAsksForAWire)
{
    Drag(Pin(0, PinSide::Output, 0), Pin(2, PinSide::Input, 1), 0);

    const ConnectRequest* const request = OnlyRequest<ConnectRequest>();
    ASSERT_NE(request, nullptr);
    EXPECT_EQ(request->Wire, (CanvasWire{ 1, 0, 3, 1 }));
    EXPECT_FALSE(request->Replaces.has_value());
    EXPECT_FALSE(canvas.IsDragging());
}

TEST_F(NodeCanvasTest, ADragFromAnInputToAnOutputMakesTheSameWire)
{
    Drag(Pin(2, PinSide::Input, 0), Pin(1, PinSide::Output, 0), 0);

    const ConnectRequest* const request = OnlyRequest<ConnectRequest>();
    ASSERT_NE(request, nullptr);
    EXPECT_EQ(request->Wire, (CanvasWire{ 2, 0, 3, 0 }));
}

TEST_F(NodeCanvasTest, ARefusedWireIsAskedForAndNotMade)
{
    host.Refusal = "a cycle";
    Drag(Pin(0, PinSide::Output, 0), Pin(2, PinSide::Input, 0), 0);

    EXPECT_TRUE(host.Requests.empty());
    ASSERT_TRUE(host.lastAsked.has_value());
    EXPECT_EQ(host.lastAsked->Wire, (CanvasWire{ 1, 0, 3, 0 }));
}

TEST_F(NodeCanvasTest, AWirePulledOffAnInputGoesAwayOrToAnotherInput)
{
    wires = { CanvasWire{ 1, 0, 3, 0 } };
    Drag(Pin(2, PinSide::Input, 0), CanvasPoint{ 300.0f, 500.0f }, 0);
    const DisconnectRequest* const gone = OnlyRequest<DisconnectRequest>();
    ASSERT_NE(gone, nullptr);
    EXPECT_EQ(gone->Wire, wires.front());

    host.Requests.clear();
    Drag(Pin(2, PinSide::Input, 0), Pin(2, PinSide::Input, 1), 0);
    const ConnectRequest* const moved = OnlyRequest<ConnectRequest>();
    ASSERT_NE(moved, nullptr);
    EXPECT_EQ(moved->Wire, (CanvasWire{ 1, 0, 3, 1 }));
    EXPECT_EQ(moved->Replaces, wires.front());

    // back to where it was: nothing to do
    host.Requests.clear();
    MoveTo(Pin(2, PinSide::Input, 0));
    Button(0, true);
    MoveTo(CanvasPoint{ 300.0f, 500.0f });
    MoveTo(Pin(2, PinSide::Input, 0));
    Button(0, false);
    EXPECT_TRUE(host.Requests.empty());
}

TEST_F(NodeCanvasTest, ASelectionMovesInOneRequestAtTheRelease)
{
    const std::array<uint64_t, 2> both{ 1, 3 };
    canvas.Select(both);
    MoveTo(CanvasPoint{ 100.0f, 60.0f });
    Button(0, true);
    MoveTo(CanvasPoint{ 130.0f, 80.0f });
    MoveTo(CanvasPoint{ 160.0f, 95.0f });
    EXPECT_TRUE(host.Requests.empty());
    EXPECT_TRUE(canvas.IsDragging());
    Button(0, false);

    const MoveNodesRequest* const request = OnlyRequest<MoveNodesRequest>();
    ASSERT_NE(request, nullptr);
    ASSERT_EQ(request->Moves.size(), 2u);
    EXPECT_EQ(request->Moves[0].Node, 1u);
    EXPECT_EQ(request->Moves[0].Position, (CanvasPoint{ 110.0f, 85.0f }));
    EXPECT_EQ(request->Moves[1].Position, (CanvasPoint{ 460.0f, 135.0f }));
}

TEST_F(NodeCanvasTest, EscapeCancelsADrag)
{
    MoveTo(CanvasPoint{ 100.0f, 60.0f });
    Button(0, true);
    MoveTo(CanvasPoint{ 200.0f, 200.0f });
    Key(ImGuiKey_Escape);
    EXPECT_FALSE(canvas.IsDragging());
    Button(0, false);
    EXPECT_TRUE(host.Requests.empty());
}

TEST_F(NodeCanvasTest, ClicksAndABoxSelect)
{
    Drag(CanvasPoint{ 100.0f, 60.0f }, CanvasPoint{ 100.0f, 60.0f }, 0);
    EXPECT_EQ(Selected(), (std::vector<uint64_t>{ 1 }));

    ImGui::GetIO().AddKeyEvent(ImGuiMod_Shift, true);
    Drag(CanvasPoint{ 100.0f, 260.0f }, CanvasPoint{ 100.0f, 260.0f }, 0);
    EXPECT_EQ(Selected(), (std::vector<uint64_t>{ 1, 2 }));
    Drag(CanvasPoint{ 100.0f, 60.0f }, CanvasPoint{ 100.0f, 60.0f }, 0);
    EXPECT_EQ(Selected(), (std::vector<uint64_t>{ 2 }));
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Shift, false);

    Drag(CanvasPoint{ 700.0f, 20.0f }, CanvasPoint{ 300.0f, 200.0f }, 0);
    EXPECT_EQ(Selected(), (std::vector<uint64_t>{ 3 }));
    Drag(CanvasPoint{ 800.0f, 600.0f }, CanvasPoint{ 800.0f, 600.0f }, 0);
    EXPECT_TRUE(Selected().empty());
    EXPECT_TRUE(host.Requests.empty());
}

TEST_F(NodeCanvasTest, DeleteAsksForTheSelection)
{
    Drag(CanvasPoint{ 100.0f, 60.0f }, CanvasPoint{ 100.0f, 60.0f }, 0);
    Key(ImGuiKey_Delete);
    const RemoveNodesRequest* const request = OnlyRequest<RemoveNodesRequest>();
    ASSERT_NE(request, nullptr);
    EXPECT_EQ(request->Nodes, (std::vector<uint64_t>{ 1 }));

    // the application removed it, so the canvas forgets it
    nodes.erase(nodes.begin());
    Frame();
    EXPECT_TRUE(Selected().empty());
}

TEST_F(NodeCanvasTest, TheWheelZoomsAndADragPansWithoutAMenu)
{
    MoveTo(CanvasPoint{ 500.0f, 400.0f });
    ImGui::GetIO().AddMouseWheelEvent(0.0f, 2.0f);
    Frame();
    EXPECT_NEAR(canvas.View().Zoom, 1.3225f, 1e-4f);
    const CanvasPoint fixed = canvas.View().ToCanvas(CanvasPoint{ 500.0f, 400.0f }, CanvasPoint{}, 1.0f);
    EXPECT_NEAR(fixed.X, 500.0f, 0.01f);
    EXPECT_NEAR(fixed.Y, 400.0f, 0.01f);

    canvas.SetView(CanvasView{});
    Drag(CanvasPoint{ 600.0f, 500.0f }, CanvasPoint{ 660.0f, 460.0f }, 1);
    EXPECT_NEAR(canvas.View().Origin.X, -60.0f, 0.01f);
    EXPECT_NEAR(canvas.View().Origin.Y, 40.0f, 0.01f);
    EXPECT_TRUE(host.Requests.empty());
}

TEST_F(NodeCanvasTest, ARightClickAsksForAMenu)
{
    Drag(CanvasPoint{ 100.0f, 60.0f }, CanvasPoint{ 100.0f, 60.0f }, 1);
    const MenuRequest* const request = OnlyRequest<MenuRequest>();
    ASSERT_NE(request, nullptr);
    EXPECT_EQ(request->Node, 1u);
    EXPECT_EQ(request->Position, (CanvasPoint{ 100.0f, 60.0f }));
}

TEST(CanvasGeometryTests, AProblemWithoutAPictureHasLinesOfItsOwn)
{
    CanvasNode node = AddNode(1, { 0.0f, 0.0f });
    const float pin = PinPosition(node, PinSide::Input, 0).Y;
    const float bottom = NodeBounds(node).MaxY;
    node.Message = "Connect Left";
    EXPECT_FLOAT_EQ(PinPosition(node, PinSide::Input, 0).Y, pin);

    node.State = CanvasNodeState::Incomplete;
    const Rect message = MessageBounds(node);
    EXPECT_GT(message.Height(), 0.0f);
    EXPECT_FLOAT_EQ(PinPosition(node, PinSide::Input, 0).Y, pin + message.Height());
    EXPECT_FLOAT_EQ(NodeBounds(node).MaxY, bottom + message.Height());

    // over a picture it needs no room
    node.Picture = CanvasPicture{};
    const Rect picture = PictureBounds(node);
    EXPECT_GE(MessageBounds(node).MinY, picture.MinY);
    EXPECT_LE(MessageBounds(node).MaxY, picture.MaxY);
}

TEST_F(NodeCanvasTest, AZoomFromOutsideIsMovedIntoTheLimits)
{
    for (const float zoom : { 0.0f, -2.0f, 1000.0f })
    {
        canvas.SetView(CanvasView{ .Origin = {}, .Zoom = zoom });
        EXPECT_GE(canvas.View().Zoom, CanvasView::k_MinZoom);
        EXPECT_LE(canvas.View().Zoom, CanvasView::k_MaxZoom);
    }

    Frame();
}

TEST_F(NodeCanvasTest, ANewWireOnTheEmptyCanvasAsksForAMenu)
{
    const CanvasPoint empty{ 300.0f, 500.0f };
    Drag(Pin(0, PinSide::Output, 0), empty, 0);
    const MenuRequest* const request = OnlyRequest<MenuRequest>();
    ASSERT_NE(request, nullptr);
    EXPECT_EQ(request->Position, empty);
    EXPECT_EQ(request->Node, 0u);
    EXPECT_EQ(request->WireFrom, (PinRef{ .Node = 1, .Side = PinSide::Output, .Index = 0 }));

    // on a node, and on the pin itself, it is a mistake and not a drop
    host.Requests.clear();
    Drag(Pin(0, PinSide::Output, 0), CanvasPoint{ 480.0f, 110.0f }, 0);
    Drag(Pin(0, PinSide::Output, 0), Pin(0, PinSide::Output, 0), 0);
    EXPECT_TRUE(host.Requests.empty());

    Drag(empty, empty, 1);
    const MenuRequest* const click = OnlyRequest<MenuRequest>();
    ASSERT_NE(click, nullptr);
    EXPECT_FALSE(click->WireFrom.has_value());
}

TEST_F(NodeCanvasTest, AMovedNodeDoesNotJumpBackInTheFrameOfTheRelease)
{
    const Rect oldPlace = NodeBounds(nodes[0]);
    const Rect newPlace{ oldPlace.MinX + 200.0f, oldPlace.MinY + 350.0f, oldPlace.MaxX + 200.0f, oldPlace.MaxY + 350.0f };
    ASSERT_GT(DrawnIn(oldPlace), 0);
    ASSERT_EQ(DrawnIn(newPlace), 0);
    const CanvasPoint grip{ oldPlace.MinX + 20.0f, oldPlace.MinY + 8.0f };
    // the last frame is the one of the release, and the nodes still have their old positions
    Drag(grip, { grip.X + 200.0f, grip.Y + 350.0f }, 0);
    ASSERT_NE(OnlyRequest<MoveNodesRequest>(), nullptr);
    EXPECT_EQ(DrawnIn(oldPlace), 0);
    EXPECT_GT(DrawnIn(newPlace), 0);
    EXPECT_FALSE(canvas.IsDragging());

    // the application did not make the move, so the canvas shows what it describes
    Frame();
    EXPECT_GT(DrawnIn(oldPlace), 0);
    EXPECT_EQ(DrawnIn(newPlace), 0);
}

TEST_F(NodeCanvasTest, ADroppedWireStaysInTheFrameOfTheRelease)
{
    const CanvasPoint from = Pin(0, PinSide::Output, 0);
    const CanvasPoint to = Pin(2, PinSide::Input, 0);
    // the middle of the wire, where no node is
    const Rect middle{ from.X + 20.0f, 0.0f, to.X - 20.0f, 700.0f };
    ASSERT_EQ(DrawnIn(middle), 0);
    Drag(from, to, 0);
    ASSERT_NE(OnlyRequest<ConnectRequest>(), nullptr);
    EXPECT_GT(DrawnIn(middle), 0);
    Frame();
    EXPECT_EQ(DrawnIn(middle), 0);
}

TEST_F(NodeCanvasTest, PreviewImagesBatchIntoOneDrawCall)
{
    const std::array<CanvasPin, 1> outPins{ CanvasPin{ .Name = "Field", .Color = "Field2D" } };
    nodes.clear();

    for (uint64_t index = 1u; index <= 10u; ++index)
    {
        nodes.push_back(CanvasNode
        {
            .Id = index,
            .Title = "Noise",
            .Position = { static_cast<float>((index - 1u) % 5u) * 200.0f,
                          static_cast<float>((index - 1u) / 5u) * 240.0f },
            .Outputs = outPins,
            .Picture = CanvasPicture{ .Texture = 42u, .Uv = { 0.0f, 0.0f, 0.25f, 0.25f }, .Aspect = 1.0f },
        });
    }

    Frame();

    const ImDrawData* const drawData = ImGui::GetDrawData();
    ASSERT_NE(drawData, nullptr);
    int32_t previewCommands = 0;

    for (const ImDrawList* const list : drawData->CmdLists)
    {
        for (const ImDrawCmd& cmd : list->CmdBuffer)
        {
            if (cmd.TexRef._TexData == nullptr && cmd.TexRef._TexID == static_cast<ImTextureID>(42u))
            {
                ++previewCommands;
            }
        }
    }

    EXPECT_EQ(previewCommands, 1);
}

TEST_F(NodeCanvasTest, TrackpadScrollModePansIn2DAndPinchesToZoom)
{
    canvas.SetScrollMode(CanvasScrollMode::Trackpad);
    EXPECT_EQ(canvas.ScrollMode(), CanvasScrollMode::Trackpad);
    MoveTo(CanvasPoint{ 400.0f, 300.0f });
    const CanvasView before = canvas.View();

    // Two-finger 2D scroll pans Origin without changing zoom.
    ImGui::GetIO().AddMouseWheelEvent(0.5f, -0.5f);
    Frame();
    EXPECT_FLOAT_EQ(canvas.View().Zoom, before.Zoom);
    EXPECT_LT(canvas.View().Origin.X, before.Origin.X);
    EXPECT_GT(canvas.View().Origin.Y, before.Origin.Y);

    // Precision touchpad pinch (Ctrl + MouseWheel) zooms.
    const float zoomBeforePinch = canvas.View().Zoom;
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, true);
    ImGui::GetIO().AddMouseWheelEvent(0.0f, 1.0f);
    Frame();
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, false);
    EXPECT_GT(canvas.View().Zoom, zoomBeforePinch);
}
