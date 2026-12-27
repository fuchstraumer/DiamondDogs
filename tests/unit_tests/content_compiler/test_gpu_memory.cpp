#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include "test_executor_kinds.hpp"
#include "test_kinds.hpp"
#include "ContentTypes.hpp"
#include "Executor.hpp"
#include "ExecutorTypes.hpp"
#include "GpuMemoryQueue.hpp"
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
#include <cstdlib>
#include <expected>
#include <limits>
#include <memory>
#include <optional>
#include <string_view>
#include <tuple>
#include <vector>

using testing::ElementsAre;
using testing::IsEmpty;

namespace gpumemorytest
{

struct HeavyParams
{
    int32_t Tag{ 0 };
    int32_t Units{ 0 };
};

}

namespace foundation::reflect
{

template<>
struct Describe<gpumemorytest::HeavyParams>
{
    using T = gpumemorytest::HeavyParams;

    static constexpr std::string_view Name = "HeavyParams";
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>{ "Tag", &T::Tag },
        Field<T, int32_t>{ "Units", &T::Units },
    };
};

}

namespace
{
    using gpumemorytest::HeavyParams;

    constexpr int32_t k_MaxTeardownTicks = 100;
    constexpr uint64_t k_BytesPerUnit = 1ull << 30;
    constexpr uint64_t k_Budget = 16 * k_BytesPerUnit;
    constexpr float k_SourceValue = 5.0f;

    // tags of the runs in the fixture's graph
    constexpr int32_t k_Large = 1;
    constexpr int32_t k_OtherLarge = 2;
    constexpr int32_t k_Small = 3;
    constexpr int32_t k_Free = 4;
    constexpr int32_t k_Below = 5;
    constexpr int32_t k_Huge = 6;
    constexpr int32_t k_SizedByInput = 7;

    // a heavy node with this many units takes the number from its input
    constexpr int32_t k_UnitsFromInput = -1;

    // The fixture resets it. A heavy run yields until its tag is in one of the first two lists.
    struct HeavyControls
    {
        std::vector<int32_t> Finish;
        std::vector<int32_t> Fail;
        // the Ticks between the step that sees the stop request and the return
        int32_t TicksToStop{ 0 };
        std::vector<int32_t> Started;
        std::vector<int32_t> Stopped;
    };

    HeavyControls g_Heavy;

    // states its memory from its params or from its input: Units gigabytes
    struct HeavyKind
    {
        static constexpr std::string_view Name{ "memorytest.Heavy" };
        static constexpr uint32_t Version{ 1 };
        static constexpr cc::StopUse StopUsage{ cc::StopUse::StopsEarly };
        using Params = HeavyParams;
        static constexpr std::array Slots
        {
            cc::Slot{ "Source", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes },
        };
        static constexpr std::array Outputs
        {
            cc::Output{ "Value", cc::ArtifactKind::CpuBytes },
        };

        static uint64_t GpuMemoryBytes(const Params& params, const cc::Inputs& inputs);
        static foundation::Task<cc::KindResult> Run(const Params& params, cc::Inputs inputs, cc::Context& context);
    };

    struct TakesNoInputsKind : HeavyKind
    {
        static uint64_t GpuMemoryBytes(const Params& params);
    };

    struct ReturnsSignedKind : HeavyKind
    {
        static int32_t GpuMemoryBytes(const Params& params, const cc::Inputs& inputs);
    };

    struct StatesAConstantKind : HeavyKind
    {
        static constexpr uint64_t GpuMemoryBytes{ 1 };
    };

    static_assert(cc::Kind<HeavyKind>);
    // a wrong form must not compile, or the kind would run with no limit and nobody would notice
    static_assert(!cc::Kind<TakesNoInputsKind>);
    static_assert(!cc::Kind<ReturnsSignedKind>);
    static_assert(!cc::Kind<StatesAConstantKind>);

    // Number -> each heavy node; Large -> Below. The budget is 16 units: Large and OtherLarge need 10 each, Huge 14,
    // Small and Below 4, Free 0, SizedByInput 5 (the Number). Unused results are freed at once. Declare every Root after the fixture.
    class MemoryFixture
    {
    public:
        MemoryFixture();
        ~MemoryFixture();
        MemoryFixture(const MemoryFixture&) = delete;
        MemoryFixture& operator=(const MemoryFixture&) = delete;

        cc::RecipeId Large;
        cc::RecipeId OtherLarge;
        cc::RecipeId Small;
        cc::RecipeId Free;
        cc::RecipeId Below;
        cc::RecipeId Huge;
        cc::RecipeId SizedByInput;

        foundation::Scheduler Scheduler;
        std::unique_ptr<cc::Executor> Executor;

    private:
        cc::KindRegistry registry;
        cc::RecipeTable recipes;
    };

    std::vector<uint32_t> TakeAll(cc::GpuMemoryQueue& queue);
}

TEST(GpuMemoryQueueTest, RunsThatFitStartTogetherAndTheNextOneWaits)
{
    cc::GpuMemoryQueue queue;
    queue.SetBudget(16);
    queue.Add(cc::RecipeId{ 1 }, 8);
    queue.Add(cc::RecipeId{ 2 }, 8);
    queue.Add(cc::RecipeId{ 3 }, 8);

    EXPECT_THAT(TakeAll(queue), ElementsAre(1u, 2u));
    EXPECT_EQ(queue.HeldBytes(), 16u);

    queue.Release(cc::RecipeId{ 1 });
    EXPECT_THAT(TakeAll(queue), ElementsAre(3u));
}

TEST(GpuMemoryQueueTest, WithNoBudgetTheRunsTakeTurns)
{
    cc::GpuMemoryQueue queue;
    queue.Add(cc::RecipeId{ 1 }, 1);
    queue.Add(cc::RecipeId{ 2 }, 1);

    EXPECT_THAT(TakeAll(queue), ElementsAre(1u));
    queue.Release(cc::RecipeId{ 1 });
    EXPECT_THAT(TakeAll(queue), ElementsAre(2u));
}

TEST(GpuMemoryQueueTest, ARunLargerThanTheBudgetRunsAlone)
{
    cc::GpuMemoryQueue queue;
    queue.SetBudget(16);
    queue.Add(cc::RecipeId{ 1 }, 4);
    ASSERT_THAT(TakeAll(queue), ElementsAre(1u));

    // so large that a sum with it would wrap
    queue.Add(cc::RecipeId{ 2 }, std::numeric_limits<uint64_t>::max());
    EXPECT_THAT(TakeAll(queue), IsEmpty());
    queue.Release(cc::RecipeId{ 1 });
    EXPECT_THAT(TakeAll(queue), ElementsAre(2u));

    queue.Add(cc::RecipeId{ 3 }, 1);
    EXPECT_THAT(TakeAll(queue), IsEmpty());
    queue.Release(cc::RecipeId{ 2 });
    EXPECT_THAT(TakeAll(queue), ElementsAre(3u));
}

TEST(GpuMemoryQueueTest, ASmallRunPassesALargeOneThatCouldNotStartAnyway)
{
    cc::GpuMemoryQueue queue;
    queue.SetBudget(16);
    queue.Add(cc::RecipeId{ 1 }, 10);
    queue.Add(cc::RecipeId{ 2 }, 10);
    queue.Add(cc::RecipeId{ 3 }, 4);

    EXPECT_THAT(TakeAll(queue), ElementsAre(1u, 3u));
}

TEST(GpuMemoryQueueTest, SmallRunsCannotKeepALargeOneWaitingForEver)
{
    cc::GpuMemoryQueue queue;
    queue.SetBudget(16);
    queue.Add(cc::RecipeId{ 1 }, 10);
    queue.Add(cc::RecipeId{ 2 }, 14);
    queue.Add(cc::RecipeId{ 3 }, 4);
    ASSERT_THAT(TakeAll(queue), ElementsAre(1u, 3u));

    // only the run that passed holds the large one back now, so no other may pass
    queue.Release(cc::RecipeId{ 1 });
    queue.Add(cc::RecipeId{ 4 }, 4);
    EXPECT_THAT(TakeAll(queue), IsEmpty());

    queue.Release(cc::RecipeId{ 3 });
    EXPECT_THAT(TakeAll(queue), ElementsAre(2u));
}

TEST(GpuMemoryQueueTest, ASmallRunPassesTheThirdLargeOneWhileTheSecondRuns)
{
    cc::GpuMemoryQueue queue;
    queue.SetBudget(16);
    queue.Add(cc::RecipeId{ 1 }, 10);
    queue.Add(cc::RecipeId{ 2 }, 10);
    queue.Add(cc::RecipeId{ 3 }, 10);
    ASSERT_THAT(TakeAll(queue), ElementsAre(1u));
    queue.Release(cc::RecipeId{ 1 });
    ASSERT_THAT(TakeAll(queue), ElementsAre(2u));

    // run 2 started after 3 joined, and it did not pass 3
    queue.Add(cc::RecipeId{ 4 }, 4);
    EXPECT_THAT(TakeAll(queue), ElementsAre(4u));
}

TEST(GpuMemoryQueueTest, ARemovedRunMakesWayForTheNext)
{
    cc::GpuMemoryQueue queue;
    queue.SetBudget(16);
    queue.Add(cc::RecipeId{ 1 }, 4);
    ASSERT_THAT(TakeAll(queue), ElementsAre(1u));
    queue.Add(cc::RecipeId{ 2 }, 16);
    queue.Add(cc::RecipeId{ 3 }, 12);
    ASSERT_THAT(TakeAll(queue), ElementsAre(3u));
    queue.Add(cc::RecipeId{ 4 }, 12);
    queue.Release(cc::RecipeId{ 1 });
    queue.Remove(cc::RecipeId{ 2 });
    EXPECT_THAT(TakeAll(queue), IsEmpty());

    queue.Release(cc::RecipeId{ 3 });
    EXPECT_THAT(TakeAll(queue), ElementsAre(4u));
    EXPECT_EQ(queue.HeldBytes(), 12u);
}

TEST(GpuMemoryQueueTest, ASmallerBudgetLetsTheRunsThatStartedFinish)
{
    cc::GpuMemoryQueue queue;
    queue.SetBudget(16);
    queue.Add(cc::RecipeId{ 1 }, 8);
    queue.Add(cc::RecipeId{ 2 }, 8);
    ASSERT_THAT(TakeAll(queue), ElementsAre(1u, 2u));

    queue.SetBudget(8);
    queue.Add(cc::RecipeId{ 3 }, 8);
    queue.Release(cc::RecipeId{ 1 });
    EXPECT_THAT(TakeAll(queue), IsEmpty());
    queue.Release(cc::RecipeId{ 2 });
    EXPECT_THAT(TakeAll(queue), ElementsAre(3u));
}

TEST(GpuMemoryTest, ALargeRunWaitsAndStartsInTheTickThatFreesTheMemory)
{
    MemoryFixture fixture;
    cc::Root first{ *fixture.Executor };
    cc::Root second{ *fixture.Executor };
    first.Retarget(fixture.Large, cc::Transience::Committed);
    second.Retarget(fixture.OtherLarge, cc::Transience::Committed);
    fixture.Scheduler.Tick();
    fixture.Scheduler.Tick();

    EXPECT_THAT(g_Heavy.Started, ElementsAre(k_Large));
    EXPECT_EQ(first.View().State, cc::TargetState::Running);
    EXPECT_EQ(second.View().State, cc::TargetState::WaitingForMemory);
    EXPECT_EQ(second.CountUnfinished(), 1);
    EXPECT_EQ(fixture.Executor->GpuMemoryInUse(), 10 * k_BytesPerUnit);

    g_Heavy.Finish = { k_Large };
    fixture.Scheduler.Tick();

    EXPECT_THAT(g_Heavy.Started, ElementsAre(k_Large, k_OtherLarge));
    EXPECT_EQ(second.View().State, cc::TargetState::Running);

    g_Heavy.Finish = { k_OtherLarge };
    fixture.Scheduler.Tick();
    EXPECT_TRUE(fixture.Executor->Idle());
    EXPECT_EQ(fixture.Executor->GpuMemoryInUse(), 0u);
    EXPECT_EQ(second.View().State, cc::TargetState::Succeeded);
}

TEST(GpuMemoryTest, TheMemoryFollowsTheParams)
{
    MemoryFixture fixture;
    cc::Root large{ *fixture.Executor };
    cc::Root small{ *fixture.Executor };
    large.Retarget(fixture.Large, cc::Transience::Committed);
    small.Retarget(fixture.Small, cc::Transience::Committed);
    fixture.Scheduler.Tick();

    EXPECT_THAT(g_Heavy.Started, ElementsAre(k_Large, k_Small));
    EXPECT_EQ(fixture.Executor->GpuMemoryInUse(), 14 * k_BytesPerUnit);
}

TEST(GpuMemoryTest, TheMemoryCanFollowAnInput)
{
    MemoryFixture fixture;
    cc::Root root{ *fixture.Executor };
    root.Retarget(fixture.SizedByInput, cc::Transience::Transient);
    fixture.Scheduler.Tick();

    EXPECT_THAT(g_Heavy.Started, ElementsAre(k_SizedByInput));
    EXPECT_EQ(fixture.Executor->GpuMemoryInUse(), 5 * k_BytesPerUnit);
}

TEST(GpuMemoryTest, ARunThatNeedsNoMemoryNeverWaits)
{
    MemoryFixture fixture;
    fixture.Executor->SetGpuMemoryBudget(0);
    cc::Root large{ *fixture.Executor };
    cc::Root free{ *fixture.Executor };
    large.Retarget(fixture.Large, cc::Transience::Committed);
    free.Retarget(fixture.Free, cc::Transience::Committed);
    fixture.Scheduler.Tick();

    EXPECT_THAT(g_Heavy.Started, ElementsAre(k_Large, k_Free));
}

TEST(GpuMemoryTest, AWaitingRunThatNobodyWantsLeavesTheQueue)
{
    MemoryFixture fixture;
    cc::Root first{ *fixture.Executor };
    cc::Root second{ *fixture.Executor };
    first.Retarget(fixture.Large, cc::Transience::Transient);
    second.Retarget(fixture.OtherLarge, cc::Transience::Transient);
    fixture.Scheduler.Tick();
    ASSERT_EQ(second.View().State, cc::TargetState::WaitingForMemory);

    second.Clear();
    g_Heavy.Finish = { k_Large, k_OtherLarge };
    fixture.Scheduler.Tick();
    first.Clear();

    EXPECT_THAT(g_Heavy.Started, ElementsAre(k_Large));
    EXPECT_TRUE(fixture.Executor->Idle());

    // it can be wanted again, and the input that it pinned was released
    first.Retarget(fixture.OtherLarge, cc::Transience::Transient);
    fixture.Scheduler.Tick();
    EXPECT_THAT(g_Heavy.Started, ElementsAre(k_Large, k_OtherLarge));
    EXPECT_EQ(cctest::Counts().Number, 2);
}

TEST(GpuMemoryTest, ACancelledRunLetsTheRunBehindItStart)
{
    MemoryFixture fixture;
    cc::Root large{ *fixture.Executor };
    cc::Root huge{ *fixture.Executor };
    cc::Root small{ *fixture.Executor };
    cc::Root other{ *fixture.Executor };
    large.Retarget(fixture.Large, cc::Transience::Committed);
    fixture.Scheduler.Tick();
    huge.Retarget(fixture.Huge, cc::Transience::Transient);
    small.Retarget(fixture.Small, cc::Transience::Committed);
    g_Heavy.Finish = { k_Large };
    fixture.Scheduler.Tick();
    // Small passed Huge and is alone now. OtherLarge fits beside it, and may not pass Huge
    other.Retarget(fixture.OtherLarge, cc::Transience::Committed);
    fixture.Scheduler.Tick();
    ASSERT_THAT(g_Heavy.Started, ElementsAre(k_Large, k_Small));

    huge.Clear();
    fixture.Scheduler.Tick();

    EXPECT_THAT(g_Heavy.Started, ElementsAre(k_Large, k_Small, k_OtherLarge));
}

TEST(GpuMemoryTest, ARunThatIsCancelledBeforeItStartsGivesItsMemoryBack)
{
    MemoryFixture fixture;
    cc::Root first{ *fixture.Executor };
    cc::Root second{ *fixture.Executor };
    cc::Root source{ *fixture.Executor };
    // the finished source makes Large Ready inside Retarget, before any Tick can start it
    source.Retarget(fixture.Free, cc::Transience::Committed);
    fixture.Scheduler.Tick();
    first.Retarget(fixture.Large, cc::Transience::Transient);
    second.Retarget(fixture.OtherLarge, cc::Transience::Transient);
    ASSERT_EQ(second.View().State, cc::TargetState::WaitingForMemory);

    first.Clear();
    fixture.Scheduler.Tick();

    EXPECT_THAT(g_Heavy.Started, ElementsAre(k_Free, k_OtherLarge));
    EXPECT_EQ(fixture.Executor->GpuMemoryInUse(), 10 * k_BytesPerUnit);
}

TEST(GpuMemoryTest, AFailedRunGivesItsMemoryBack)
{
    MemoryFixture fixture;
    cc::Root first{ *fixture.Executor };
    cc::Root second{ *fixture.Executor };
    first.Retarget(fixture.Large, cc::Transience::Committed);
    second.Retarget(fixture.OtherLarge, cc::Transience::Committed);
    fixture.Scheduler.Tick();

    g_Heavy.Fail = { k_Large };
    fixture.Scheduler.Tick();

    EXPECT_EQ(first.View().State, cc::TargetState::Failed);
    EXPECT_EQ(second.View().State, cc::TargetState::Running);
}

TEST(GpuMemoryTest, AStoppedRunGivesItsMemoryBack)
{
    MemoryFixture fixture;
    cc::Root first{ *fixture.Executor };
    cc::Root second{ *fixture.Executor };
    first.Retarget(fixture.Large, cc::Transience::Transient);
    second.Retarget(fixture.OtherLarge, cc::Transience::Transient);
    fixture.Scheduler.Tick();

    first.Clear();
    fixture.Scheduler.Tick();

    EXPECT_THAT(g_Heavy.Stopped, ElementsAre(k_Large));
    EXPECT_EQ(second.View().State, cc::TargetState::Running);
}

TEST(GpuMemoryTest, AStoppedRunThatIsWantedAgainQueuesBehindTheRunThatWaited)
{
    MemoryFixture fixture;
    g_Heavy.TicksToStop = 1;
    cc::Root first{ *fixture.Executor };
    cc::Root second{ *fixture.Executor };
    first.Retarget(fixture.Large, cc::Transience::Transient);
    second.Retarget(fixture.OtherLarge, cc::Transience::Transient);
    fixture.Scheduler.Tick();
    first.Clear();
    // the run sees the request here, and ends one Tick later
    fixture.Scheduler.Tick();
    first.Retarget(fixture.Large, cc::Transience::Transient);
    fixture.Scheduler.Tick();

    EXPECT_THAT(g_Heavy.Stopped, ElementsAre(k_Large));
    EXPECT_EQ(first.View().State, cc::TargetState::WaitingForMemory);
    EXPECT_EQ(second.View().State, cc::TargetState::Running);

    g_Heavy.Finish = { k_Large, k_OtherLarge };
    fixture.Scheduler.Tick();
    EXPECT_THAT(g_Heavy.Started, ElementsAre(k_Large, k_OtherLarge, k_Large));
    EXPECT_EQ(first.View().State, cc::TargetState::Succeeded);
}

TEST(GpuMemoryTest, ADependentCanUseTheMemoryOfItsInput)
{
    MemoryFixture fixture;
    fixture.Executor->SetGpuMemoryBudget(10 * k_BytesPerUnit);
    cc::Root root{ *fixture.Executor };
    root.Retarget(fixture.Below, cc::Transience::Transient);
    fixture.Scheduler.Tick();
    EXPECT_EQ(root.View().State, cc::TargetState::Waiting);

    g_Heavy.Finish = { k_Large, k_Below };
    fixture.Scheduler.Tick();

    EXPECT_THAT(g_Heavy.Started, ElementsAre(k_Large, k_Below));
    EXPECT_EQ(root.View().State, cc::TargetState::Succeeded);
    EXPECT_EQ(fixture.Executor->GpuMemoryInUse(), 0u);
}

TEST(GpuMemoryTest, ALargerBudgetStartsAWaitingRun)
{
    MemoryFixture fixture;
    cc::Root first{ *fixture.Executor };
    cc::Root second{ *fixture.Executor };
    first.Retarget(fixture.Large, cc::Transience::Committed);
    second.Retarget(fixture.OtherLarge, cc::Transience::Committed);
    fixture.Scheduler.Tick();
    ASSERT_THAT(g_Heavy.Started, ElementsAre(k_Large));

    fixture.Executor->SetGpuMemoryBudget(20 * k_BytesPerUnit);
    fixture.Scheduler.Tick();

    EXPECT_THAT(g_Heavy.Started, ElementsAre(k_Large, k_OtherLarge));
}

TEST(GpuMemoryTest, ShutdownEmptiesTheQueue)
{
    MemoryFixture fixture;
    cc::Root first{ *fixture.Executor };
    cc::Root second{ *fixture.Executor };
    first.Retarget(fixture.Large, cc::Transience::Committed);
    second.Retarget(fixture.OtherLarge, cc::Transience::Committed);
    fixture.Scheduler.Tick();

    fixture.Executor->Shutdown();
    fixture.Scheduler.Tick();

    EXPECT_TRUE(fixture.Executor->Idle());
    EXPECT_THAT(g_Heavy.Started, ElementsAre(k_Large));
    EXPECT_EQ(fixture.Executor->GpuMemoryInUse(), 0u);
}

namespace
{
    uint64_t HeavyKind::GpuMemoryBytes(const Params& params, const cc::Inputs& inputs)
    {
        const bool isFromInput = params.Units == k_UnitsFromInput;
        const int32_t units = isFromInput ? static_cast<int32_t>(cctest::FloatOf(inputs.Get(0))) : params.Units;

        return static_cast<uint64_t>(units) * k_BytesPerUnit;
    }

    foundation::Task<cc::KindResult> HeavyKind::Run(const Params& params, cc::Inputs inputs, cc::Context& context)
    {
        g_Heavy.Started.push_back(params.Tag);

        while (!std::ranges::contains(g_Heavy.Finish, params.Tag))
        {
            if (std::ranges::contains(g_Heavy.Fail, params.Tag))
            {
                co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
            }

            if (context.StopRequested())
            {
                for (int32_t tick = 0; tick < g_Heavy.TicksToStop; ++tick)
                {
                    co_await foundation::Yield();
                }

                g_Heavy.Stopped.push_back(params.Tag);
                co_return cc::KindResult{ .Status = cc::KindStatus::Stopped };
            }

            co_await foundation::Yield();
        }

        context.SetOutput(0, cctest::MakeFloatArtifact(cctest::FloatOf(inputs.Get(0))));

        co_return cc::KindResult{ .Status = cc::KindStatus::Succeeded };
    }

    MemoryFixture::MemoryFixture()
    {
        g_Heavy = HeavyControls{};
        cctest::ResetRuns();

        const bool allRegistered = registry.Register<cctest::NumberKind>().has_value() &&
                                   registry.Register<HeavyKind>().has_value();
        EXPECT_TRUE(allRegistered);
        registry.Freeze();

        cc::AuthoredGraph graph;
        const uint32_t number = cctest::AddNode(graph, cctest::NumberKind::Name,
                                                cc::ParamsBox::Make(cctest::NumberParams{ k_SourceValue }));
        const auto addHeavy = [&graph](int32_t tag, int32_t units, uint32_t source)
        {
            const uint32_t node = cctest::AddNode(graph, HeavyKind::Name, cc::ParamsBox::Make(HeavyParams{ tag, units }));
            cctest::Connect(graph, source, "Value", node, "Source");

            return node;
        };
        const uint32_t large = addHeavy(k_Large, 10, number);
        const uint32_t otherLarge = addHeavy(k_OtherLarge, 10, number);
        const uint32_t small = addHeavy(k_Small, 4, number);
        const uint32_t free = addHeavy(k_Free, 0, number);
        const uint32_t below = addHeavy(k_Below, 4, large);
        const uint32_t huge = addHeavy(k_Huge, 14, number);
        const uint32_t sizedByInput = addHeavy(k_SizedByInput, k_UnitsFromInput, number);

        const auto ingest = cc::Ingest(graph, registry, recipes);

        if (!ingest.has_value())
        {
            ADD_FAILURE() << "the test graph was refused";
            std::abort();
        }

        const std::vector<cc::RecipeId>& ids = ingest->NodeRecipes;
        Large = ids[large];
        OtherLarge = ids[otherLarge];
        Small = ids[small];
        Free = ids[free];
        Below = ids[below];
        Huge = ids[huge];
        SizedByInput = ids[sizedByInput];

        Executor = std::make_unique<cc::Executor>(Scheduler, registry, recipes);
        Executor->SetTransientBudget(0);
        Executor->SetGpuMemoryBudget(k_Budget);
    }

    MemoryFixture::~MemoryFixture()
    {
        g_Heavy.Finish = { k_Large, k_OtherLarge, k_Small, k_Free, k_Below, k_Huge, k_SizedByInput };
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

    std::vector<uint32_t> TakeAll(cc::GpuMemoryQueue& queue)
    {
        std::vector<uint32_t> taken;

        while (const std::optional<cc::RecipeId> next = queue.TakeNext())
        {
            taken.push_back(next->Value);
        }

        return taken;
    }
}
