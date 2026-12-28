#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include "test_kinds.hpp"
#include "ContentDiagnostic.hpp"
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
#include "reflect/Describe.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

using testing::ElementsAre;
using testing::IsEmpty;

// Runs that recorded GPU work which the GPU does not have yet (KindStatus::Recorded), with no GPU: the test plays the
// batch, and says when each run was submitted, failed or finished.

namespace recordedtest
{

struct StepParams
{
    int32_t Tag{ 0 };
    uint64_t GpuBytes{ 0 };
};

}

namespace foundation::reflect
{

template<>
struct Describe<recordedtest::StepParams>
{
    using T = recordedtest::StepParams;

    static constexpr std::string_view Name = "recordedtest.StepParams";
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>{ "Tag", &T::Tag },
        Field<T, uint64_t>{ "GpuBytes", &T::GpuBytes },
    };
};

}

namespace
{
    using recordedtest::StepParams;

    constexpr int32_t k_MaxTeardownTicks = 100;

    // The fixture resets it. Each list has the tags that it applies to.
    struct Controls
    {
        // the run yields while its tag is here
        std::vector<int32_t> Hold;
        // the run ends as GpuBatch::Record ends it when an input has failed
        std::vector<int32_t> Refuse;
        std::vector<int32_t> ForgetOutput;
        std::vector<int32_t> Started;
        // the GPU id of the left input, read at the end of the run
        std::vector<uint32_t> InputsAtTheEnd;
        uint32_t NextGpuId{ 1 };
    };

    Controls g_Controls;

    bool Has(const std::vector<int32_t>& tags, int32_t tag)
    {
        return std::ranges::find(tags, tag) != tags.end();
    }

    foundation::Task<cc::KindResult> RunStep(const StepParams& params, cc::Inputs inputs, cc::Context& context)
    {
        g_Controls.Started.push_back(params.Tag);

        while (Has(g_Controls.Hold, params.Tag))
        {
            if (context.StopRequested())
            {
                // one Tick between the step that sees the request and the return
                co_await foundation::Yield();

                co_return cc::KindResult{ .Status = cc::KindStatus::Stopped };
            }

            co_await foundation::Yield();
        }

        if (inputs.Has(0))
        {
            g_Controls.InputsAtTheEnd.push_back(inputs.Get(0).Gpu.Value);
        }

        if (Has(g_Controls.Refuse, params.Tag))
        {
            co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
        }

        if (!Has(g_Controls.ForgetOutput, params.Tag))
        {
            cc::Artifact artifact;
            artifact.Kind = cc::ArtifactKind::GpuImage;
            artifact.Gpu = cc::GpuArtifactId{ g_Controls.NextGpuId };
            artifact.GpuByteSize = 10;
            ++g_Controls.NextGpuId;
            context.SetOutput(0, std::move(artifact));
        }

        co_return cc::KindResult{ .Status = cc::KindStatus::Recorded };
    }

    // records into the work of its inputs
    struct StepKind
    {
        static constexpr std::string_view Name{ "recordedtest.Step" };
        static constexpr uint32_t Version{ 1 };
        static constexpr cc::GpuInputUse GpuInputUsage{ cc::GpuInputUse::Recorded };
        static constexpr cc::StopUse StopUsage{ cc::StopUse::StopsEarly };
        using Params = StepParams;
        static constexpr std::array Slots
        {
            cc::Slot{ "Left", cc::SlotUse::Optional, cc::ArtifactKind::GpuImage },
            cc::Slot{ "Right", cc::SlotUse::Optional, cc::ArtifactKind::GpuImage },
        };
        static constexpr std::array Outputs
        {
            cc::Output{ "Image", cc::ArtifactKind::GpuImage },
        };

        static uint64_t GpuMemoryBytes(const Params& params, const cc::Inputs&)
        {
            return params.GpuBytes;
        }

        static foundation::Task<cc::KindResult> Run(const Params& params, cc::Inputs inputs, cc::Context& context)
        {
            return RunStep(params, inputs, context);
        }
    };

    // needs work that the GPU has
    struct ReadKind
    {
        static constexpr std::string_view Name{ "recordedtest.Read" };
        static constexpr uint32_t Version{ 1 };
        using Params = StepParams;
        static constexpr std::array Slots
        {
            cc::Slot{ "Image", cc::SlotUse::Required, cc::ArtifactKind::GpuImage },
        };
        static constexpr std::array Outputs
        {
            cc::Output{ "Value", cc::ArtifactKind::CpuBytes },
        };

        static foundation::Task<cc::KindResult> Run(const Params& params, cc::Inputs, cc::Context& context)
        {
            g_Controls.Started.push_back(params.Tag);
            cc::Artifact artifact;
            artifact.Kind = cc::ArtifactKind::CpuBytes;
            artifact.Bytes.resize(4);
            context.SetOutput(0, std::move(artifact));

            co_return cc::KindResult{ .Status = cc::KindStatus::Succeeded };
        }
    };

    struct InvalidUseKind : StepKind
    {
        static constexpr cc::GpuInputUse GpuInputUsage{ cc::GpuInputUse::Invalid };
    };

    static_assert(cc::Kind<StepKind>);
    static_assert(cc::Kind<ReadKind>);
    static_assert(!cc::Kind<InvalidUseKind>);

    class FakeGpu final : public cc::GpuArtifactOwner
    {
    public:
        void ReleaseGpuArtifact(cc::GpuArtifactId artifact) override
        {
            Released.push_back(artifact.Value);
        }

        void ForgetRecipe(cc::RecipeId recipe) override
        {
            Forgotten.push_back(recipe);
        }

        void ReportRunsTo(cc::GpuRunListener* listener) override
        {
            Listener = listener;
        }

        uint64_t AvailableGpuBytes() const override
        {
            return AvailableBytes;
        }

        std::vector<uint32_t> Released;
        std::vector<cc::RecipeId> Forgotten;
        cc::GpuRunListener* Listener{ nullptr };
        uint64_t AvailableBytes{ 1000 };
    };

    cc::KindRegistry MakeRegistry()
    {
        cc::KindRegistry registry;
        EXPECT_TRUE(registry.Register<StepKind>().has_value());
        EXPECT_TRUE(registry.Register<ReadKind>().has_value());
        registry.Freeze();

        return registry;
    }

    // Declare every Root after the fixture.
    class RecordedRunTest : public testing::Test
    {
    protected:
        RecordedRunTest() : registry{ MakeRegistry() }
        {
            g_Controls = Controls{};
            const cc::GpuSeam seam{ .Batch = reinterpret_cast<cc::GpuBatch*>(&batchStandIn), .Owner = &Gpu };
            Executor = std::make_unique<cc::Executor>(Scheduler, registry, Recipes, seam);
        }

        ~RecordedRunTest() override
        {
            g_Controls.Hold.clear();
            Executor->Shutdown();

            for (int32_t tick = 0; tick < k_MaxTeardownTicks && !Executor->Idle(); ++tick)
            {
                Scheduler.Tick();

                for (uint32_t recipe = 1; recipe <= Recipes.Count(); ++recipe)
                {
                    Submit(cc::RecipeId{ recipe });
                }
            }

            Scheduler.Tick();
            Executor.reset();
            EXPECT_EQ(Gpu.Listener, nullptr);
            // every image that a run made came back once
            EXPECT_EQ(Gpu.Released.size(), g_Controls.NextGpuId - 1u);
        }

        uint32_t AddStep(int32_t tag, uint64_t gpu_bytes)
        {
            return cctest::AddNode(Graph, StepKind::Name, cc::ParamsBox::Make(StepParams{ tag, gpu_bytes }));
        }

        uint32_t AddRead(int32_t tag, uint32_t source)
        {
            const uint32_t node = cctest::AddNode(Graph, ReadKind::Name, cc::ParamsBox::Make(StepParams{ tag, 0 }));
            cctest::Connect(Graph, source, "Image", node, "Image");

            return node;
        }

        void Link(uint32_t from, uint32_t to, std::string_view slot)
        {
            cctest::Connect(Graph, from, "Image", to, slot);
        }

        void IngestGraph()
        {
            std::expected<cc::IngestResult, std::vector<cc::Diagnostic>> result =
                cc::Ingest(Graph, registry, Recipes);
            ASSERT_TRUE(result.has_value());
            OpenGraph = std::move(*result);
            Ids = OpenGraph.NodeRecipes;
        }

        void Submit(cc::RecipeId recipe)
        {
            Gpu.Listener->OnRecordedRunEnded(recipe, true, {});
        }

        void Fail(cc::RecipeId recipe)
        {
            const std::array problems
            {
                cc::Diagnostic{ .Level = cc::Severity::Error, .Code = cc::DiagnosticCode::GpuPassFailed },
            };
            Gpu.Listener->OnRecordedRunEnded(recipe, false, problems);
        }

        // the fixture's members that a test reads
        FakeGpu Gpu;
        cc::RecipeTable Recipes;
        foundation::Scheduler Scheduler;
        std::unique_ptr<cc::Executor> Executor;
        cc::AuthoredGraph Graph;
        cc::IngestResult OpenGraph;
        std::vector<cc::RecipeId> Ids;

    private:
        int32_t batchStandIn{ 0 };
        cc::KindRegistry registry;
    };
}

TEST_F(RecordedRunTest, ARecordedRunIsNotAResultUntilTheGpuHasTheWork)
{
    const uint32_t step = AddStep(1, 0);
    IngestGraph();
    cc::Root root{ *Executor };
    root.Retarget(Ids[step], cc::Transience::Committed);
    Scheduler.Tick();

    EXPECT_THAT(g_Controls.Started, ElementsAre(1));
    EXPECT_EQ(root.View().State, cc::TargetState::Running);
    EXPECT_THAT(root.View().Outputs, IsEmpty());
    EXPECT_EQ(root.CountUnfinished(), 1);
    EXPECT_FALSE(Executor->Idle());

    Submit(Ids[step]);

    EXPECT_EQ(root.View().State, cc::TargetState::Succeeded);
    EXPECT_EQ(root.View().Outputs.size(), 1u);
    EXPECT_EQ(root.CountUnfinished(), 0);
    EXPECT_TRUE(Executor->Idle());
}

TEST_F(RecordedRunTest, AGpuReaderStartsAtOnceAndACpuReaderWaitsForTheSubmit)
{
    const uint32_t source = AddStep(1, 0);
    const uint32_t gpuReader = AddStep(2, 0);
    Link(source, gpuReader, "Left");
    Link(source, gpuReader, "Right");
    const uint32_t cpuReader = AddRead(3, source);
    IngestGraph();
    cc::Root gpuRoot{ *Executor };
    cc::Root cpuRoot{ *Executor };
    gpuRoot.Retarget(Ids[gpuReader], cc::Transience::Transient);
    cpuRoot.Retarget(Ids[cpuReader], cc::Transience::Transient);
    Scheduler.Tick();

    EXPECT_THAT(g_Controls.Started, ElementsAre(1, 2));

    // the reader can be reported first
    Submit(Ids[gpuReader]);
    Submit(Ids[source]);
    Scheduler.Tick();

    EXPECT_THAT(g_Controls.Started, ElementsAre(1, 2, 3));
    EXPECT_EQ(gpuRoot.View().State, cc::TargetState::Succeeded);
    EXPECT_EQ(cpuRoot.View().State, cc::TargetState::Succeeded);
}

TEST_F(RecordedRunTest, AReaderThatIsWantedLaterUsesTheRecordedInput)
{
    const uint32_t source = AddStep(1, 0);
    const uint32_t gpuReader = AddStep(2, 0);
    Link(source, gpuReader, "Left");
    const uint32_t cpuReader = AddRead(3, source);
    IngestGraph();
    cc::Root sourceRoot{ *Executor };
    sourceRoot.Retarget(Ids[source], cc::Transience::Transient);
    Scheduler.Tick();

    cc::Root gpuRoot{ *Executor };
    cc::Root cpuRoot{ *Executor };
    gpuRoot.Retarget(Ids[gpuReader], cc::Transience::Transient);
    cpuRoot.Retarget(Ids[cpuReader], cc::Transience::Transient);
    Scheduler.Tick();

    EXPECT_THAT(g_Controls.Started, ElementsAre(1, 2));

    // a cancel takes the CPU reader off the list of the recorded row
    cpuRoot.Clear();
    Submit(Ids[source]);
    Submit(Ids[gpuReader]);
    Scheduler.Tick();

    EXPECT_THAT(g_Controls.Started, ElementsAre(1, 2));
    EXPECT_EQ(gpuRoot.View().State, cc::TargetState::Succeeded);
}

TEST_F(RecordedRunTest, ALateFailureReachesEveryReaderWithItsCause)
{
    const uint32_t source = AddStep(1, 0);
    const uint32_t gpuReader = AddStep(2, 0);
    Link(source, gpuReader, "Left");
    const uint32_t cpuReader = AddRead(3, source);
    IngestGraph();
    cc::Root sourceRoot{ *Executor };
    cc::Root gpuRoot{ *Executor };
    cc::Root cpuRoot{ *Executor };
    sourceRoot.Retarget(Ids[source], cc::Transience::Committed);
    gpuRoot.Retarget(Ids[gpuReader], cc::Transience::Committed);
    cpuRoot.Retarget(Ids[cpuReader], cc::Transience::Committed);
    Scheduler.Tick();

    Fail(Ids[source]);
    Fail(Ids[gpuReader]);
    Scheduler.Tick();

    const cc::ContentError error = sourceRoot.View().Error;

    EXPECT_EQ(error.Code, cc::ContentErrorCode::KindFailed);
    ASSERT_EQ(Executor->FailureDiagnostics(error.Failure).size(), 1u);
    EXPECT_EQ(Executor->FailureDiagnostics(error.Failure)[0].Code, cc::DiagnosticCode::GpuPassFailed);

    for (const cc::Root* reader : { &gpuRoot, &cpuRoot })
    {
        EXPECT_EQ(reader->View().Error.Code, cc::ContentErrorCode::InputFailed);
        EXPECT_EQ(reader->View().Error.Origin, Ids[source]);
        EXPECT_EQ(reader->View().Error.Failure, error.Failure);
    }

    EXPECT_THAT(g_Controls.Started, ElementsAre(1, 2));
    EXPECT_THAT(Gpu.Released, ElementsAre(1u, 2u));
    EXPECT_TRUE(Executor->Idle());
}

TEST_F(RecordedRunTest, ALateFailureReachesAReaderThatStillWaitsForAnotherInput)
{
    const uint32_t source = AddStep(1, 0);
    const uint32_t slow = AddStep(2, 0);
    const uint32_t reader = AddStep(3, 0);
    Link(source, reader, "Left");
    Link(slow, reader, "Right");
    IngestGraph();
    g_Controls.Hold = { 2 };
    cc::Root root{ *Executor };
    root.Retarget(Ids[reader], cc::Transience::Transient);
    Scheduler.Tick();

    ASSERT_EQ(root.View().State, cc::TargetState::Waiting);
    Fail(Ids[source]);

    EXPECT_EQ(root.View().Error.Origin, Ids[source]);

    Scheduler.Tick();
    Scheduler.Tick();
    Scheduler.Tick();

    // nobody wants the slow input any more, so it stopped
    EXPECT_TRUE(Executor->Idle());
    EXPECT_FALSE(testing::Value(g_Controls.Started, testing::Contains(3)));
}

TEST_F(RecordedRunTest, ALateFailureReachesAReaderThatWaitsForMemory)
{
    const uint32_t source = AddStep(1, 600);
    const uint32_t reader = AddStep(2, 600);
    Link(source, reader, "Left");
    const uint32_t other = AddStep(3, 600);
    IngestGraph();
    cc::Root root{ *Executor };
    root.Retarget(Ids[reader], cc::Transience::Transient);
    Scheduler.Tick();

    ASSERT_EQ(root.View().State, cc::TargetState::WaitingForMemory);
    Fail(Ids[source]);

    EXPECT_EQ(root.View().Error.Origin, Ids[source]);
    EXPECT_EQ(Executor->GpuMemoryInUse(), 0u);

    // the reader is out of the queue, so it takes no memory from the next run
    cc::Root otherRoot{ *Executor };
    otherRoot.Retarget(Ids[other], cc::Transience::Transient);
    Scheduler.Tick();

    EXPECT_THAT(g_Controls.Started, ElementsAre(1, 3));
    EXPECT_EQ(Executor->GpuMemoryInUse(), 600u);
}

TEST_F(RecordedRunTest, AReaderThatRunsKeepsItsInputUntilItEndsAndFailsWithTheCause)
{
    const uint32_t source = AddStep(1, 0);
    const uint32_t reader = AddStep(2, 0);
    Link(source, reader, "Left");
    IngestGraph();
    g_Controls.Hold = { 2 };
    g_Controls.Refuse = { 2 };
    cc::Root root{ *Executor };
    root.Retarget(Ids[reader], cc::Transience::Transient);
    Scheduler.Tick();
    Fail(Ids[source]);

    EXPECT_THAT(Gpu.Released, IsEmpty());
    EXPECT_EQ(root.View().State, cc::TargetState::Running);

    g_Controls.Hold.clear();
    Scheduler.Tick();

    EXPECT_THAT(g_Controls.InputsAtTheEnd, ElementsAre(1u));
    EXPECT_THAT(Gpu.Released, ElementsAre(1u));
    EXPECT_EQ(root.View().Error.Code, cc::ContentErrorCode::InputFailed);
    EXPECT_EQ(root.View().Error.Origin, Ids[source]);
}

TEST_F(RecordedRunTest, AReaderThatHasNotTakenItsFirstStepDoesNotRunAfterTheFailure)
{
    const uint32_t source = AddStep(1, 0);
    const uint32_t reader = AddStep(2, 100);
    Link(source, reader, "Left");
    IngestGraph();
    cc::Root sourceRoot{ *Executor };
    sourceRoot.Retarget(Ids[source], cc::Transience::Transient);
    Scheduler.Tick();

    cc::Root root{ *Executor };
    root.Retarget(Ids[reader], cc::Transience::Transient);
    Fail(Ids[source]);
    Scheduler.Tick();

    EXPECT_THAT(g_Controls.Started, ElementsAre(1));
    EXPECT_EQ(root.View().Error.Origin, Ids[source]);
    EXPECT_EQ(Executor->GpuMemoryInUse(), 0u);
    EXPECT_TRUE(Executor->Idle());
}

TEST_F(RecordedRunTest, ARetryWaitsForAReaderThatStillRuns)
{
    const uint32_t source = AddStep(1, 0);
    const uint32_t reader = AddStep(2, 0);
    Link(source, reader, "Left");
    IngestGraph();
    g_Controls.Hold = { 2 };
    g_Controls.Refuse = { 2 };
    cc::Root sourceRoot{ *Executor };
    cc::Root readerRoot{ *Executor };
    sourceRoot.Retarget(Ids[source], cc::Transience::Transient);
    readerRoot.Retarget(Ids[reader], cc::Transience::Transient);
    Scheduler.Tick();
    Fail(Ids[source]);
    sourceRoot.Retry();
    Scheduler.Tick();

    EXPECT_THAT(g_Controls.Started, ElementsAre(1, 2));

    g_Controls.Hold.clear();
    Scheduler.Tick();
    g_Controls.Refuse.clear();
    Scheduler.Tick();
    Submit(Ids[source]);
    Submit(Ids[reader]);

    EXPECT_THAT(g_Controls.Started, testing::Contains(1).Times(2));
    EXPECT_EQ(sourceRoot.View().State, cc::TargetState::Succeeded);
}

TEST_F(RecordedRunTest, AStoppedRunDoesNotStartAgainWithoutItsInput)
{
    const uint32_t source = AddStep(1, 0);
    const uint32_t reader = AddStep(2, 0);
    Link(source, reader, "Left");
    IngestGraph();
    g_Controls.Hold = { 2 };
    cc::Root root{ *Executor };
    root.Retarget(Ids[reader], cc::Transience::Transient);
    Scheduler.Tick();
    root.Clear();
    // the run sees the request here, so the new want cannot take it back
    Scheduler.Tick();
    Fail(Ids[source]);
    root.Retarget(Ids[reader], cc::Transience::Transient);
    Scheduler.Tick();
    Scheduler.Tick();

    EXPECT_THAT(g_Controls.Started, ElementsAre(1, 2));
    EXPECT_EQ(root.View().Error.Origin, Ids[source]);
}

TEST_F(RecordedRunTest, TheMemoryOfARunIsHeldUntilTheGpuHasFinished)
{
    const uint32_t first = AddStep(1, 600);
    const uint32_t second = AddStep(2, 600);
    IngestGraph();
    cc::Root firstRoot{ *Executor };
    cc::Root secondRoot{ *Executor };
    firstRoot.Retarget(Ids[first], cc::Transience::Transient);
    secondRoot.Retarget(Ids[second], cc::Transience::Transient);
    Scheduler.Tick();
    Submit(Ids[first]);
    Scheduler.Tick();

    EXPECT_EQ(firstRoot.View().State, cc::TargetState::Succeeded);
    EXPECT_EQ(secondRoot.View().State, cc::TargetState::WaitingForMemory);
    EXPECT_EQ(Executor->GpuMemoryInUse(), 600u);

    Gpu.Listener->OnGpuWorkFinished(Ids[first]);
    Scheduler.Tick();

    EXPECT_THAT(g_Controls.Started, ElementsAre(1, 2));
}

TEST_F(RecordedRunTest, ARecipeThatRunsAgainHoldsItsMemoryTwice)
{
    const uint32_t step = AddStep(1, 100);
    IngestGraph();
    Executor->SetTransientBudget(0);
    cc::Root root{ *Executor };

    for (int32_t run = 0; run < 2; ++run)
    {
        root.Retarget(Ids[step], cc::Transience::Transient);
        Scheduler.Tick();
        root.Clear();
        Submit(Ids[step]);
    }

    EXPECT_THAT(g_Controls.Started, ElementsAre(1, 1));
    EXPECT_EQ(Executor->GpuMemoryInUse(), 200u);

    Gpu.Listener->OnGpuWorkFinished(Ids[step]);
    EXPECT_EQ(Executor->GpuMemoryInUse(), 100u);

    Gpu.Listener->OnGpuWorkFinished(Ids[step]);
    EXPECT_EQ(Executor->GpuMemoryInUse(), 0u);
}

TEST_F(RecordedRunTest, TheDefaultBudgetComesFromTheGpuSideAndABudgetOfTheAppReplacesIt)
{
    const uint32_t first = AddStep(1, 600);
    const uint32_t second = AddStep(2, 600);
    const uint32_t third = AddStep(3, 600);
    IngestGraph();
    Gpu.AvailableBytes = 1200;
    cc::Root firstRoot{ *Executor };
    cc::Root secondRoot{ *Executor };
    cc::Root thirdRoot{ *Executor };
    firstRoot.Retarget(Ids[first], cc::Transience::Transient);
    secondRoot.Retarget(Ids[second], cc::Transience::Transient);
    // the available memory lacks what the first two hold, so it is not asked for again
    Gpu.AvailableBytes = 10000;
    thirdRoot.Retarget(Ids[third], cc::Transience::Transient);
    Scheduler.Tick();

    EXPECT_THAT(g_Controls.Started, ElementsAre(1, 2));

    Executor->SetGpuMemoryBudget(1800);
    Scheduler.Tick();

    EXPECT_THAT(g_Controls.Started, ElementsAre(1, 2, 3));
}

TEST_F(RecordedRunTest, ABudgetOfTheAppIsNeverReplaced)
{
    const uint32_t first = AddStep(1, 600);
    const uint32_t second = AddStep(2, 600);
    IngestGraph();
    Gpu.AvailableBytes = 10000;
    Executor->SetGpuMemoryBudget(700);
    cc::Root firstRoot{ *Executor };
    cc::Root secondRoot{ *Executor };
    firstRoot.Retarget(Ids[first], cc::Transience::Transient);
    secondRoot.Retarget(Ids[second], cc::Transience::Transient);
    Scheduler.Tick();

    EXPECT_THAT(g_Controls.Started, ElementsAre(1));
}

TEST_F(RecordedRunTest, ARunThatForgetsAnOutputFailsAndALaterReportChangesNothing)
{
    const uint32_t step = AddStep(1, 100);
    IngestGraph();
    g_Controls.ForgetOutput = { 1 };
    cc::Root root{ *Executor };
    root.Retarget(Ids[step], cc::Transience::Transient);
    Scheduler.Tick();
    Submit(Ids[step]);

    EXPECT_EQ(root.View().Error.Code, cc::ContentErrorCode::MissingOutput);
    EXPECT_EQ(Executor->GpuMemoryInUse(), 0u);
    EXPECT_TRUE(Executor->Idle());
}

TEST_F(RecordedRunTest, AResultThatNobodyWantsIsKeptAndDoesNotRunAgain)
{
    const uint32_t step = AddStep(1, 0);
    IngestGraph();
    cc::Root root{ *Executor };
    root.Retarget(Ids[step], cc::Transience::Transient);
    Scheduler.Tick();
    root.Clear();

    EXPECT_FALSE(Executor->Idle());

    Submit(Ids[step]);

    EXPECT_EQ(Executor->UnusedTransientBytes(), 10u);

    root.Retarget(Ids[step], cc::Transience::Transient);

    EXPECT_EQ(root.View().State, cc::TargetState::Succeeded);
    EXPECT_THAT(g_Controls.Started, ElementsAre(1));
}

TEST_F(RecordedRunTest, ARecordedRunKeepsItsRecipeAndAFreedRecipeIsForgottenOnTheGpuSide)
{
    const uint32_t first = AddStep(1, 0);
    const uint32_t second = AddStep(2, 0);
    Link(first, second, "Left");
    IngestGraph();

    {
        cc::Root root{ *Executor };
        root.Retarget(Ids[second], cc::Transience::Transient);
        Scheduler.Tick();
    }

    // nobody wants the runs, and the graph is closed, but the GPU side still has to report them
    OpenGraph = cc::IngestResult{};
    Executor->FreeUnusedRecipes();
    ASSERT_TRUE(Recipes.IsLive(Ids[first]));
    EXPECT_THAT(Gpu.Forgotten, IsEmpty());

    Submit(Ids[first]);
    Submit(Ids[second]);
    Executor->SetTransientBudget(0);
    Executor->FreeUnusedRecipes();

    EXPECT_EQ(Recipes.Count(), 0u);
    EXPECT_THAT(Gpu.Forgotten, testing::UnorderedElementsAre(Ids[first], Ids[second]));

    // the memory of a run can come back after its recipe is gone
    Gpu.Listener->OnGpuWorkFinished(Ids[first]);
}

TEST_F(RecordedRunTest, AReportForAFreedRecipeDoesNotReachTheRecipeThatHasItsSlot)
{
    g_Controls.ForgetOutput = { 1 };
    AddStep(1, 0);
    IngestGraph();
    const cc::RecipeId forgotten = Ids[0];

    {
        // the run fails after it recorded, so the GPU side reports it later
        cc::Root root{ *Executor };
        root.Retarget(forgotten, cc::Transience::Transient);
        Scheduler.Tick();
        ASSERT_EQ(root.View().State, cc::TargetState::Failed);
    }

    OpenGraph = cc::IngestResult{};
    Executor->FreeUnusedRecipes();
    ASSERT_FALSE(Recipes.IsLive(forgotten));

    Graph = cc::AuthoredGraph{};
    AddStep(2, 0);
    IngestGraph();
    ASSERT_EQ(Ids[0].Value, forgotten.Value);
    cc::Root root{ *Executor };
    root.Retarget(Ids[0], cc::Transience::Transient);
    Scheduler.Tick();

    Submit(forgotten);
    EXPECT_EQ(root.View().State, cc::TargetState::Running);

    Submit(Ids[0]);
    EXPECT_EQ(root.View().State, cc::TargetState::Succeeded);
}

TEST_F(RecordedRunTest, AResultOnTheGpuCannotBeTakenAndTheRootStillShowsIt)
{
    AddStep(1, 0);
    IngestGraph();
    cc::Root root{ *Executor };
    root.Retarget(Ids[0], cc::Transience::Transient);
    Scheduler.Tick();
    Submit(Ids[0]);

    EXPECT_EQ(root.Take().error(), cc::TakeError::GpuResult);
    EXPECT_EQ(root.View().Shown, Ids[0]);
    EXPECT_EQ(root.View().Target, Ids[0]);
    EXPECT_THAT(Gpu.Released, IsEmpty());
}

TEST(RecordedRunWithoutGpuTest, ARecordedRunFailsWhenNobodyCanReportIt)
{
    g_Controls = Controls{};
    // no image, because an executor without a GPU side has nobody to give it back to
    g_Controls.ForgetOutput = { 1 };
    const cc::KindRegistry registry = MakeRegistry();
    cc::RecipeTable recipes;
    foundation::Scheduler scheduler;
    cc::Executor executor{ scheduler, registry, recipes };
    cc::AuthoredGraph graph;
    cctest::AddNode(graph, StepKind::Name, cc::ParamsBox::Make(StepParams{ 1, 0 }));
    const std::expected<cc::IngestResult, std::vector<cc::Diagnostic>> ingest = cc::Ingest(graph, registry, recipes);
    ASSERT_TRUE(ingest.has_value());

    {
        cc::Root root{ executor };
        root.Retarget(ingest->NodeRecipes[0], cc::Transience::Transient);
        scheduler.Tick();

        EXPECT_EQ(root.View().Error.Code, cc::ContentErrorCode::KindFailed);
    }

    scheduler.Tick();
    EXPECT_TRUE(executor.Idle());
}
