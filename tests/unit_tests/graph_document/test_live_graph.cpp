#include "LiveGraph.hpp"
#include "Executor.hpp"
#include "GraphDocument.hpp"
#include "KindRegistry.hpp"
#include "RecipeTable.hpp"
#include "async/Scheduler.hpp"
#include "test_document_kinds.hpp"
#include <gtest/gtest.h>
#include <optional>
#include <utility>
#include <vector>

namespace
{
    using graphdoc::EditResult;
    using graphdoc::NodeId;

    class RefusingBinder final : public graphdoc::GraphBinder
    {
    public:
        std::vector<cc::Diagnostic> Open(const cc::AuthoredGraph& graph, const cc::IngestResult& ingest) override
        {
            ++Calls;
            LastNodeCount = graph.Nodes.size();
            EXPECT_EQ(graph.Nodes.size(), ingest.NodeRecipes.size());

            return Refuses ? std::vector<cc::Diagnostic>(1) : std::vector<cc::Diagnostic>{};
        }

        bool Refuses{ false };
        int32_t Calls{ 0 };
        size_t LastNodeCount{ 0u };
    };

    class LiveGraphTest : public ::testing::Test
    {
    protected:
        LiveGraphTest()
        {
            doctest::RegisterDocumentKinds(registry);
            document.emplace(registry);
            executor.emplace(scheduler, registry, recipes);
            live.emplace(*executor, recipes, &binder);
            number = document->AddNode("doc.Number", {}).value();
            scale = document->AddNode("doc.Scale", {}).value();
            EXPECT_EQ(document->Connect({ number, "Value", scale, "Source" }), EditResult::Success);
        }

        ~LiveGraphTest() override
        {
            live.reset();
            executor->Shutdown();
            TickUntilIdle();
            scheduler.Tick();
        }

        void TickUntilIdle()
        {
            for (int32_t tick = 0; tick < 200 && !executor->Idle(); ++tick)
            {
                scheduler.Tick();
            }

            EXPECT_TRUE(executor->Idle());
        }

        void SetNumber(int32_t value)
        {
            EXPECT_EQ(document->SetParams(number, cc::ParamsBox::Make(doctest::NumberParams{ .Value = value })),
                      EditResult::Success);
        }

        int32_t Shown(NodeId node)
        {
            return doctest::ReadNumber(executor->Artifacts().Get(live->RootOf(node)->View().Outputs.front()));
        }

        cc::KindRegistry registry;
        foundation::Scheduler scheduler;
        cc::RecipeTable recipes;
        std::optional<cc::Executor> executor;
        RefusingBinder binder;
        std::optional<graphdoc::GraphDocument> document;
        std::optional<graphdoc::LiveGraph> live;
        NodeId number;
        NodeId scale;
    };
}

TEST_F(LiveGraphTest, ACommitWithNoOtherChangeKeepsTheResults)
{
    EXPECT_TRUE(live->Update(*document, cc::Transience::Transient).empty());
    TickUntilIdle();
    EXPECT_EQ(executor->PinnedBytes(), 0u);
    const uint64_t runs = executor->RunsStarted();

    EXPECT_TRUE(live->Update(*document, cc::Transience::Committed).empty());
    TickUntilIdle();
    EXPECT_EQ(executor->PinnedBytes(), 2 * sizeof(int32_t));
    EXPECT_EQ(executor->RunsStarted(), runs);
}

TEST_F(LiveGraphTest, TheGraphStaysOpenAfterAnUpdate)
{
    EXPECT_TRUE(live->Update(*document, cc::Transience::Committed).empty());
    TickUntilIdle();
    const cc::RecipeId before = live->RootOf(number)->View().Target;
    EXPECT_TRUE(recipes.IsHeld(before));

    SetNumber(40);
    EXPECT_TRUE(live->Update(*document, cc::Transience::Committed).empty());
    TickUntilIdle();
    EXPECT_TRUE(recipes.IsHeld(live->RootOf(number)->View().Target));
    EXPECT_FALSE(recipes.IsLive(before) && recipes.IsHeld(before));
}

TEST_F(LiveGraphTest, AnUnchangedDocumentIsNotGivenAgain)
{
    EXPECT_TRUE(live->Update(*document, cc::Transience::Transient).empty());
    EXPECT_TRUE(live->Update(*document, cc::Transience::Transient).empty());
    EXPECT_EQ(document->MoveNode(number, { 3.0f, 4.0f }), EditResult::Success);
    EXPECT_TRUE(live->Update(*document, cc::Transience::Transient).empty());

    EXPECT_EQ(binder.Calls, 1);
}

TEST_F(LiveGraphTest, ACancelledDragShowsTheOldValueAgain)
{
    EXPECT_TRUE(live->Update(*document, cc::Transience::Committed).empty());
    TickUntilIdle();
    document->BeginStep();
    SetNumber(40);
    EXPECT_TRUE(live->Update(*document, cc::Transience::Transient).empty());
    TickUntilIdle();
    EXPECT_EQ(Shown(number), 40);

    document->CancelStep();
    EXPECT_TRUE(live->Update(*document, cc::Transience::Committed).empty());
    TickUntilIdle();
    EXPECT_EQ(Shown(number), 1);
    EXPECT_EQ(Shown(scale), doctest::Scaled({}, 1));
}

TEST_F(LiveGraphTest, ARefusedGraphLeavesWhatWasShown)
{
    EXPECT_TRUE(live->Update(*document, cc::Transience::Transient).empty());
    EXPECT_TRUE(live->Refusal().empty());
    TickUntilIdle();
    binder.Refuses = true;
    SetNumber(40);
    const int32_t callsBeforeRefusal = binder.Calls;

    EXPECT_FALSE(live->Update(*document, cc::Transience::Transient).empty());
    EXPECT_FALSE(live->Refusal().empty());
    // Unchanged revision stays quiet on subsequent frames and on release to Committed.
    EXPECT_TRUE(live->Update(*document, cc::Transience::Transient).empty());
    EXPECT_TRUE(live->Update(*document, cc::Transience::Committed).empty());
    EXPECT_EQ(binder.Calls, callsBeforeRefusal + 1);
    EXPECT_FALSE(live->Refusal().empty());
    TickUntilIdle();
    EXPECT_EQ(Shown(number), 1);

    binder.Refuses = false;
    SetNumber(41);
    EXPECT_TRUE(live->Update(*document, cc::Transience::Transient).empty());
    EXPECT_TRUE(live->Refusal().empty());
    TickUntilIdle();
    EXPECT_EQ(Shown(number), 41);
}

TEST_F(LiveGraphTest, EmptyingTheGraphNotifiesTheBinderToReleaseItsProgram)
{
    EXPECT_TRUE(live->Update(*document, cc::Transience::Transient).empty());
    const int32_t callsBeforeClear = binder.Calls;

    ASSERT_EQ(document->RemoveNode(scale), EditResult::Success);
    ASSERT_EQ(document->RemoveNode(number), EditResult::Success);
    EXPECT_TRUE(live->Update(*document, cc::Transience::Committed).empty());

    EXPECT_EQ(binder.Calls, callsBeforeClear + 1);
    EXPECT_EQ(live->RootOf(number), nullptr);
    EXPECT_EQ(live->RootOf(scale), nullptr);
}

TEST_F(LiveGraphTest, ANodeThatIsNotCompleteHasNoRootAndAProblem)
{
    EXPECT_TRUE(live->Update(*document, cc::Transience::Transient).empty());
    EXPECT_NE(live->RootOf(scale), nullptr);
    EXPECT_EQ(document->Disconnect(scale, "Source"), EditResult::Success);
    EXPECT_TRUE(live->Update(*document, cc::Transience::Transient).empty());

    EXPECT_NE(live->RootOf(number), nullptr);
    EXPECT_EQ(live->RootOf(scale), nullptr);
    ASSERT_EQ(live->Problems().size(), 1u);
    EXPECT_EQ(live->Problems()[0].Node, scale);
}

TEST_F(LiveGraphTest, NewContentNeverShowsAResultOfTheOldContent)
{
    EXPECT_TRUE(live->Update(*document, cc::Transience::Committed).empty());
    TickUntilIdle();
    ASSERT_FALSE(live->RootOf(number)->View().Outputs.empty());

    // the same ids, and other nodes
    graphdoc::GraphDocument other{ registry };
    ASSERT_EQ(other.RestoreNode(number, "doc.Number", cc::ParamsBox::Make(doctest::NumberParams{ .Value = 41 }), {}),
              EditResult::Success);
    ASSERT_EQ(other.RestoreNode(scale, "doc.Number", cc::ParamsBox::Make(doctest::NumberParams{ .Value = 43 }), {}),
              EditResult::Success);
    document->ReplaceWith(std::move(other));
    EXPECT_TRUE(live->Update(*document, cc::Transience::Committed).empty());
    EXPECT_TRUE(live->RootOf(number)->View().Outputs.empty());
    EXPECT_TRUE(live->RootOf(scale)->View().Outputs.empty());
    TickUntilIdle();
    EXPECT_EQ(Shown(number), 41);
    EXPECT_EQ(Shown(scale), 43);

    // an edit keeps the old result until the new one is there
    SetNumber(42);
    EXPECT_TRUE(live->Update(*document, cc::Transience::Committed).empty());
    EXPECT_FALSE(live->RootOf(number)->View().Outputs.empty());
}

TEST_F(LiveGraphTest, RefusedNewContentShowsNothing)
{
    EXPECT_TRUE(live->Update(*document, cc::Transience::Committed).empty());
    TickUntilIdle();
    ASSERT_EQ(binder.LastNodeCount, 2u);
    document->ReplaceWith(graphdoc::GraphDocument{ registry });
    binder.Refuses = true;
    EXPECT_FALSE(live->Update(*document, cc::Transience::Committed).empty());
    EXPECT_EQ(live->RootOf(number), nullptr);
    EXPECT_FALSE(live->Refusal().empty());
    EXPECT_EQ(binder.LastNodeCount, 0u);
}
