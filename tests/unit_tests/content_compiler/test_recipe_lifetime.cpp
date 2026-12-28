#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include "test_executor_kinds.hpp"
#include "test_kinds.hpp"
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "Executor.hpp"
#include "ExecutorTypes.hpp"
#include "Ingest.hpp"
#include "KindRegistry.hpp"
#include "ParamsBox.hpp"
#include "RecipeHold.hpp"
#include "RecipeTable.hpp"
#include "async/Scheduler.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

using testing::IsEmpty;
using testing::UnorderedElementsAre;

// The rule: an open graph (IngestResult) keeps its recipes. Every other recipe is freed when no root, no run and no
// cached result needs it.

namespace
{
    constexpr int32_t k_MaxTeardownTicks = 100;

    // Number -> Offset, or the kind that is given in place of Offset
    cc::AuthoredGraph ChainOf(float number, std::string_view kind_name, float delta);

    // Declare every Root and IngestResult after the session.
    class Session
    {
    public:
        Session();
        ~Session();
        Session(const Session&) = delete;
        Session& operator=(const Session&) = delete;

        cc::IngestResult Open(const cc::AuthoredGraph& graph);
        // Shows the recipe, and returns its value.
        float Show(cc::Root& root, cc::RecipeId recipe);
        // Commits the recipe in a root of its own, which is gone at the end.
        void Commit(cc::RecipeId recipe);

        cc::RecipeTable Recipes;
        foundation::Scheduler Scheduler;
        std::unique_ptr<cc::Executor> Executor;

    private:
        cc::KindRegistry registry;
    };
}

TEST(RecipeTableLifetimeTest, FreeUnusedKeepsHeldAndUsedRecipesWithTheirInputs)
{
    const cc::KindRegistry registry = cctest::MakeFrozenExecutorRegistry();
    cc::RecipeTable table;
    std::optional<cc::IngestResult> held = *cc::Ingest(ChainOf(1.0f, cctest::OffsetKind::Name, 1.0f), registry, table);
    const std::vector<cc::RecipeId> used = cc::Ingest(ChainOf(2.0f, cctest::OffsetKind::Name, 1.0f), registry,
                                                      table)->NodeRecipes;
    const std::vector<cc::RecipeId> unused = cc::Ingest(ChainOf(3.0f, cctest::OffsetKind::Name, 1.0f), registry,
                                                        table)->NodeRecipes;
    ASSERT_EQ(table.Count(), 6u);

    // the last recipe of the second chain keeps the first one
    EXPECT_THAT(table.FreeUnused(std::array{ used[1] }), UnorderedElementsAre(unused[0], unused[1]));
    EXPECT_EQ(table.Count(), 4u);
    EXPECT_TRUE(table.IsLive(used[0]));
    EXPECT_FALSE(table.IsLive(unused[0]));

    EXPECT_THAT(table.FreeUnused({}), UnorderedElementsAre(used[0], used[1]));
    EXPECT_EQ(table.Count(), 2u);

    held.reset();
    EXPECT_EQ(table.FreeUnused({}).size(), 2u);
    EXPECT_EQ(table.Count(), 0u);
    EXPECT_THAT(table.LiveRecipes(), IsEmpty());
}

TEST(RecipeTableLifetimeTest, AFreedSlotIsUsedAgainWithAnotherId)
{
    const cc::KindRegistry registry = cctest::MakeFrozenExecutorRegistry();
    cc::RecipeTable table;
    const cc::AuthoredGraph graph = ChainOf(1.0f, cctest::OffsetKind::Name, 1.0f);
    const std::vector<cc::RecipeId> before = cc::Ingest(graph, registry, table)->NodeRecipes;
    const foundation::content::RecipeKey key = table.Get(before[1]).Key;
    table.FreeUnused({});
    EXPECT_FALSE(table.Find(key).has_value());

    const cc::IngestResult again = *cc::Ingest(graph, registry, table);

    EXPECT_EQ(table.SlotCount(), 2u);
    EXPECT_EQ(table.Get(again.NodeRecipes[1]).Key, key);
    EXPECT_EQ(table.Find(key), again.NodeRecipes[1]);
    EXPECT_FALSE(table.IsLive(before[0]));
    EXPECT_FALSE(table.IsLive(before[1]));
}

TEST(RecipeTableLifetimeTest, EachCopyOfAHoldKeepsTheRecipes)
{
    const cc::KindRegistry registry = cctest::MakeFrozenExecutorRegistry();
    cc::RecipeTable table;
    std::optional<cc::IngestResult> first = *cc::Ingest(ChainOf(1.0f, cctest::OffsetKind::Name, 1.0f), registry, table);
    std::optional<cc::IngestResult> copy = first;
    std::optional<cc::IngestResult> moved = std::move(first);
    first.reset();
    moved.reset();
    EXPECT_THAT(table.FreeUnused({}), IsEmpty());

    // an assignment releases what the target held
    *copy = *cc::Ingest(ChainOf(2.0f, cctest::OffsetKind::Name, 1.0f), registry, table);
    EXPECT_EQ(table.FreeUnused({}).size(), 2u);

    const cc::IngestResult& self = *copy;
    *copy = self;
    EXPECT_THAT(table.FreeUnused({}), IsEmpty());
    copy.reset();
    EXPECT_EQ(table.FreeUnused({}).size(), 2u);
}

TEST(RecipeLifetimeTest, ALongScrubKeepsABoundedNumberOfRecipes)
{
    constexpr int32_t k_Steps = 30'000;
    cctest::ResetRuns();
    Session session;
    cc::Root root{ *session.Executor };
    cc::IngestResult open;
    size_t largest = 0;

    for (int32_t step = 0; step < k_Steps; ++step)
    {
        const float value = static_cast<float>(step);
        cc::IngestResult edited = session.Open(ChainOf(value, cctest::OffsetKind::Name, 0.5f));
        ASSERT_EQ(session.Show(root, edited.NodeRecipes[1]), value + 0.5f);
        open = std::move(edited);
        largest = std::max(largest, session.Recipes.Count());
    }

    EXPECT_LE(largest, 4 * cc::k_MinRecipesBeforeFree);
    EXPECT_LE(session.Recipes.SlotCount(), 4 * cc::k_MinRecipesBeforeFree);

    // an undo of a step that is still cached runs nothing
    cctest::ResetRuns();
    const float previous = static_cast<float>(k_Steps - 2);
    open = session.Open(ChainOf(previous, cctest::OffsetKind::Name, 0.5f));
    EXPECT_EQ(session.Show(root, open.NodeRecipes[1]), previous + 0.5f);
    EXPECT_EQ(cctest::Counts().Number, 0);

    // a step that was freed runs again
    open = session.Open(ChainOf(1.0f, cctest::OffsetKind::Name, 0.5f));
    EXPECT_EQ(session.Show(root, open.NodeRecipes[1]), 1.5f);
    EXPECT_EQ(cctest::Counts().Number, 1);
}

TEST(RecipeLifetimeTest, AnOpenGraphKeepsRecipesThatNeverRan)
{
    cctest::ResetRuns();
    Session session;
    const cc::IngestResult open = session.Open(ChainOf(1.0f, cctest::OffsetKind::Name, 1.0f));

    session.Executor->FreeUnusedRecipes();

    cc::Root root{ *session.Executor };
    EXPECT_EQ(session.Show(root, open.NodeRecipes[1]), 2.0f);
}

// The limit on the count of results is for old steps, and a large graph can have more nodes than that.
TEST(RecipeLifetimeTest, AnOpenGraphKeepsMoreResultsThanTheLimitForClosedOnes)
{
    constexpr int32_t k_Nodes = cc::k_MaxResultsOfClosedGraphs + 100;
    cctest::ResetRuns();
    Session session;
    cc::Root root{ *session.Executor };
    cc::AuthoredGraph graph;

    for (int32_t node = 0; node < k_Nodes; ++node)
    {
        cctest::AddNode(graph, cctest::NumberKind::Name,
                        cc::ParamsBox::Make(cctest::NumberParams{ static_cast<float>(node) }));
    }

    const cc::IngestResult open = session.Open(graph);

    for (const cc::RecipeId recipe : open.NodeRecipes)
    {
        session.Show(root, recipe);
    }

    session.Executor->FreeUnusedRecipes();

    EXPECT_EQ(session.Show(root, open.NodeRecipes[0]), 0.0f);
    EXPECT_EQ(cctest::Counts().Number, k_Nodes);
}

TEST(RecipeLifetimeTest, ARunKeepsItsRecipesWhenItsGraphIsClosed)
{
    cctest::ResetRuns();
    Session session;
    cc::Root root{ *session.Executor };
    cc::RecipeId slow;

    {
        const cc::IngestResult open = session.Open(ChainOf(1.0f, cctest::SlowKind::Name, 1.0f));
        slow = open.NodeRecipes[1];
        root.Retarget(slow, cc::Transience::Transient);
        session.Scheduler.Tick();
        root.Clear();
    }

    ASSERT_FALSE(session.Executor->Idle());
    session.Executor->FreeUnusedRecipes();
    ASSERT_TRUE(session.Recipes.IsLive(slow));

    session.Scheduler.Tick();
    ASSERT_TRUE(session.Executor->Idle());
    session.Executor->SetTransientBudget(0);
    session.Executor->FreeUnusedRecipes();
    EXPECT_EQ(session.Recipes.Count(), 0u);
}

TEST(RecipeLifetimeTest, ARootKeepsItsTargetAndWhatItShows)
{
    cctest::ResetRuns();
    Session session;
    cc::Root root{ *session.Executor };
    const cc::RecipeId shown = session.Open(ChainOf(1.0f, cctest::OffsetKind::Name, 1.0f)).NodeRecipes[1];
    EXPECT_EQ(session.Show(root, shown), 2.0f);
    root.Clear();
    session.Executor->SetTransientBudget(0);

    // only the display has it now
    session.Executor->FreeUnusedRecipes();
    EXPECT_TRUE(session.Recipes.IsLive(shown));

    const cc::IngestResult open = session.Open(ChainOf(5.0f, cctest::OffsetKind::Name, 1.0f));
    session.Show(root, open.NodeRecipes[1]);
    session.Executor->FreeUnusedRecipes();
    EXPECT_FALSE(session.Recipes.IsLive(shown));
}

TEST(RecipeLifetimeTest, AFailureIsForgottenWithItsRecipe)
{
    cctest::ResetRuns();
    Session session;
    cc::AuthoredGraph graph;
    cctest::AddNode(graph, cctest::FailKind::Name, cc::ParamsBox::Make(cctest::TagParams{ 7 }));
    cc::FailureId failure;

    {
        cc::Root root{ *session.Executor };
        root.Retarget(session.Open(graph).NodeRecipes[0], cc::Transience::Transient);
        session.Scheduler.Tick();
        failure = root.View().Error.Failure;

        // the graph is closed, and the root still shows the failure
        session.Executor->FreeUnusedRecipes();
        EXPECT_EQ(session.Executor->FailureDiagnostics(failure).size(), 1u);
        EXPECT_TRUE(session.Recipes.IsLive(root.View().Error.Origin));

        // a view can still name the node that failed after it was cleared
        root.Clear();
        session.Executor->FreeUnusedRecipes();
        EXPECT_TRUE(session.Recipes.IsLive(root.View().Error.Origin));
    }

    session.Executor->FreeUnusedRecipes();
    EXPECT_EQ(session.Recipes.Count(), 0u);
    EXPECT_THAT(session.Executor->FailureDiagnostics(failure), IsEmpty());

    // the slot has no failure left for the next recipe
    const cc::IngestResult open = session.Open(ChainOf(1.0f, cctest::OffsetKind::Name, 1.0f));
    cc::Root root{ *session.Executor };
    EXPECT_EQ(session.Show(root, open.NodeRecipes[1]), 2.0f);
    EXPECT_EQ(cctest::Counts().Fail, 1);
}

TEST(CommitLifetimeTest, ACommitLastsAsLongAsItsGraphIsOpen)
{
    cctest::ResetRuns();
    Session session;
    session.Executor->SetTransientBudget(0);
    cc::IngestResult open = session.Open(ChainOf(1.0f, cctest::OffsetKind::Name, 1.0f));
    session.Commit(open.NodeRecipes[1]);
    EXPECT_EQ(session.Executor->PinnedBytes(), 2 * sizeof(float));

    // an edit of the last node: the new graph has the same Number, and the old Offset is in no graph now
    cc::IngestResult edited = session.Open(ChainOf(1.0f, cctest::OffsetKind::Name, 2.0f));
    session.Commit(edited.NodeRecipes[1]);
    open = std::move(edited);
    session.Executor->SetTransientBudget(0);
    EXPECT_EQ(cctest::Counts().Number, 1);
    EXPECT_EQ(session.Executor->PinnedBytes(), 2 * sizeof(float));
    EXPECT_EQ(session.Executor->Artifacts().LiveCount(), 2);

    open = cc::IngestResult{};
    session.Executor->SetTransientBudget(0);
    EXPECT_EQ(session.Executor->PinnedBytes(), 0u);
    EXPECT_EQ(session.Executor->Artifacts().LiveCount(), 0);
}

TEST(CommitLifetimeTest, AResultOfAClosedGraphStaysWithinTheBudget)
{
    cctest::ResetRuns();
    Session session;
    const cc::AuthoredGraph graph = ChainOf(1.0f, cctest::OffsetKind::Name, 1.0f);
    session.Commit(session.Open(graph).NodeRecipes[1]);
    session.Executor->SetTransientBudget(cc::k_DefaultTransientBudgetBytes);
    EXPECT_EQ(session.Executor->PinnedBytes(), 0u);
    EXPECT_EQ(session.Executor->UnusedTransientBytes(), 2 * sizeof(float));

    // there was room, so opening the graph again runs nothing. The old commit is over, and a new one pins again
    const cc::IngestResult again = session.Open(graph);
    session.Commit(again.NodeRecipes[1]);
    EXPECT_EQ(cctest::Counts().Number, 1);
    EXPECT_EQ(session.Executor->UnusedTransientBytes(), 0u);
    EXPECT_EQ(session.Executor->PinnedBytes(), 2 * sizeof(float));
}

TEST(CommitLifetimeTest, ARootOrARunOutlivesTheGraphAndTheCommitEndsAfterIt)
{
    cctest::ResetRuns();
    Session session;
    session.Executor->SetTransientBudget(0);

    {
        cc::Root root{ *session.Executor };
        root.Retarget(session.Open(ChainOf(1.0f, cctest::SlowKind::Name, 1.0f)).NodeRecipes[1],
                      cc::Transience::Committed);
        session.Scheduler.Tick();
        // the graph is closed, and the run is not at its end
        ASSERT_FALSE(session.Executor->Idle());
        session.Scheduler.Tick();
        ASSERT_FALSE(root.View().Stale);
        session.Executor->SetTransientBudget(0);
        EXPECT_EQ(cctest::FloatOf(session.Executor->Artifacts().Get(root.View().Outputs[0])), 2.0f);
    }

    EXPECT_EQ(session.Executor->PinnedBytes(), 0u);
    EXPECT_EQ(session.Executor->Artifacts().LiveCount(), 0);
}

TEST(CommitLifetimeTest, ACommitOfAClosedGraphDoesNotPinTheInputsThatAScrubMade)
{
    cctest::ResetRuns();
    Session session;
    cc::RecipeId target;

    {
        const cc::IngestResult open = session.Open(ChainOf(1.0f, cctest::OffsetKind::Name, 1.0f));
        target = open.NodeRecipes[1];
        cc::Root root{ *session.Executor };
        session.Show(root, target);
    }

    // the executor sees here that the graph is closed, so the commit is the last chance to notice
    session.Executor->SetTransientBudget(cc::k_DefaultTransientBudgetBytes);
    session.Commit(target);
    EXPECT_EQ(session.Executor->PinnedBytes(), 0u);
    session.Executor->SetTransientBudget(0);
    EXPECT_EQ(session.Executor->Artifacts().LiveCount(), 0);
}

TEST(TakeTest, TheMemoryIsMovedOutAndTheRowForgetsIt)
{
    cctest::ResetRuns();
    Session session;
    const cc::IngestResult open = session.Open(ChainOf(1.0f, cctest::OffsetKind::Name, 1.0f));
    cc::Root root{ *session.Executor };
    root.Retarget(open.NodeRecipes[1], cc::Transience::Committed);
    session.Scheduler.Tick();
    const std::byte* const memory = session.Executor->Artifacts().Get(root.View().Outputs[0]).Bytes.data();
    const uint64_t heapBefore = session.Executor->Artifacts().HeapBytes();

    const std::expected<cc::TakenResult, cc::TakeError> taken = root.Take();

    ASSERT_TRUE(taken.has_value());
    ASSERT_EQ(taken->Outputs.size(), 1u);
    EXPECT_EQ(taken->Outputs[0].Bytes.data(), memory);
    EXPECT_EQ(cctest::FloatOf(taken->Outputs[0]), 2.0f);
    EXPECT_EQ(taken->CopiedBytes, 0u);
    // the Number stays, because its graph is open
    EXPECT_EQ(session.Executor->Artifacts().LiveCount(), 1);
    EXPECT_EQ(session.Executor->Artifacts().HeapBytes(), heapBefore - sizeof(float));
    EXPECT_EQ(session.Executor->PinnedBytes(), sizeof(float));
    EXPECT_TRUE(root.View().Outputs.empty());
    EXPECT_EQ(root.View().Target, cc::RecipeId{});
    EXPECT_EQ(root.Take().error(), cc::TakeError::NothingShown);

    // a later want makes it again
    EXPECT_EQ(session.Show(root, open.NodeRecipes[1]), 2.0f);
    EXPECT_EQ(cctest::Counts().Number, 1);
    EXPECT_EQ(cctest::Counts().Offset, 2);
}

TEST(TakeTest, AResultOnTheUnusedListIsMovedToo)
{
    cctest::ResetRuns();
    Session session;
    const cc::IngestResult open = session.Open(ChainOf(1.0f, cctest::OffsetKind::Name, 1.0f));
    cc::Root root{ *session.Executor };
    session.Show(root, open.NodeRecipes[1]);
    // Clear() keeps what the root shows
    root.Clear();
    ASSERT_EQ(session.Executor->UnusedTransientBytes(), 2 * sizeof(float));

    const std::expected<cc::TakenResult, cc::TakeError> taken = root.Take();

    ASSERT_TRUE(taken.has_value());
    EXPECT_EQ(taken->CopiedBytes, 0u);
    EXPECT_EQ(session.Executor->UnusedTransientBytes(), sizeof(float));
}

TEST(TakeTest, AnotherRootKeepsTheResultAndTheCallerGetsACopy)
{
    cctest::ResetRuns();
    Session session;
    const cc::IngestResult open = session.Open(ChainOf(1.0f, cctest::OffsetKind::Name, 1.0f));
    cc::Root taker{ *session.Executor };
    cc::Root viewer{ *session.Executor };
    session.Show(taker, open.NodeRecipes[1]);
    session.Show(viewer, open.NodeRecipes[1]);

    std::expected<cc::TakenResult, cc::TakeError> taken = taker.Take();

    ASSERT_TRUE(taken.has_value());
    EXPECT_EQ(taken->CopiedBytes, sizeof(float));
    taken->Outputs[0].Bytes[0] = std::byte{ 0xFF };
    EXPECT_EQ(cctest::FloatOf(session.Executor->Artifacts().Get(viewer.View().Outputs[0])), 2.0f);

    // the viewer only shows it now, and has no target: it still keeps its memory
    session.Show(taker, open.NodeRecipes[1]);
    viewer.Clear();
    taken = taker.Take();
    EXPECT_EQ(taken->CopiedBytes, sizeof(float));
    EXPECT_EQ(cctest::FloatOf(session.Executor->Artifacts().Get(viewer.View().Outputs[0])), 2.0f);
}

TEST(TakeTest, ANewerRunOfTheSameRecipeKeepsItsResult)
{
    cctest::ResetRuns();
    Session session;
    const cc::IngestResult open = session.Open(ChainOf(1.0f, cctest::OffsetKind::Name, 1.0f));
    cc::Root old{ *session.Executor };
    session.Show(old, open.NodeRecipes[1]);
    old.Clear();
    session.Executor->SetTransientBudget(0);
    session.Executor->SetTransientBudget(cc::k_DefaultTransientBudgetBytes);

    {
        cc::Root root{ *session.Executor };
        session.Show(root, open.NodeRecipes[1]);
    }

    ASSERT_EQ(cctest::Counts().Offset, 2);
    const std::expected<cc::TakenResult, cc::TakeError> taken = old.Take();

    ASSERT_TRUE(taken.has_value());
    EXPECT_EQ(taken->CopiedBytes, 0u);
    session.Show(old, open.NodeRecipes[1]);
    EXPECT_EQ(cctest::Counts().Offset, 2);
}

TEST(TakeTest, ARunThatStillReadsTheResultKeepsIt)
{
    cctest::ResetRuns();
    Session session;
    const cc::IngestResult open = session.Open(ChainOf(1.0f, cctest::SlowKind::Name, 1.0f));
    cc::Root source{ *session.Executor };
    cc::Root reader{ *session.Executor };
    session.Show(source, open.NodeRecipes[0]);
    reader.Retarget(open.NodeRecipes[1], cc::Transience::Transient);
    session.Scheduler.Tick();
    ASSERT_FALSE(session.Executor->Idle());

    const std::expected<cc::TakenResult, cc::TakeError> taken = source.Take();

    ASSERT_TRUE(taken.has_value());
    EXPECT_EQ(taken->CopiedBytes, sizeof(float));
    session.Scheduler.Tick();
    ASSERT_FALSE(reader.View().Stale);
    EXPECT_EQ(cctest::FloatOf(session.Executor->Artifacts().Get(reader.View().Outputs[0])), 2.0f);
}

TEST(TakeTest, TheOldResultCanBeTakenWhileTheNewTargetRuns)
{
    cctest::ResetRuns();
    Session session;
    const cc::IngestResult first = session.Open(ChainOf(1.0f, cctest::OffsetKind::Name, 1.0f));
    const cc::IngestResult second = session.Open(ChainOf(5.0f, cctest::SlowKind::Name, 1.0f));
    cc::Root root{ *session.Executor };
    session.Show(root, first.NodeRecipes[1]);
    root.Retarget(second.NodeRecipes[1], cc::Transience::Transient);
    session.Scheduler.Tick();
    ASSERT_TRUE(root.View().Stale);

    const std::expected<cc::TakenResult, cc::TakeError> taken = root.Take();

    ASSERT_TRUE(taken.has_value());
    EXPECT_EQ(cctest::FloatOf(taken->Outputs[0]), 2.0f);
    EXPECT_EQ(root.View().Target, second.NodeRecipes[1]);
    session.Scheduler.Tick();
    ASSERT_FALSE(root.View().Stale);
    EXPECT_EQ(cctest::FloatOf(session.Executor->Artifacts().Get(root.View().Outputs[0])), 6.0f);
}

TEST(TakeTest, EveryOutputOfAKindIsTaken)
{
    cctest::ResetRuns();
    Session session;
    cc::AuthoredGraph graph;
    cctest::AddNode(graph, cctest::PairKind::Name, cc::ParamsBox::Make(cctest::TagParams{ 3 }));
    const cc::IngestResult open = session.Open(graph);
    cc::Root root{ *session.Executor };
    session.Show(root, open.NodeRecipes[0]);

    const std::expected<cc::TakenResult, cc::TakeError> taken = root.Take();

    ASSERT_TRUE(taken.has_value());
    ASSERT_EQ(taken->Outputs.size(), 2u);
    EXPECT_EQ(cctest::FloatOf(taken->Outputs[0]), 3.0f);
    EXPECT_EQ(cctest::FloatOf(taken->Outputs[1]), 3.5f);
    EXPECT_EQ(session.Executor->Artifacts().LiveCount(), 0);
}

// A recipe can get a smaller id than its inputs, when it gets the slot of a freed one. The rows must cover its inputs
// before the walk starts.
TEST(RecipeLifetimeTest, ARecipeCanHaveASmallerIdThanItsInputs)
{
    constexpr int32_t k_Links = 200;
    cctest::ResetRuns();
    Session session;
    cc::Root root{ *session.Executor };
    cc::IngestResult first = session.Open(ChainOf(100.0f, cctest::OffsetKind::Name, 0.0f));
    session.Show(root, first.NodeRecipes[0]);

    // never wanted, so the executor has no rows for it
    cc::AuthoredGraph graph;
    uint32_t last = cctest::AddNode(graph, cctest::NumberKind::Name, cc::ParamsBox::Make(cctest::NumberParams{ 1.0f }));

    for (int32_t link = 0; link < k_Links; ++link)
    {
        const uint32_t next = cctest::AddNode(graph, cctest::OffsetKind::Name,
                                              cc::ParamsBox::Make(cctest::DeltaParams{ 1.0f }));
        cctest::Connect(graph, last, "Value", next, "Source");
        last = next;
    }

    const cc::IngestResult inputs = session.Open(graph);
    first = cc::IngestResult{};
    session.Executor->FreeUnusedRecipes();

    const uint32_t top = cctest::AddNode(graph, cctest::OffsetKind::Name,
                                         cc::ParamsBox::Make(cctest::DeltaParams{ 0.5f }));
    cctest::Connect(graph, last, "Value", top, "Source");
    const cc::IngestResult open = session.Open(graph);
    ASSERT_LT(open.NodeRecipes[top].Value, open.NodeRecipes[last].Value);

    root.Retarget(open.NodeRecipes[top], cc::Transience::Committed);
    session.Scheduler.Tick();
    ASSERT_EQ(root.View().Shown, open.NodeRecipes[top]);
    EXPECT_EQ(cctest::FloatOf(session.Executor->Artifacts().Get(root.View().Outputs[0])), 201.5f);
}

namespace
{
    cc::AuthoredGraph ChainOf(float number, std::string_view kind_name, float delta)
    {
        cc::AuthoredGraph graph;
        const uint32_t source = cctest::AddNode(graph, cctest::NumberKind::Name,
                                                cc::ParamsBox::Make(cctest::NumberParams{ number }));
        const uint32_t reader = cctest::AddNode(graph, kind_name, cc::ParamsBox::Make(cctest::DeltaParams{ delta }));
        cctest::Connect(graph, source, "Value", reader, "Source");

        return graph;
    }

    Session::Session() : registry{ cctest::MakeFrozenExecutorRegistry() }
    {
        Executor = std::make_unique<cc::Executor>(Scheduler, registry, Recipes);
    }

    Session::~Session()
    {
        Executor->Shutdown();

        for (int32_t tick = 0; tick < k_MaxTeardownTicks && !Executor->Idle(); ++tick)
        {
            Scheduler.Tick();
        }

        // one more, so that the scheduler destroys the coroutines that finished
        Scheduler.Tick();
        Executor.reset();
    }

    cc::IngestResult Session::Open(const cc::AuthoredGraph& graph)
    {
        std::expected<cc::IngestResult, std::vector<cc::Diagnostic>> result = cc::Ingest(graph, registry, Recipes);

        if (!result.has_value())
        {
            ADD_FAILURE() << "the test graph was refused";
            std::abort();
        }

        return std::move(*result);
    }

    void Session::Commit(cc::RecipeId recipe)
    {
        cc::Root root{ *Executor };
        root.Retarget(recipe, cc::Transience::Committed);
        Scheduler.Tick();
        EXPECT_EQ(root.View().Shown, recipe);
    }

    float Session::Show(cc::Root& root, cc::RecipeId recipe)
    {
        root.Retarget(recipe, cc::Transience::Transient);
        Scheduler.Tick();

        if (root.View().Shown != recipe)
        {
            ADD_FAILURE() << "the root does not show its target after one Tick";
            std::abort();
        }

        return cctest::FloatOf(Executor->Artifacts().Get(root.View().Outputs[0]));
    }
}
