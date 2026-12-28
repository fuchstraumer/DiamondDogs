#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include "test_executor_kinds.hpp"
#include "test_kinds.hpp"
#include "ContentTypes.hpp"
#include "Executor.hpp"
#include "ExecutorTypes.hpp"
#include "Ingest.hpp"
#include "KindRegistry.hpp"
#include "ParamsBox.hpp"
#include "RecipeTable.hpp"
#include "async/Scheduler.hpp"
#include "async/Task.hpp"
#include "async/Yield.hpp"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <limits>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

using testing::ElementsAre;
using testing::IsEmpty;

namespace
{
    constexpr int32_t k_MaxTeardownTicks = 100;
    constexpr float k_SourceValue = 1.0f;
    constexpr float k_LongAdds = 100.0f;
    constexpr float k_OffsetAdds = 10.0f;
    constexpr float k_LongValue = k_SourceValue + k_LongAdds;

    // What the long kinds do, and what they saw. The fixture resets it.
    struct LongRunControls
    {
        // the run ends with a result on the next step
        bool Finish{ false };
        // false for a run that never looks at the request
        bool LooksAtStop{ true };
        // the Ticks between the step that sees the request and the return
        int32_t TicksToStop{ 0 };
        float Progress{ 0.0f };

        int32_t Runs{ 0 };
        int32_t Stops{ 0 };
        // what a second look at the request said, just before the run returned Stopped
        bool SecondLook{ false };
    };

    LongRunControls g_Controls;

    // Yields once per step until it is told to finish or to stop. The result is the source plus k_LongAdds.
    foundation::Task<cc::KindResult> RunLong(cc::Inputs inputs, cc::Context& context);

    // a long kind that can stop
    struct LongKind
    {
        static constexpr std::string_view Name{ "stoptest.Long" };
        static constexpr uint32_t Version{ 1 };
        static constexpr cc::StopUse StopUsage{ cc::StopUse::StopsEarly };
        using Params = cctest::TagParams;
        static constexpr std::array Slots
        {
            cc::Slot{ "Source", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes },
        };
        static constexpr std::array Outputs
        {
            cc::Output{ "Value", cc::ArtifactKind::CpuBytes },
        };

        static foundation::Task<cc::KindResult> Run(const Params& params, cc::Inputs inputs, cc::Context& context);
    };

    // the same run in a kind that states nothing about stop
    struct PlainKind
    {
        static constexpr std::string_view Name{ "stoptest.Plain" };
        static constexpr uint32_t Version{ 1 };
        using Params = cctest::TagParams;
        static constexpr std::array Slots
        {
            cc::Slot{ "Source", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes },
        };
        static constexpr std::array Outputs
        {
            cc::Output{ "Value", cc::ArtifactKind::CpuBytes },
        };

        static foundation::Task<cc::KindResult> Run(const Params& params, cc::Inputs inputs, cc::Context& context);
    };

    // returns Stopped although nobody asked for it
    struct InventsStopKind
    {
        static constexpr std::string_view Name{ "stoptest.InventsStop" };
        static constexpr uint32_t Version{ 1 };
        static constexpr cc::StopUse StopUsage{ cc::StopUse::StopsEarly };
        using Params = cctest::TagParams;
        static constexpr std::array<cc::Slot, 0> Slots{};
        static constexpr std::array Outputs
        {
            cc::Output{ "Value", cc::ArtifactKind::CpuBytes },
        };

        static foundation::Task<cc::KindResult> Run(const Params& params, cc::Inputs inputs, cc::Context& context);
    };

    // sets its GPU output first, then waits until it is told to stop
    struct LongGpuKind
    {
        static constexpr std::string_view Name{ "stoptest.LongGpu" };
        static constexpr uint32_t Version{ 1 };
        static constexpr cc::StopUse StopUsage{ cc::StopUse::StopsEarly };
        using Params = cctest::TagParams;
        static constexpr std::array<cc::Slot, 0> Slots{};
        static constexpr std::array Outputs
        {
            cc::Output{ "Image", cc::ArtifactKind::GpuImage },
        };

        static foundation::Task<cc::KindResult> Run(const Params& params, cc::Inputs inputs, cc::Context& context);
    };

    struct InvalidStopKind : LongKind
    {
        static constexpr cc::StopUse StopUsage{ cc::StopUse::Invalid };
    };

    static_assert(cc::Kind<LongKind>);
    static_assert(!cc::Kind<InvalidStopKind>);

    class RecordingOwner final : public cc::GpuArtifactOwner
    {
    public:
        void ReleaseGpuArtifact(cc::GpuArtifactId artifact) override
        {
            Released.push_back(artifact.Value);
        }

        void ForgetRecipe(cc::RecipeId) override
        {
        }

        void ReportRunsTo(cc::GpuRunListener*) override
        {
        }

        uint64_t AvailableGpuBytes() const override
        {
            return 0;
        }

        std::vector<uint32_t> Released;
    };

    // Number -> Long -> Offset, and one of each other kind. Nothing that is unused stays in the cache, so a test sees
    // whether a run kept its inputs. Declare every Root after the fixture.
    class StopFixture
    {
    public:
        StopFixture();
        ~StopFixture();
        StopFixture(const StopFixture&) = delete;
        StopFixture& operator=(const StopFixture&) = delete;

        cc::RecipeId Number;
        cc::RecipeId Long;
        cc::RecipeId AfterLong;
        cc::RecipeId Plain;
        cc::RecipeId InventsStop;
        cc::RecipeId LongGpu;
        cc::RecipeId Join;

        RecordingOwner Owner;
        foundation::Scheduler Scheduler;
        std::unique_ptr<cc::Executor> Executor;

    private:
        int32_t batchStandIn{ 0 };
        cc::KindRegistry registry;
        cc::RecipeTable recipes;
        cc::IngestResult openGraph;
    };

    float ShownValue(const StopFixture& fixture, const cc::Root& root);
}

TEST(StopTest, AStoppedRunLeavesNothingAndRunsAgainWhenItIsWanted)
{
    StopFixture fixture;
    cc::Root root{ *fixture.Executor };
    root.Retarget(fixture.Long, cc::Transience::Transient);
    fixture.Scheduler.Tick();
    ASSERT_EQ(g_Controls.Runs, 1);

    root.Clear();
    fixture.Scheduler.Tick();

    EXPECT_EQ(g_Controls.Stops, 1);
    EXPECT_TRUE(fixture.Executor->Idle());
    // the input was released with the run
    EXPECT_EQ(fixture.Executor->Artifacts().LiveCount(), 0);

    g_Controls.Finish = true;
    root.Retarget(fixture.Long, cc::Transience::Transient);
    fixture.Scheduler.Tick();

    EXPECT_EQ(g_Controls.Runs, 2);
    EXPECT_EQ(root.View().Error.Code, cc::ContentErrorCode::Invalid);
    EXPECT_EQ(ShownValue(fixture, root), k_LongValue);
}

TEST(StopTest, ARowThatIsWantedAgainWhileItStopsStartsAgainForItsNewDependent)
{
    StopFixture fixture;
    g_Controls.TicksToStop = 2;
    cc::Root root{ *fixture.Executor };
    root.Retarget(fixture.Long, cc::Transience::Transient);
    fixture.Scheduler.Tick();
    root.Clear();
    // the run sees the request here, and needs two more Ticks
    fixture.Scheduler.Tick();
    ASSERT_FALSE(fixture.Executor->Idle());

    root.Retarget(fixture.AfterLong, cc::Transience::Transient);
    fixture.Scheduler.Tick();
    fixture.Scheduler.Tick();

    EXPECT_EQ(g_Controls.Stops, 1);
    EXPECT_EQ(g_Controls.Runs, 2);
    // a run that has seen the request must keep seeing it, or it would publish half a result
    EXPECT_TRUE(g_Controls.SecondLook);

    g_Controls.Finish = true;
    fixture.Scheduler.Tick();

    EXPECT_TRUE(fixture.Executor->Idle());
    EXPECT_EQ(g_Controls.Runs, 2);
    // the input stayed from the first run to the second
    EXPECT_EQ(cctest::Counts().Number, 1);
    EXPECT_EQ(root.View().Error.Code, cc::ContentErrorCode::Invalid);
    EXPECT_EQ(ShownValue(fixture, root), k_LongValue + k_OffsetAdds);
}

TEST(StopTest, ARequestThatTheRunHasNotSeenIsWithdrawnWhenTheRowIsWantedAgain)
{
    StopFixture fixture;
    cc::Root root{ *fixture.Executor };
    root.Retarget(fixture.Long, cc::Transience::Transient);
    fixture.Scheduler.Tick();

    root.Clear();
    root.Retarget(fixture.Long, cc::Transience::Transient);
    fixture.Scheduler.Tick();
    g_Controls.Finish = true;
    fixture.Scheduler.Tick();

    EXPECT_EQ(g_Controls.Runs, 1);
    EXPECT_EQ(g_Controls.Stops, 0);
    EXPECT_EQ(ShownValue(fixture, root), k_LongValue);
}

TEST(StopTest, AWithdrawnRequestCanBeMadeAgain)
{
    StopFixture fixture;
    cc::Root root{ *fixture.Executor };
    root.Retarget(fixture.Long, cc::Transience::Transient);
    fixture.Scheduler.Tick();

    root.Clear();
    root.Retarget(fixture.Long, cc::Transience::Transient);
    root.Clear();
    fixture.Scheduler.Tick();

    EXPECT_EQ(g_Controls.Stops, 1);
    EXPECT_TRUE(fixture.Executor->Idle());
}

TEST(StopTest, ARunStaysWhileAnotherRootWantsIt)
{
    StopFixture fixture;
    cc::Root first{ *fixture.Executor };
    cc::Root second{ *fixture.Executor };
    first.Retarget(fixture.Long, cc::Transience::Transient);
    second.Retarget(fixture.AfterLong, cc::Transience::Transient);
    fixture.Scheduler.Tick();

    first.Clear();
    fixture.Scheduler.Tick();
    EXPECT_EQ(g_Controls.Stops, 0);

    // the only reason left is the dependent, and it goes with its root
    second.Clear();
    fixture.Scheduler.Tick();
    EXPECT_EQ(g_Controls.Stops, 1);
}

TEST(StopTest, ARunThatDoesNotLookFinishesAndItsResultIsCached)
{
    StopFixture fixture;
    g_Controls.LooksAtStop = false;
    cc::Root root{ *fixture.Executor };
    root.Retarget(fixture.Long, cc::Transience::Committed);
    fixture.Scheduler.Tick();
    root.Clear();
    fixture.Scheduler.Tick();
    g_Controls.Finish = true;
    fixture.Scheduler.Tick();
    ASSERT_TRUE(fixture.Executor->Idle());

    root.Retarget(fixture.Long, cc::Transience::Committed);

    EXPECT_EQ(g_Controls.Runs, 1);
    EXPECT_EQ(ShownValue(fixture, root), k_LongValue);
}

TEST(StopTest, AKindThatStatesNothingIsNeverAskedToStop)
{
    StopFixture fixture;
    cc::Root root{ *fixture.Executor };
    root.Retarget(fixture.Plain, cc::Transience::Committed);
    fixture.Scheduler.Tick();
    root.Clear();
    fixture.Scheduler.Tick();

    EXPECT_EQ(g_Controls.Stops, 0);
    EXPECT_FALSE(fixture.Executor->Idle());

    g_Controls.Finish = true;
    fixture.Scheduler.Tick();
    root.Retarget(fixture.Plain, cc::Transience::Committed);

    EXPECT_EQ(g_Controls.Runs, 1);
    EXPECT_EQ(ShownValue(fixture, root), k_LongValue);
}

TEST(StopTest, StoppedWithNoRequestIsAFailure)
{
    StopFixture fixture;
    cc::Root root{ *fixture.Executor };
    root.Retarget(fixture.InventsStop, cc::Transience::Committed);
    fixture.Scheduler.Tick();

    EXPECT_TRUE(fixture.Executor->Idle());
    EXPECT_EQ(root.View().Error.Code, cc::ContentErrorCode::KindFailed);
    EXPECT_EQ(root.View().State, cc::TargetState::Failed);
}

TEST(StopTest, AStoppedRunGivesItsGpuOutputsBack)
{
    StopFixture fixture;
    cc::Root root{ *fixture.Executor };
    root.Retarget(fixture.LongGpu, cc::Transience::Committed);
    fixture.Scheduler.Tick();
    EXPECT_THAT(fixture.Owner.Released, IsEmpty());

    root.Clear();
    fixture.Scheduler.Tick();

    EXPECT_THAT(fixture.Owner.Released, ElementsAre(1u));
    EXPECT_TRUE(fixture.Executor->Idle());
}

TEST(StopTest, ShutdownEndsALongRunInOneTick)
{
    StopFixture fixture;
    cc::Root root{ *fixture.Executor };
    root.Retarget(fixture.AfterLong, cc::Transience::Committed);
    fixture.Scheduler.Tick();
    ASSERT_FALSE(fixture.Executor->Idle());

    fixture.Executor->Shutdown();
    fixture.Scheduler.Tick();

    EXPECT_TRUE(fixture.Executor->Idle());
}

TEST(ProgressTest, ARootShowsTheStateAndTheProgressOfItsTarget)
{
    StopFixture fixture;
    cc::Root target{ *fixture.Executor };
    cc::Root below{ *fixture.Executor };
    EXPECT_EQ(target.View().State, cc::TargetState::Invalid);

    g_Controls.Progress = 0.25f;
    target.Retarget(fixture.Long, cc::Transience::Transient);
    below.Retarget(fixture.AfterLong, cc::Transience::Transient);
    EXPECT_EQ(target.View().State, cc::TargetState::Waiting);

    fixture.Scheduler.Tick();
    EXPECT_EQ(target.View().State, cc::TargetState::Running);
    EXPECT_EQ(target.View().Progress, 0.25f);
    EXPECT_EQ(below.View().State, cc::TargetState::Waiting);
    EXPECT_EQ(below.View().Progress, 0.0f);

    g_Controls.Finish = true;
    fixture.Scheduler.Tick();
    EXPECT_EQ(target.View().State, cc::TargetState::Succeeded);
    EXPECT_EQ(target.View().Progress, 1.0f);
}

TEST(ProgressTest, ProgressStaysFromZeroToOne)
{
    StopFixture fixture;
    cc::Root root{ *fixture.Executor };
    root.Retarget(fixture.Long, cc::Transience::Transient);

    const auto shownFor = [&](float reported)
    {
        g_Controls.Progress = reported;
        fixture.Scheduler.Tick();

        return root.View().Progress;
    };

    EXPECT_EQ(shownFor(1.5f), 1.0f);
    EXPECT_EQ(shownFor(-0.5f), 0.0f);
    EXPECT_EQ(shownFor(0.5f), 0.5f);
    EXPECT_EQ(shownFor(std::numeric_limits<float>::quiet_NaN()), 0.0f);
}

TEST(ProgressTest, ARootCountsEachUnfinishedRowOnce)
{
    StopFixture fixture;
    cc::Root root{ *fixture.Executor };
    EXPECT_EQ(root.CountUnfinished(), 0);

    // Join reads AfterLong twice: Join, AfterLong, Long and Number
    root.Retarget(fixture.Join, cc::Transience::Transient);
    EXPECT_EQ(root.CountUnfinished(), 4);

    fixture.Scheduler.Tick();
    EXPECT_EQ(root.CountUnfinished(), 3);

    g_Controls.Finish = true;
    fixture.Scheduler.Tick();
    EXPECT_EQ(root.CountUnfinished(), 0);
}

namespace
{
    foundation::Task<cc::KindResult> RunLong(cc::Inputs inputs, cc::Context& context)
    {
        ++g_Controls.Runs;

        while (!g_Controls.Finish)
        {
            context.SetProgress(g_Controls.Progress);

            if (g_Controls.LooksAtStop && context.StopRequested())
            {
                for (int32_t tick = 0; tick < g_Controls.TicksToStop; ++tick)
                {
                    co_await foundation::Yield();
                }

                g_Controls.SecondLook = context.StopRequested();
                ++g_Controls.Stops;

                co_return cc::KindResult{ .Status = cc::KindStatus::Stopped };
            }

            co_await foundation::Yield();
        }

        context.SetOutput(0, cctest::MakeFloatArtifact(cctest::FloatOf(inputs.Get(0)) + k_LongAdds));

        co_return cc::KindResult{ .Status = cc::KindStatus::Succeeded };
    }

    foundation::Task<cc::KindResult> LongKind::Run(const Params&, cc::Inputs inputs, cc::Context& context)
    {
        return RunLong(inputs, context);
    }

    foundation::Task<cc::KindResult> PlainKind::Run(const Params&, cc::Inputs inputs, cc::Context& context)
    {
        return RunLong(inputs, context);
    }

    foundation::Task<cc::KindResult> InventsStopKind::Run(const Params&, cc::Inputs, cc::Context&)
    {
        co_return cc::KindResult{ .Status = cc::KindStatus::Stopped };
    }

    foundation::Task<cc::KindResult> LongGpuKind::Run(const Params&, cc::Inputs, cc::Context& context)
    {
        cc::Artifact image;
        image.Kind = cc::ArtifactKind::GpuImage;
        image.Gpu = cc::GpuArtifactId{ 1 };
        context.SetOutput(0, std::move(image));

        while (!context.StopRequested())
        {
            co_await foundation::Yield();
        }

        co_return cc::KindResult{ .Status = cc::KindStatus::Stopped };
    }

    StopFixture::StopFixture()
    {
        g_Controls = LongRunControls{};
        cctest::ResetRuns();

        const bool allRegistered = registry.Register<cctest::NumberKind>().has_value() &&
                                   registry.Register<cctest::OffsetKind>().has_value() &&
                                   registry.Register<cctest::SumKind>().has_value() &&
                                   registry.Register<LongKind>().has_value() &&
                                   registry.Register<PlainKind>().has_value() &&
                                   registry.Register<InventsStopKind>().has_value() &&
                                   registry.Register<LongGpuKind>().has_value();
        EXPECT_TRUE(allRegistered);
        registry.Freeze();

        const cctest::TagParams tag{};
        cc::AuthoredGraph graph;
        const uint32_t number = cctest::AddNode(graph, cctest::NumberKind::Name,
                                                cc::ParamsBox::Make(cctest::NumberParams{ k_SourceValue }));
        const uint32_t longNode = cctest::AddNode(graph, LongKind::Name, cc::ParamsBox::Make(tag));
        const uint32_t after = cctest::AddNode(graph, cctest::OffsetKind::Name,
                                               cc::ParamsBox::Make(cctest::DeltaParams{ k_OffsetAdds }));
        const uint32_t plain = cctest::AddNode(graph, PlainKind::Name, cc::ParamsBox::Make(tag));
        const uint32_t invents = cctest::AddNode(graph, InventsStopKind::Name, cc::ParamsBox::Make(tag));
        const uint32_t longGpu = cctest::AddNode(graph, LongGpuKind::Name, cc::ParamsBox::Make(tag));
        const uint32_t join = cctest::AddNode(graph, cctest::SumKind::Name, cc::ParamsBox::Make(tag));
        cctest::Connect(graph, number, "Value", longNode, "Source");
        cctest::Connect(graph, longNode, "Value", after, "Source");
        cctest::Connect(graph, number, "Value", plain, "Source");
        cctest::Connect(graph, after, "Value", join, "Left");
        cctest::Connect(graph, after, "Value", join, "Right");

        const auto ingest = cc::Ingest(graph, registry, recipes);

        if (!ingest.has_value())
        {
            ADD_FAILURE() << "the test graph was refused";
            std::abort();
        }

        openGraph = *ingest;
        const std::vector<cc::RecipeId>& ids = ingest->NodeRecipes;
        Number = ids[number];
        Long = ids[longNode];
        AfterLong = ids[after];
        Plain = ids[plain];
        InventsStop = ids[invents];
        LongGpu = ids[longGpu];
        Join = ids[join];

        // a stand-in address: the core passes the batch on and never reads through it
        const cc::GpuSeam seam{ .Batch = reinterpret_cast<cc::GpuBatch*>(&batchStandIn), .Owner = &Owner };
        Executor = std::make_unique<cc::Executor>(Scheduler, registry, recipes, seam);
        Executor->SetTransientBudget(0);
    }

    StopFixture::~StopFixture()
    {
        g_Controls.Finish = true;
        Executor->Shutdown();

        for (int32_t tick = 0; tick < k_MaxTeardownTicks && !Executor->Idle(); ++tick)
        {
            Scheduler.Tick();
        }

        // one more, so that the scheduler destroys the roots of the runs that finished
        Scheduler.Tick();
        EXPECT_TRUE(Executor->Idle());
        Executor.reset();
    }

    float ShownValue(const StopFixture& fixture, const cc::Root& root)
    {
        const cc::RootView view = root.View();

        if (view.Stale || view.Outputs.size() != 1u)
        {
            ADD_FAILURE() << "the root does not show its target";
            return 0.0f;
        }

        const cc::ArtifactRef output = view.Outputs[0];

        return cctest::FloatOf(fixture.Executor->Artifacts().Get(output));
    }
}
