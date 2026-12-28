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
