#include "RuntimePart.hpp"
#include "GraphDocument.hpp"
#include "Ingest.hpp"
#include "KindRegistry.hpp"
#include "RecipeTable.hpp"
#include "test_document_kinds.hpp"
#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <limits>
#include <optional>
#include <string_view>

namespace
{
    using graphdoc::EditResult;
    using graphdoc::NodeId;
    using graphdoc::NodeProblemKind;
    using ::testing::ElementsAre;

    class RuntimePartTest : public ::testing::Test
    {
    protected:
        RuntimePartTest()
        {
            doctest::RegisterDocumentKinds(registry);
            document.emplace(registry);
        }

        NodeId Add(std::string_view kind)
        {
            return document->AddNode(kind, {}).value();
        }

        void Connect(NodeId from, NodeId to, std::string_view slot)
        {
            ASSERT_EQ(document->Connect({ from, "Value", to, slot }), EditResult::Success);
        }

        cc::KindRegistry registry;
        std::optional<graphdoc::GraphDocument> document;
    };
}

TEST_F(RuntimePartTest, ALooseNodeDoesNotStopTheOthers)
{
    const NodeId number = Add("doc.Number");
    const NodeId loose = Add("doc.Mix");
    const NodeId scale = Add("doc.Scale");
    Connect(number, scale, "Source");
    const graphdoc::RuntimePart part = graphdoc::ExtractRuntimePart(*document);

    EXPECT_THAT(part.Nodes, ElementsAre(number, scale));
    ASSERT_EQ(part.Graph.Edges.size(), 1u);
    EXPECT_EQ(part.Graph.Edges[0].FromNode, 0u);
    EXPECT_EQ(part.Graph.Edges[0].ToNode, 1u);

    ASSERT_EQ(part.Problems.size(), 2u);
    EXPECT_EQ(part.Problems[0].Node, loose);
    EXPECT_EQ(part.Problems[0].Kind, NodeProblemKind::OpenSlot);
    EXPECT_EQ(part.Problems[0].Where, "Left");
    EXPECT_EQ(part.Problems[1].Where, "Right");

    cc::RecipeTable recipes;
    EXPECT_TRUE(cc::Ingest(part.Graph, registry, recipes).has_value());
}

TEST_F(RuntimePartTest, AllBelowAnIncompleteNodeNamesTheNodeToFix)
{
    const NodeId open = Add("doc.Scale");
    const NodeId middle = Add("doc.Scale");
    const NodeId last = Add("doc.Extend");
    const NodeId number = Add("doc.Number");
    Connect(open, middle, "Source");
    Connect(number, last, "Base");
    Connect(middle, last, "Extra");
    const graphdoc::RuntimePart part = graphdoc::ExtractRuntimePart(*document);

    EXPECT_THAT(part.Nodes, ElementsAre(number));
    ASSERT_EQ(part.Problems.size(), 3u);
    EXPECT_EQ(part.Problems[0].Kind, NodeProblemKind::OpenSlot);
    EXPECT_EQ(part.Problems[1].Kind, NodeProblemKind::InputNotComplete);
    EXPECT_EQ(part.Problems[1].Cause, open);
    EXPECT_EQ(part.Problems[2].Node, last);
    EXPECT_EQ(part.Problems[2].Where, "Extra");
    EXPECT_EQ(part.Problems[2].Cause, open);
}

TEST_F(RuntimePartTest, AnOptionalSlotCanStayOpen)
{
    const NodeId number = Add("doc.Number");
    const NodeId extend = Add("doc.Extend");
    Connect(number, extend, "Base");
    const graphdoc::RuntimePart part = graphdoc::ExtractRuntimePart(*document);

    EXPECT_THAT(part.Nodes, ElementsAre(number, extend));
    EXPECT_TRUE(part.Problems.empty());
}

TEST_F(RuntimePartTest, ANaNIsAProblemOfItsNode)
{
    const NodeId number = Add("doc.Number");
    const float nan = std::numeric_limits<float>::quiet_NaN();
    ASSERT_EQ(document->SetParams(number, cc::ParamsBox::Make(doctest::NumberParams{ .Value = 1, .Scale = nan })),
              EditResult::Success);
    const graphdoc::RuntimePart part = graphdoc::ExtractRuntimePart(*document);

    EXPECT_TRUE(part.Nodes.empty());
    ASSERT_EQ(part.Problems.size(), 1u);
    EXPECT_EQ(part.Problems[0].Kind, NodeProblemKind::NaNParameter);
    EXPECT_EQ(part.Problems[0].Where, "Scale");
}

TEST_F(RuntimePartTest, AnEmptyDocumentHasAnEmptyPart)
{
    const graphdoc::RuntimePart part = graphdoc::ExtractRuntimePart(*document);

    EXPECT_TRUE(part.Nodes.empty());
    EXPECT_TRUE(part.Problems.empty());
}
