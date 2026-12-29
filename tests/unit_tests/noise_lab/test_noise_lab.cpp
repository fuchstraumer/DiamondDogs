#include "CanvasGeometry.hpp"
#include "EditProposal.hpp"
#include "GraphDocument.hpp"
#include "InspectorPanel.hpp"
#include "KindRegistry.hpp"
#include "NodeInsert.hpp"
#include "NoiseKinds.hpp"
#include "ParameterEdits.hpp"
#include "ParamsBox.hpp"
#include "PointLists.hpp"
#include "UiFrame.hpp"
#include "UiTheme.hpp"
#include "test_document_kinds.hpp"
#include "imgui.h"
#include <gtest/gtest.h>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace
{
    using dd::ui::CommitKind;
    using dd::ui::EditProposal;
    using graphdoc::NodeId;

    cc::ParamsBox KeepParams(const cc::ParamsBox& node_params, const cc::ParamsBox&)
    {
        return node_params;
    }

    void KeepEdit(const cc::ParamsBox&, cc::ParamsBox&)
    {
    }

    cc::KindRegistry MakeKinds()
    {
        cc::KindRegistry kinds;
        doctest::RegisterDocumentKinds(kinds);
        kinds.Freeze();

        return kinds;
    }

    // The settings of the document are ScaleParams, and no kind reads them.
    class NoiseLabTest : public ::testing::Test
    {
    protected:
        NoiseLabTest() :
            kinds{ MakeKinds() },
            document{ kinds, graphdoc::GraphSettings{ .Value = cc::ParamsBox::Make(doctest::ScaleParams{}),
                                                      .Apply = &KeepParams } },
            edits{ document, &KeepEdit }
        {
        }

        NodeId Add(std::string_view kind)
        {
            return *document.AddNode(kind, {});
        }

        cc::KindId Kind(std::string_view name) const
        {
            return *kinds.Find(name);
        }

        int32_t FactorOf(NodeId node) const
        {
            return document.Find(node)->Params.As<doctest::ScaleParams>()->Factor;
        }

        void Apply(uint64_t target, int64_t factor, CommitKind commit, bool is_held)
        {
            const EditProposal proposal{ .TargetId = target, .Path = "Factor", .Commit = commit, .Value = factor };
            edits.Apply(std::span{ &proposal, 1u }, is_held);
        }

        cc::KindRegistry kinds;
        graphdoc::GraphDocument document;
        noise_lab::ParameterEdits edits;
    };
}

TEST_F(NoiseLabTest, ADragIsOneUndoStep)
{
    const NodeId node = Add("doc.Scale");

    for (int64_t factor = 3; factor < 9; ++factor)
    {
        Apply(node.Value, factor, CommitKind::Preview, true);
        EXPECT_EQ(FactorOf(node), factor);
        EXPECT_TRUE(document.IsStepOpen());
    }

    // a frame of the drag in which the mouse did not move
    edits.Apply({}, true);
    EXPECT_TRUE(document.IsStepOpen());
    Apply(node.Value, 9, CommitKind::Commit, false);
    EXPECT_FALSE(document.IsStepOpen());
    EXPECT_EQ(FactorOf(node), 9);
    EXPECT_TRUE(document.Undo());
    EXPECT_EQ(FactorOf(node), 2);
    EXPECT_TRUE(document.Redo());
    EXPECT_EQ(FactorOf(node), 9);
}

TEST_F(NoiseLabTest, AStepWithoutItsCommitClosesWhenNothingIsHeld)
{
    const NodeId node = Add("doc.Scale");
    Apply(node.Value, 5, CommitKind::Preview, true);
    // the author selected another node, so the control is gone and sends no commit
    edits.Apply({}, false);
    EXPECT_FALSE(document.IsStepOpen());
    EXPECT_TRUE(document.Undo());
    EXPECT_EQ(FactorOf(node), 2);
}

TEST_F(NoiseLabTest, EachTargetHasItsOwnStep)
{
    const NodeId first = Add("doc.Scale");
    const NodeId second = Add("doc.Scale");
    Apply(first.Value, 5, CommitKind::Preview, true);
    Apply(second.Value, 6, CommitKind::Preview, true);
    Apply(noise_lab::ParameterEdits::k_SettingsTarget, 7, CommitKind::Commit, false);

    EXPECT_EQ(document.Settings().As<doctest::ScaleParams>()->Factor, 7);
    EXPECT_TRUE(document.Undo());
    EXPECT_EQ(document.Settings().As<doctest::ScaleParams>()->Factor, 2);
    EXPECT_EQ(FactorOf(second), 6);
    EXPECT_TRUE(document.Undo());
    EXPECT_EQ(FactorOf(second), 2);
    EXPECT_EQ(FactorOf(first), 5);
}

TEST_F(NoiseLabTest, ARefusedEditAndAGoneNodeChangeNothing)
{
    const NodeId node = Add("doc.Scale");
    const uint64_t before = document.Revision();
    const EditProposal wrong{ .TargetId = node.Value, .Path = "NoSuchField", .Commit = CommitKind::Commit,
                              .Value = int64_t{ 1 } };
    edits.Apply(std::span{ &wrong, 1u }, false);
    Apply(node.Value + 1u, 4, CommitKind::Commit, false);
    EXPECT_EQ(document.Revision(), before);
    EXPECT_FALSE(document.IsStepOpen());
}

TEST_F(NoiseLabTest, NullRepairCallbackAppliesEditsSafely)
{
    noise_lab::ParameterEdits plainEdits{ document, nullptr };
    const NodeId node = Add("doc.Scale");
    const EditProposal proposal{ .TargetId = node.Value, .Path = "Factor", .Commit = CommitKind::Commit,
                                 .Value = int64_t{ 11 } };
    plainEdits.Apply(std::span{ &proposal, 1u }, false);
    EXPECT_EQ(FactorOf(node), 11);
    EXPECT_FALSE(document.IsStepOpen());
}

TEST_F(NoiseLabTest, ANodeGoesToTheLooseWire)
{
    const NodeId source = Add("doc.Split");
    const noise_lab::WireEnd high{ .Node = source, .IsOutput = true, .Index = 0 };
    const noise_lab::WireEnd low{ .Node = source, .IsOutput = true, .Index = 1 };
    EXPECT_EQ(noise_lab::FindFittingPin(document, low, Kind("doc.Mix")), 0);
    // no slot at all, and slots of other types
    EXPECT_FALSE(noise_lab::FindFittingPin(document, low, Kind("doc.Number")).has_value());
    EXPECT_FALSE(noise_lab::FindFittingPin(document, low, Kind("doc.Picky")).has_value());

    const NodeId mix = noise_lab::InsertNode(document, Kind("doc.Mix"), { 10.0f, 20.0f }, low);
    ASSERT_EQ(document.Wires().size(), 1u);
    EXPECT_EQ(document.Wires().front(), (graphdoc::Wire{ source, "Low", mix, "Left" }));
    EXPECT_EQ(document.Find(mix)->Position, (graphdoc::CanvasPosition{ 10.0f, 20.0f }));

    // from the other end: the wire comes out of a slot
    const noise_lab::WireEnd right{ .Node = mix, .IsOutput = false, .Index = 1 };
    EXPECT_EQ(noise_lab::FindFittingPin(document, right, Kind("doc.Split")), 0);
    const NodeId number = noise_lab::InsertNode(document, Kind("doc.Number"), {}, right);
    ASSERT_EQ(document.Wires().size(), 2u);
    EXPECT_EQ(document.Wires().back(), (graphdoc::Wire{ number, "Value", mix, "Right" }));

    // the node and its wire are one step
    EXPECT_TRUE(document.Undo());
    EXPECT_EQ(document.Nodes().size(), 2u);
    EXPECT_EQ(document.Wires().size(), 1u);

    ASSERT_EQ(document.RemoveNode(source), graphdoc::EditResult::Success);
    EXPECT_FALSE(noise_lab::FindFittingPin(document, high, Kind("doc.Mix")).has_value());
    const NodeId alone = noise_lab::InsertNode(document, Kind("doc.Mix"), {}, high);
    EXPECT_NE(document.Find(alone), nullptr);
    EXPECT_TRUE(document.Wires().empty());
}

TEST(PointListTests, ANewPointGoesIntoTheWidestGap)
{
    const cc::ParamsBox before = cc::ParamsBox::Make(noise::CurveParams{});
    cc::ParamsBox edited = before;
    const EditProposal grow{ .Path = "Points", .Op = dd::ui::ProposalOp::ResizeSequence, .Commit = CommitKind::Commit,
                             .IntArgument = 5 };
    ASSERT_TRUE(dd::ui::ApplyEditProposal(edited.Type(), edited.MutableData(), grow));
    EXPECT_EQ(before.As<noise::CurveParams>()->Points.size(), 4u);
    noise_lab::PlaceNewPoint(before, edited);

    // the gaps are 0.7, 0.6 and 0.7, and the first of the widest ones wins
    const std::vector<noise::ControlPoint>& points = edited.As<noise::CurveParams>()->Points;
    ASSERT_EQ(points.size(), 5u);
    EXPECT_FLOAT_EQ(points[1].Input, -0.65f);
    EXPECT_FLOAT_EQ(points[1].Output, -0.65f);
    EXPECT_FLOAT_EQ(points[2].Input, -0.3f);
    EXPECT_FLOAT_EQ(points[4].Input, 1.0f);

    const cc::ParamsBox terrace = cc::ParamsBox::Make(noise::TerraceParams{ .Levels = { 0.0f, 0.1f, 1.0f }, .Invert = true });
    cc::ParamsBox grown = terrace;
    const EditProposal add{ .Path = "Levels", .Op = dd::ui::ProposalOp::ResizeSequence, .Commit = CommitKind::Commit,
                            .IntArgument = 4 };
    ASSERT_TRUE(dd::ui::ApplyEditProposal(grown.Type(), grown.MutableData(), add));
    noise_lab::PlaceNewPoint(terrace, grown);
    EXPECT_EQ(grown.As<noise::TerraceParams>()->Levels, (std::vector<float>{ 0.0f, 0.1f, 0.55f, 1.0f }));
    EXPECT_TRUE(grown.As<noise::TerraceParams>()->Invert);

    // every other edit is left alone
    cc::ParamsBox shrunk = terrace;
    const EditProposal remove{ .Path = "Levels", .Op = dd::ui::ProposalOp::ResizeSequence, .Commit = CommitKind::Commit,
                               .IntArgument = 2 };
    ASSERT_TRUE(dd::ui::ApplyEditProposal(shrunk.Type(), shrunk.MutableData(), remove));
    noise_lab::PlaceNewPoint(terrace, shrunk);
    EXPECT_EQ(shrunk.As<noise::TerraceParams>()->Levels, (std::vector<float>{ 0.0f, 0.1f }));
}

namespace
{
    // The panel with an ImGui that has no renderer.
    class InspectorPanelTest : public NoiseLabTest
    {
    protected:
        InspectorPanelTest() : context{ ImGui::CreateContext() }, panel{ document, edits }
        {
            ImGuiIO& io = ImGui::GetIO();
            io.DisplaySize = ImVec2{ 400.0f, 600.0f };
            io.DeltaTime = 1.0f / 60.0f;
            io.IniFilename = nullptr;
            io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        }

        ~InspectorPanelTest() override
        {
            ImGui::DestroyContext(context);
        }

        void Frame()
        {
            const dd::ui::UiTheme theme = dd::ui::MakeEditorTheme();
            const dd::ui::Frame frame{ .Theme = &theme, .Fonts = nullptr, .DataColors = nullptr, .Proposals = nullptr,
                                       .DpiScale = 1.0f, .TimeSeconds = 0.0 };
            ImGui::NewFrame();
            const dd::ui::FrameScope scope{ frame };
            dd::ui::ApplyImGuiTheme(theme);
            ImGui::SetNextWindowPos(ImVec2{ 0.0f, 0.0f });
            ImGui::SetNextWindowSize(ImVec2{ 400.0f, 600.0f });
            ImGui::Begin("Values", nullptr, ImGuiWindowFlags_NoDecoration);
            const dd::ui::CanvasNode shown{ .Id = selection.empty() ? 0u : selection.front(), .Title = "Node" };
            panel.Draw(selection, selection.size() == 1 ? &shown : nullptr);
            ImGui::End();
            ImGui::Render();
        }

        void MoveTo(float x, float y)
        {
            ImGui::GetIO().AddMousePosEvent(x, y);
            Frame();
        }

        void Button(bool down)
        {
            ImGui::GetIO().AddMouseButtonEvent(0, down);
            Frame();
        }

        // Presses on the first row that a drag to the right changes, and holds it.
        bool HoldARow()
        {
            for (float y = 20.0f; y < 300.0f; y += 8.0f)
            {
                MoveTo(250.0f, y);
                Button(true);
                MoveTo(290.0f, y);

                if (document.IsStepOpen())
                {
                    return true;
                }

                Button(false);
            }

            return false;
        }

        ImGuiContext* context{ nullptr };
        noise_lab::InspectorPanel panel;
        std::vector<uint64_t> selection;
    };
}

TEST_F(InspectorPanelTest, ADragInThePanelIsOneStepOfTheSelectedNode)
{
    const NodeId other = Add("doc.Scale");
    const NodeId node = Add("doc.Scale");
    selection = { node.Value };
    ASSERT_TRUE(HoldARow());
    MoveTo(320.0f, ImGui::GetIO().MousePos.y);
    MoveTo(350.0f, ImGui::GetIO().MousePos.y);
    const int32_t held = FactorOf(node);
    EXPECT_GT(held, 2);
    Button(false);
    EXPECT_FALSE(document.IsStepOpen());
    EXPECT_EQ(FactorOf(node), held);
    EXPECT_EQ(FactorOf(other), 2);
    EXPECT_TRUE(document.Undo());
    EXPECT_EQ(FactorOf(node), 2);
}

TEST_F(InspectorPanelTest, AnotherSelectionEndsTheStep)
{
    const NodeId node = Add("doc.Scale");
    const NodeId other = Add("doc.Mix");
    selection = { node.Value };
    ASSERT_TRUE(HoldARow());
    selection = { other.Value };
    Frame();
    Frame();
    EXPECT_FALSE(document.IsStepOpen());
}

TEST_F(InspectorPanelTest, WithoutASelectionItEditsTheSettings)
{
    ASSERT_TRUE(HoldARow());
    Button(false);
    EXPECT_NE(document.Settings().As<doctest::ScaleParams>()->Factor, 2);
    EXPECT_FALSE(document.IsStepOpen());

    // a node that undo took away, and more than one node
    selection = { 77u };
    Frame();
    selection = { 77u, 78u };
    EXPECT_FALSE(HoldARow());
}

TEST_F(InspectorPanelTest, TakingTheFocusAwayCommitsATypedValue)
{
    // LabApp does this for Ctrl+S: the author sees the value, so the file must have it
    const NodeId node = Add("doc.Scale");
    selection = { node.Value };
    Frame();
    bool isTyping = false;

    for (float y = 20.0f; y < 300.0f && !isTyping; y += 8.0f)
    {
        MoveTo(250.0f, y);
        Button(true);
        Button(false);
        Frame();
        isTyping = ImGui::GetIO().WantTextInput;
    }

    ASSERT_TRUE(isTyping);
    ImGui::GetIO().AddInputCharactersUTF8("37");
    Frame();
    Frame();
    ImGui::NewFrame();
    ImGui::SetWindowFocus(nullptr);
    ImGui::EndFrame();
    Frame();
    Frame();
    EXPECT_FALSE(document.IsStepOpen());
    EXPECT_TRUE(FactorOf(node) == 37 || document.Find(node)->Params.As<doctest::ScaleParams>()->Bias == 37);
}
