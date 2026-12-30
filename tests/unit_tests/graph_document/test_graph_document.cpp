#include "GraphDocument.hpp"
#include "RuntimePart.hpp"
#include "KindRegistry.hpp"
#include "test_document_kinds.hpp"
#include <gtest/gtest.h>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace
{
    using graphdoc::EditResult;
    using graphdoc::NodeId;

    class GraphDocumentTest : public ::testing::Test
    {
    protected:
        GraphDocumentTest()
        {
            doctest::RegisterDocumentKinds(registry);
            document.emplace(registry);
        }

        NodeId Add(std::string_view kind)
        {
            const std::expected<NodeId, EditResult> node = document->AddNode(kind, {});
            EXPECT_TRUE(node.has_value());

            return node.value_or(NodeId{});
        }

        EditResult Connect(NodeId from, NodeId to, std::string_view slot)
        {
            return document->Connect({ .From = from, .Output = "Value", .To = to, .Slot = slot });
        }

        cc::KindRegistry registry;
        std::optional<graphdoc::GraphDocument> document;
    };
}

TEST_F(GraphDocumentTest, ANewNodeHasTheDefaultsOfItsKind)
{
    const NodeId node = Add("doc.Scale");
    const doctest::ScaleParams* const params = document->Find(node)->Params.As<doctest::ScaleParams>();

    ASSERT_NE(params, nullptr);
    EXPECT_EQ(params->Factor, 2);
    EXPECT_EQ(params->Bias, 1);
    EXPECT_EQ(document->AddNode("doc.Nothing", {}).error(), EditResult::UnknownKind);
}

TEST_F(GraphDocumentTest, AWireThatIsNotValidIsRefusedAndChangesNothing)
{
    const NodeId number = Add("doc.Number");
    const NodeId scale = Add("doc.Scale");
    const NodeId picky = Add("doc.Picky");
    const uint64_t revision = document->Revision();

    EXPECT_EQ(Connect(NodeId{ 99 }, scale, "Source"), EditResult::UnknownNode);
    EXPECT_EQ(Connect(number, NodeId{ 99 }, "Source"), EditResult::UnknownNode);
    EXPECT_EQ(Connect(number, scale, "Left"), EditResult::UnknownSlot);
    EXPECT_EQ(document->Connect({ number, "High", scale, "Source" }), EditResult::UnknownOutput);
    EXPECT_EQ(Connect(number, picky, "Text"), EditResult::PayloadsDiffer);
    EXPECT_EQ(Connect(number, picky, "Image"), EditResult::ArtifactsDiffer);
    EXPECT_EQ(document->Disconnect(scale, "Source"), EditResult::NoSuchWire);
    EXPECT_EQ(document->SetParams(number, cc::ParamsBox::Make(doctest::ScaleParams{})), EditResult::WrongParamsType);
    EXPECT_EQ(document->Revision(), revision);
    EXPECT_TRUE(document->Wires().empty());
}

TEST_F(GraphDocumentTest, AWireThatWouldMakeACycleIsRefused)
{
    const NodeId first = Add("doc.Scale");
    const NodeId second = Add("doc.Mix");
    const NodeId third = Add("doc.Scale");
    ASSERT_EQ(Connect(first, second, "Right"), EditResult::Success);
    ASSERT_EQ(Connect(second, third, "Source"), EditResult::Success);

    EXPECT_EQ(Connect(third, first, "Source"), EditResult::WouldMakeCycle);
    EXPECT_EQ(Connect(first, first, "Source"), EditResult::WouldMakeCycle);
    EXPECT_EQ(document->CheckWire({ first, "Value", second, "Left" }), EditResult::Success);
    EXPECT_EQ(document->Wires().size(), 2u);
}

TEST_F(GraphDocumentTest, ANewWireReplacesTheOneInItsSlot)
{
    const NodeId first = Add("doc.Number");
    const NodeId second = Add("doc.Number");
    const NodeId scale = Add("doc.Scale");
    ASSERT_EQ(Connect(first, scale, "Source"), EditResult::Success);
    ASSERT_EQ(Connect(second, scale, "Source"), EditResult::Success);

    ASSERT_EQ(document->Wires().size(), 1u);
    EXPECT_EQ(document->Wires().front().From, second);

    ASSERT_TRUE(document->Undo());
    ASSERT_EQ(document->Wires().size(), 1u);
    EXPECT_EQ(document->Wires().front().From, first);
}

TEST_F(GraphDocumentTest, AWireKeepsNoNameOfTheCaller)
{
    const NodeId number = Add("doc.Number");
    const NodeId scale = Add("doc.Scale");

    {
        std::string output = "Value";
        std::string slot = "Source";
        ASSERT_EQ(document->Connect({ number, output, scale, slot }), EditResult::Success);
        output.assign("xxxxx");
        slot.assign("yyyyyy");
    }

    EXPECT_EQ(document->Wires().front().Output, "Value");
    EXPECT_EQ(document->Wires().front().Slot, "Source");
}

TEST_F(GraphDocumentTest, AnUndoneRemovalBringsBackTheNodeItsWiresAndItsId)
{
    const NodeId number = Add("doc.Number");
    const NodeId scale = Add("doc.Scale");
    const NodeId last = Add("doc.Scale");
    ASSERT_EQ(Connect(number, scale, "Source"), EditResult::Success);
    ASSERT_EQ(Connect(scale, last, "Source"), EditResult::Success);

    ASSERT_EQ(document->RemoveNode(scale), EditResult::Success);
    EXPECT_TRUE(document->Wires().empty());
    ASSERT_TRUE(document->Undo());
    EXPECT_NE(document->Find(scale), nullptr);
    EXPECT_EQ(document->Wires().size(), 2u);

    ASSERT_TRUE(document->Redo());
    EXPECT_EQ(document->Find(scale), nullptr);
    EXPECT_GT(Add("doc.Number").Value, last.Value);
}

TEST_F(GraphDocumentTest, AnEditAfterAnUndoForgetsTheRedo)
{
    Add("doc.Number");
    Add("doc.Number");
    ASSERT_TRUE(document->Undo());
    ASSERT_TRUE(document->CanRedo());
    Add("doc.Scale");

    EXPECT_FALSE(document->CanRedo());
    EXPECT_FALSE(document->Redo());
}

TEST_F(GraphDocumentTest, ADragIsOneUndoStep)
{
    const NodeId number = Add("doc.Number");
    document->BeginStep();

    for (int32_t value = 2; value < 50; ++value)
    {
        const doctest::NumberParams params{ .Value = value };
        ASSERT_EQ(document->SetParams(number, cc::ParamsBox::Make(params)), EditResult::Success);
        EXPECT_FALSE(document->Undo());
    }

    document->EndStep();
    ASSERT_TRUE(document->Undo());
    EXPECT_EQ(document->Find(number)->Params.As<doctest::NumberParams>()->Value, 1);
    ASSERT_TRUE(document->Redo());
    EXPECT_EQ(document->Find(number)->Params.As<doctest::NumberParams>()->Value, 49);
}

TEST_F(GraphDocumentTest, ACancelledStepLeavesNoTraceAndKeepsTheRedo)
{
    const NodeId number = Add("doc.Number");
    Add("doc.Scale");
    ASSERT_TRUE(document->Undo());

    document->BeginStep();
    ASSERT_EQ(document->RemoveNode(number), EditResult::Success);
    const uint64_t revision = document->GraphRevision();
    document->CancelStep();

    EXPECT_NE(document->Find(number), nullptr);
    EXPECT_GT(document->GraphRevision(), revision);
    EXPECT_TRUE(document->Redo());
    EXPECT_EQ(document->Nodes().size(), 2u);
}

TEST_F(GraphDocumentTest, AnEditThatChangesNothingIsNoStep)
{
    const NodeId number = Add("doc.Number");
    const NodeId scale = Add("doc.Scale");
    ASSERT_EQ(Connect(number, scale, "Source"), EditResult::Success);
    const uint64_t revision = document->Revision();

    EXPECT_EQ(document->SetParams(number, cc::ParamsBox::Make(doctest::NumberParams{})), EditResult::Success);
    EXPECT_EQ(document->MoveNode(number, {}), EditResult::Success);
    EXPECT_EQ(Connect(number, scale, "Source"), EditResult::Success);
    document->BeginStep();
    document->EndStep();

    EXPECT_EQ(document->Revision(), revision);
    ASSERT_TRUE(document->Undo());
    EXPECT_TRUE(document->Wires().empty());
}

TEST_F(GraphDocumentTest, AMoveIsAnUndoStepThatTheRuntimeDoesNotHear)
{
    const NodeId number = Add("doc.Number");
    const uint64_t revision = document->Revision();
    const uint64_t graphRevision = document->GraphRevision();
    ASSERT_EQ(document->MoveNode(number, { 4.0f, 5.0f }), EditResult::Success);

    EXPECT_GT(document->Revision(), revision);
    EXPECT_EQ(document->GraphRevision(), graphRevision);
    ASSERT_TRUE(document->Undo());
    EXPECT_EQ(document->Find(number)->Position, graphdoc::CanvasPosition{});
    EXPECT_EQ(document->GraphRevision(), graphRevision);
    ASSERT_TRUE(document->Redo());
    EXPECT_EQ(document->Find(number)->Position, (graphdoc::CanvasPosition{ 4.0f, 5.0f }));
    EXPECT_EQ(document->GraphRevision(), graphRevision);

    document->BeginStep();
    ASSERT_EQ(document->MoveNode(number, { 9.0f, 1.0f }), EditResult::Success);
    ASSERT_EQ(document->MoveNode(number, { 12.0f, 3.0f }), EditResult::Success);
    document->CancelStep();
    EXPECT_EQ(document->Find(number)->Position, (graphdoc::CanvasPosition{ 4.0f, 5.0f }));
    EXPECT_EQ(document->GraphRevision(), graphRevision);
}

TEST_F(GraphDocumentTest, AStepWithAValueAndMovesOfTwoNodesIsUndoneWhole)
{
    const NodeId first = document->AddNode("doc.Number", {}).value();
    const NodeId second = document->AddNode("doc.Number", { 1.0f, 1.0f }).value();
    const uint64_t revisionBefore = document->GraphRevision();

    document->BeginStep();
    ASSERT_EQ(document->SetParams(first, cc::ParamsBox::Make(doctest::NumberParams{ .Value = 77 })), EditResult::Success);
    // the drag of a selection alternates between its nodes
    ASSERT_EQ(document->MoveNode(first, { 2.0f, 0.0f }), EditResult::Success);
    ASSERT_EQ(document->MoveNode(second, { 3.0f, 1.0f }), EditResult::Success);
    ASSERT_EQ(document->MoveNode(first, { 4.0f, 0.0f }), EditResult::Success);
    ASSERT_EQ(document->MoveNode(second, { 5.0f, 1.0f }), EditResult::Success);
    document->EndStep();
    const uint64_t revisionAfter = document->GraphRevision();
    EXPECT_GT(revisionAfter, revisionBefore);

    ASSERT_TRUE(document->Undo());
    EXPECT_EQ(document->Find(first)->Position, graphdoc::CanvasPosition{});
    EXPECT_EQ(document->Find(second)->Position, (graphdoc::CanvasPosition{ 1.0f, 1.0f }));
    EXPECT_NE(document->Find(first)->Params.As<doctest::NumberParams>()->Value, 77);
    // the value changed, so the runtime must hear of the undo although the step ended with a move
    EXPECT_GT(document->GraphRevision(), revisionAfter);

    ASSERT_TRUE(document->Redo());
    EXPECT_EQ(document->Find(first)->Position, (graphdoc::CanvasPosition{ 4.0f, 0.0f }));
    EXPECT_EQ(document->Find(second)->Position, (graphdoc::CanvasPosition{ 5.0f, 1.0f }));
    EXPECT_EQ(document->Find(first)->Params.As<doctest::NumberParams>()->Value, 77);
}
TEST_F(GraphDocumentTest, SettingsReachTheRuntimeAndCanBeUndone)
{
    // the settings give every number node one value, as the area of a noise graph does for its sources
    const auto apply = [](const cc::ParamsBox& node_params, const cc::ParamsBox& settings)
    {
        const doctest::NumberParams* const number = node_params.As<doctest::NumberParams>();

        return number != nullptr ? settings : node_params;
    };
    const auto numbers = [](int32_t value)
    {
        return cc::ParamsBox::Make(doctest::NumberParams{ .Value = value });
    };
    graphdoc::GraphDocument shared{ registry, graphdoc::GraphSettings{ .Value = numbers(5), .Apply = apply } };
    const NodeId number = shared.AddNode("doc.Number", {}).value();
    ASSERT_TRUE(shared.AddNode("doc.Scale", {}).has_value());
    const auto runtimeValue = [&shared]
    {
        return graphdoc::ExtractRuntimePart(shared).Graph.Nodes.front().Params.As<doctest::NumberParams>()->Value;
    };
    EXPECT_EQ(runtimeValue(), 5);
    // the node keeps its own value
    EXPECT_NE(shared.Find(number)->Params.As<doctest::NumberParams>()->Value, 5);

    const uint64_t revision = shared.GraphRevision();
    shared.BeginStep();
    ASSERT_EQ(shared.SetSettings(numbers(6)), EditResult::Success);
    ASSERT_EQ(shared.SetSettings(numbers(7)), EditResult::Success);
    shared.EndStep();
    EXPECT_GT(shared.GraphRevision(), revision);
    EXPECT_EQ(runtimeValue(), 7);
    ASSERT_TRUE(shared.Undo());
    EXPECT_EQ(runtimeValue(), 5);
    ASSERT_TRUE(shared.Redo());
    EXPECT_EQ(runtimeValue(), 7);

    EXPECT_EQ(shared.SetSettings(cc::ParamsBox::Make(doctest::ScaleParams{})), EditResult::WrongParamsType);
    EXPECT_EQ(document->SetSettings(numbers(1)), EditResult::WrongParamsType);
}

TEST_F(GraphDocumentTest, TheUndoListHasALimit)
{
    const NodeId number = Add("doc.Number");

    for (int32_t step = 1; step <= static_cast<int32_t>(graphdoc::k_MaxUndoSteps) + 10; ++step)
    {
        ASSERT_EQ(document->MoveNode(number, { static_cast<float>(step), 0.0f }), EditResult::Success);
    }

    size_t undone = 0;

    while (document->Undo())
    {
        ++undone;
    }

    EXPECT_EQ(undone, graphdoc::k_MaxUndoSteps);
    EXPECT_EQ(document->Find(number)->Position.X, 10.0f);
}

TEST_F(GraphDocumentTest, ReplacedContentKeepsItsIdsAndHasNoHistory)
{
    const NodeId old = Add("doc.Number");
    const uint64_t revision = document->Revision();
    const uint64_t graphRevision = document->GraphRevision();
    graphdoc::GraphDocument other{ registry };
    EXPECT_EQ(other.RestoreNode({ 7 }, "doc.Scale", cc::ParamsBox::Make(doctest::ScaleParams{}), {}), EditResult::Success);
    EXPECT_EQ(other.RestoreNode({ 3 }, "doc.Number", cc::ParamsBox::Make(doctest::NumberParams{}), {}), EditResult::Success);
    document->ReplaceWith(std::move(other));

    EXPECT_EQ(document->Find(old), nullptr);
    ASSERT_EQ(document->Nodes().size(), 2u);
    EXPECT_EQ(document->Nodes().front().Id, NodeId{ 3 });
    EXPECT_FALSE(document->CanUndo());
    EXPECT_FALSE(document->CanRedo());
    // observers compare revisions, so they must not repeat
    EXPECT_GT(document->Revision(), revision);
    EXPECT_GT(document->GraphRevision(), graphRevision);
    EXPECT_EQ(document->Generation(), 1u);
    EXPECT_EQ(Add("doc.Number"), NodeId{ 8 });
}

TEST_F(GraphDocumentTest, ARestoredNodeNeedsAFreeIdAndTheParametersOfItsKind)
{
    const cc::ParamsBox number = cc::ParamsBox::Make(doctest::NumberParams{});
    EXPECT_EQ(document->RestoreNode({ 4 }, "doc.Number", number, {}), EditResult::Success);
    EXPECT_EQ(document->RestoreNode({ 4 }, "doc.Number", number, {}), EditResult::IdNotFree);
    EXPECT_EQ(document->RestoreNode({ 0 }, "doc.Number", number, {}), EditResult::IdNotFree);
    EXPECT_EQ(document->RestoreNode({ graphdoc::k_MaxRestoredId + 1 }, "doc.Number", number, {}), EditResult::IdNotFree);
    EXPECT_EQ(document->RestoreNode({ 5 }, "doc.Scale", number, {}), EditResult::WrongParamsType);
    EXPECT_EQ(document->RestoreNode({ 5 }, "doc.Nothing", number, {}), EditResult::UnknownKind);
    EXPECT_EQ(document->Nodes().size(), 1u);
}
