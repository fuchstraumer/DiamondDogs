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
#include "MemoryPressure.hpp"
#include "MemoryQueue.hpp"
#include "ParamsBox.hpp"
#include "RecipeTable.hpp"
#include "async/Scheduler.hpp"
#include "async/Task.hpp"
#include "async/Yield.hpp"
#include "reflect/Describe.hpp"
#include "system/MemoryInfo.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <limits>
#include <memory>
#include <optional>
#include <span>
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
    uint64_t RamBytes{ 0 };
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
        Field<T, uint64_t>{ "RamBytes", &T::RamBytes },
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
    constexpr int32_t k_Ram = 8;
    constexpr int32_t k_OtherRam = 9;
    constexpr int32_t k_BelowRam = 10;
    constexpr int32_t k_TooMuchRam = 11;

    constexpr uint64_t k_RamBytes = 1000;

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

    // states its GPU memory from its params or from its input: Units gigabytes. RamBytes is a number of bytes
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
        static uint64_t RamBytes(const Params& params, const cc::Inputs& inputs);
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

    struct ReturnsSignedRamKind : HeavyKind
    {
        static int32_t RamBytes(const Params& params, const cc::Inputs& inputs);
    };

    static_assert(cc::Kind<HeavyKind>);
    // a wrong form must not compile, or the kind would run with no limit and nobody would notice
    static_assert(!cc::Kind<TakesNoInputsKind>);
    static_assert(!cc::Kind<ReturnsSignedKind>);
    static_assert(!cc::Kind<StatesAConstantKind>);
    static_assert(!cc::Kind<ReturnsSignedRamKind>);

    // Number -> each heavy node; Large -> Below. The budget is 16 units: Large and OtherLarge need 10 each, Huge 14,
    // Small and Below 4, Free 0, SizedByInput 5 (the Number). Ram, OtherRam and BelowRam need k_RamBytes of RAM each and
    // no GPU memory, and Ram -> BelowRam. TooMuchRam states more than any machine has, and TooMuchRam -> BelowTooMuch.
    // Unused results are freed at once. Declare every Root after the fixture.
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
        cc::RecipeId Ram;
        cc::RecipeId OtherRam;
        cc::RecipeId BelowRam;
        cc::RecipeId TooMuchRam;
        cc::RecipeId BelowTooMuch;

        foundation::Scheduler Scheduler;
        std::unique_ptr<cc::Executor> Executor;

    private:
        cc::KindRegistry registry;
        cc::RecipeTable recipes;
        cc::IngestResult openGraph;
    };

    cc::MemoryAmounts Gpu(uint64_t bytes);
    cc::MemoryAmounts Ram(uint64_t bytes);
    std::vector<uint32_t> TakeAll(cc::MemoryQueue& queue);

    // a machine with k_MachineBytes of RAM and enough of everything else
    constexpr uint64_t k_MachineBytes = 16'000;
    constexpr uint64_t k_CalmBytes = 8'000;
    foundation::system::SystemMemory MachineWith(uint64_t available_bytes);
    foundation::system::ProcessMemory ProcessWith(uint64_t committed_bytes);
}

TEST(MemoryQueueTest, RunsThatFitStartTogetherAndTheNextOneWaits)
{
    cc::MemoryQueue queue;
    queue.SetGpuBudget(16);
    queue.Add(cc::RecipeId{ 1 }, Gpu(8));
    queue.Add(cc::RecipeId{ 2 }, Gpu(8));
    queue.Add(cc::RecipeId{ 3 }, Gpu(8));

    EXPECT_THAT(TakeAll(queue), ElementsAre(1u, 2u));
    EXPECT_EQ(queue.Held().GpuBytes, 16u);

    queue.Release(cc::RecipeId{ 1 });
    EXPECT_THAT(TakeAll(queue), ElementsAre(3u));
}

TEST(MemoryQueueTest, WithNoBudgetTheRunsTakeTurns)
{
    cc::MemoryQueue queue;
    queue.Add(cc::RecipeId{ 1 }, Gpu(1));
    queue.Add(cc::RecipeId{ 2 }, Gpu(1));

    EXPECT_THAT(TakeAll(queue), ElementsAre(1u));
    queue.Release(cc::RecipeId{ 1 });
    EXPECT_THAT(TakeAll(queue), ElementsAre(2u));
}

TEST(MemoryQueueTest, ARunLargerThanTheBudgetRunsAlone)
{
    cc::MemoryQueue queue;
    queue.SetGpuBudget(16);
    queue.Add(cc::RecipeId{ 1 }, Gpu(4));
    ASSERT_THAT(TakeAll(queue), ElementsAre(1u));

    // so large that a sum with it would wrap
    queue.Add(cc::RecipeId{ 2 }, Gpu(std::numeric_limits<uint64_t>::max()));
    EXPECT_THAT(TakeAll(queue), IsEmpty());
    queue.Release(cc::RecipeId{ 1 });
    EXPECT_THAT(TakeAll(queue), ElementsAre(2u));

    queue.Add(cc::RecipeId{ 3 }, Gpu(1));
    EXPECT_THAT(TakeAll(queue), IsEmpty());
    queue.Release(cc::RecipeId{ 2 });
    EXPECT_THAT(TakeAll(queue), ElementsAre(3u));
}

TEST(MemoryQueueTest, ASmallRunPassesALargeOneThatCouldNotStartAnyway)
{
    cc::MemoryQueue queue;
    queue.SetGpuBudget(16);
    queue.Add(cc::RecipeId{ 1 }, Gpu(10));
    queue.Add(cc::RecipeId{ 2 }, Gpu(10));
    queue.Add(cc::RecipeId{ 3 }, Gpu(4));

    EXPECT_THAT(TakeAll(queue), ElementsAre(1u, 3u));
}

TEST(MemoryQueueTest, SmallRunsCannotKeepALargeOneWaitingForEver)
{
    cc::MemoryQueue queue;
    queue.SetGpuBudget(16);
    queue.Add(cc::RecipeId{ 1 }, Gpu(10));
    queue.Add(cc::RecipeId{ 2 }, Gpu(14));
    queue.Add(cc::RecipeId{ 3 }, Gpu(4));
    ASSERT_THAT(TakeAll(queue), ElementsAre(1u, 3u));

    // only the run that passed holds the large one back now, so no other may pass
    queue.Release(cc::RecipeId{ 1 });
    queue.Add(cc::RecipeId{ 4 }, Gpu(4));
    EXPECT_THAT(TakeAll(queue), IsEmpty());

    // run 3 is older than run 5 and holds it back, which must not let run 6 pass run 2
    queue.Add(cc::RecipeId{ 5 }, Gpu(14));
    queue.Add(cc::RecipeId{ 6 }, Gpu(4));
    EXPECT_THAT(TakeAll(queue), IsEmpty());
    // RAM is not what run 2 waits for
    queue.Add(cc::RecipeId{ 7 }, Ram(4));
    EXPECT_THAT(TakeAll(queue), ElementsAre(7u));

    queue.Release(cc::RecipeId{ 3 });
    EXPECT_THAT(TakeAll(queue), ElementsAre(2u));
}

TEST(MemoryQueueTest, ASmallRunPassesTheThirdLargeOneWhileTheSecondRuns)
{
    cc::MemoryQueue queue;
    queue.SetGpuBudget(16);
    queue.Add(cc::RecipeId{ 1 }, Gpu(10));
    queue.Add(cc::RecipeId{ 2 }, Gpu(10));
    queue.Add(cc::RecipeId{ 3 }, Gpu(10));
    ASSERT_THAT(TakeAll(queue), ElementsAre(1u));
    queue.Release(cc::RecipeId{ 1 });
    ASSERT_THAT(TakeAll(queue), ElementsAre(2u));

    // run 2 started after 3 joined, and it did not pass 3
    queue.Add(cc::RecipeId{ 4 }, Gpu(4));
    EXPECT_THAT(TakeAll(queue), ElementsAre(4u));
}

TEST(MemoryQueueTest, ARemovedRunMakesWayForTheNext)
{
    cc::MemoryQueue queue;
    queue.SetGpuBudget(16);
    queue.Add(cc::RecipeId{ 1 }, Gpu(4));
    ASSERT_THAT(TakeAll(queue), ElementsAre(1u));
    queue.Add(cc::RecipeId{ 2 }, Gpu(16));
    queue.Add(cc::RecipeId{ 3 }, Gpu(12));
    ASSERT_THAT(TakeAll(queue), ElementsAre(3u));
    queue.Add(cc::RecipeId{ 4 }, Gpu(12));
    queue.Release(cc::RecipeId{ 1 });
    queue.Remove(cc::RecipeId{ 2 });
    EXPECT_THAT(TakeAll(queue), IsEmpty());

    queue.Release(cc::RecipeId{ 3 });
    EXPECT_THAT(TakeAll(queue), ElementsAre(4u));
    EXPECT_EQ(queue.Held().GpuBytes, 12u);
}

TEST(MemoryQueueTest, ASmallerBudgetLetsTheRunsThatStartedFinish)
{
    cc::MemoryQueue queue;
    queue.SetGpuBudget(16);
    queue.Add(cc::RecipeId{ 1 }, Gpu(8));
    queue.Add(cc::RecipeId{ 2 }, Gpu(8));
    ASSERT_THAT(TakeAll(queue), ElementsAre(1u, 2u));

    queue.SetGpuBudget(8);
    queue.Add(cc::RecipeId{ 3 }, Gpu(8));
    queue.Release(cc::RecipeId{ 1 });
    EXPECT_THAT(TakeAll(queue), IsEmpty());
    queue.Release(cc::RecipeId{ 2 });
    EXPECT_THAT(TakeAll(queue), ElementsAre(3u));
}

TEST(MemoryQueueTest, ARunThatWaitsForOneMemoryDoesNotHoldUpTheOther)
{
    cc::MemoryQueue queue;
    queue.SetGpuBudget(16);
    queue.SetRamBudget(16);
    queue.Add(cc::RecipeId{ 1 }, Gpu(10));
    queue.Add(cc::RecipeId{ 2 }, Ram(10));
    queue.Add(cc::RecipeId{ 3 }, Gpu(10));
    queue.Add(cc::RecipeId{ 4 }, Ram(4));

    EXPECT_THAT(TakeAll(queue), ElementsAre(1u, 2u, 4u));
    EXPECT_EQ(queue.Held().GpuBytes, 10u);
    EXPECT_EQ(queue.Held().RamBytes, 14u);
}

TEST(MemoryQueueTest, ARunTakesBothMemoriesOrNone)
{
    cc::MemoryQueue queue;
    queue.SetGpuBudget(16);
    queue.SetRamBudget(16);
    queue.Add(cc::RecipeId{ 1 }, Gpu(10));
    queue.Add(cc::RecipeId{ 2 }, { .GpuBytes = 10, .RamBytes = 10 });
    ASSERT_THAT(TakeAll(queue), ElementsAre(1u));
    EXPECT_EQ(queue.Held().RamBytes, 0u);

    queue.Release(cc::RecipeId{ 1 });
    EXPECT_THAT(TakeAll(queue), ElementsAre(2u));
    EXPECT_EQ(queue.Held().RamBytes, 10u);
}

TEST(MemoryQueueTest, ARunTooLargeForOneMemoryIsAloneOnlyThere)
{
    cc::MemoryQueue queue;
    queue.SetGpuBudget(16);
    queue.SetRamBudget(16);
    queue.Add(cc::RecipeId{ 1 }, Ram(4));
    queue.Add(cc::RecipeId{ 2 }, Gpu(100));
    queue.Add(cc::RecipeId{ 3 }, Gpu(1));
    queue.Add(cc::RecipeId{ 4 }, Ram(4));

    EXPECT_THAT(TakeAll(queue), ElementsAre(1u, 2u, 4u));
}

TEST(MemoryQueueTest, SmallRunsCannotKeepAMixedRunWaitingForEver)
{
    cc::MemoryQueue queue;
    queue.SetGpuBudget(16);
    queue.SetRamBudget(16);
    queue.Add(cc::RecipeId{ 1 }, Gpu(10));
    queue.Add(cc::RecipeId{ 2 }, { .GpuBytes = 14, .RamBytes = 14 });
    queue.Add(cc::RecipeId{ 3 }, Ram(4));
    // run 1 keeps run 2 out anyway, so run 3 passes
    ASSERT_THAT(TakeAll(queue), ElementsAre(1u, 3u));

    // only run 3 keeps it out now, and through RAM alone
    queue.Release(cc::RecipeId{ 1 });
    queue.Add(cc::RecipeId{ 4 }, Ram(4));
    queue.Add(cc::RecipeId{ 5 }, Gpu(4));
    EXPECT_THAT(TakeAll(queue), IsEmpty());

    queue.Release(cc::RecipeId{ 3 });
    EXPECT_THAT(TakeAll(queue), ElementsAre(2u));
}

TEST(MemoryQueueTest, SmallRunsCannotPassTheFirstRunThatWaitsForTheirMemory)
{
    cc::MemoryQueue queue;
    queue.SetGpuBudget(16);
    queue.SetRamBudget(16);
    queue.Add(cc::RecipeId{ 1 }, Gpu(10));
    queue.Add(cc::RecipeId{ 2 }, Gpu(10));
    queue.Add(cc::RecipeId{ 3 }, Ram(4));
    ASSERT_THAT(TakeAll(queue), ElementsAre(1u, 3u));
    queue.Add(cc::RecipeId{ 4 }, Ram(14));
    queue.Add(cc::RecipeId{ 5 }, Ram(4));
    // run 3 is older than run 4 and keeps it out, so run 5 may pass
    ASSERT_THAT(TakeAll(queue), ElementsAre(5u));

    // run 2 is the oldest and waits for GPU memory. for RAM, the first in line is run 4
    queue.Release(cc::RecipeId{ 3 });
    queue.Add(cc::RecipeId{ 6 }, Ram(4));
    EXPECT_THAT(TakeAll(queue), IsEmpty());

    queue.Release(cc::RecipeId{ 5 });
    EXPECT_THAT(TakeAll(queue), ElementsAre(4u));
}

TEST(MemoryQueueTest, TheDefaultRamBudgetLeavesAnEighthOfTheMachineFree)
{
    using foundation::system::SystemMemory;

    const SystemMemory calm{ .TotalRamBytes = 32, .AvailableRamBytes = 20, .CommitLimitBytes = 100, .AvailableCommitBytes = 80 };
    EXPECT_EQ(cc::DefaultRamBudget(calm), 16u);

    const SystemMemory fullPageFile{ .TotalRamBytes = 32, .AvailableRamBytes = 20, .CommitLimitBytes = 40, .AvailableCommitBytes = 10 };
    EXPECT_EQ(cc::DefaultRamBudget(fullPageFile), 6u);

    const SystemMemory busy{ .TotalRamBytes = 32, .AvailableRamBytes = 3, .CommitLimitBytes = 100, .AvailableCommitBytes = 80 };
    EXPECT_EQ(cc::DefaultRamBudget(busy), 0u);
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

TEST(MemoryPressureTest, NoRunStartsWhileTheMachineIsLow)
{
    MemoryFixture fixture;
    cc::Root running{ *fixture.Executor };
    cc::Root free{ *fixture.Executor };
    cc::Root small{ *fixture.Executor };
    running.Retarget(fixture.Large, cc::Transience::Committed);
    fixture.Scheduler.Tick();
    EXPECT_EQ(fixture.Executor->CheckMemory(MachineWith(100), ProcessWith(0)).Pressure, cc::MemoryPressure::MachineIsLow);

    // Free states no memory, and Small would fit
    free.Retarget(fixture.Free, cc::Transience::Committed);
    small.Retarget(fixture.Small, cc::Transience::Committed);
    fixture.Scheduler.Tick();
    EXPECT_THAT(g_Heavy.Started, ElementsAre(k_Large));
    EXPECT_EQ(running.View().State, cc::TargetState::Running);
    EXPECT_EQ(free.View().State, cc::TargetState::WaitingForMemory);

    // the end of a run is no reason to start another
    g_Heavy.Finish = { k_Large };
    fixture.Scheduler.Tick();
    EXPECT_EQ(running.View().State, cc::TargetState::Succeeded);
    EXPECT_THAT(g_Heavy.Started, ElementsAre(k_Large));

    EXPECT_EQ(fixture.Executor->CheckMemory(MachineWith(k_CalmBytes), ProcessWith(0)).Pressure, cc::MemoryPressure::Normal);
    fixture.Scheduler.Tick();
    EXPECT_THAT(g_Heavy.Started, ElementsAre(k_Large, k_Free, k_Small));
    EXPECT_EQ(fixture.Executor->GpuMemoryInUse(), 4 * k_BytesPerUnit);
}

TEST(MemoryPressureTest, ARunThatWaitsForThePressureToEndCanBeCancelled)
{
    MemoryFixture fixture;
    fixture.Executor->CheckMemory(MachineWith(100), ProcessWith(0));
    cc::Root source{ *fixture.Executor };
    source.Retarget(fixture.Free, cc::Transience::Transient);
    EXPECT_TRUE(fixture.Executor->Idle());

    source.Clear();
    fixture.Executor->CheckMemory(MachineWith(k_CalmBytes), ProcessWith(0));
    fixture.Scheduler.Tick();
    EXPECT_THAT(g_Heavy.Started, IsEmpty());
    EXPECT_EQ(cctest::Counts().Number, 0);
}

TEST(MemoryPressureTest, ThePressureEndsLaterThanItStarts)
{
    MemoryFixture fixture;
    const auto pressureWith = [&fixture](uint64_t available_bytes)
    {
        return fixture.Executor->CheckMemory(MachineWith(available_bytes), ProcessWith(0)).Pressure;
    };

    // it starts below a sixteenth and ends at an eighth
    EXPECT_EQ(pressureWith(1'000), cc::MemoryPressure::Normal);
    EXPECT_EQ(pressureWith(999), cc::MemoryPressure::MachineIsLow);
    EXPECT_EQ(pressureWith(1'999), cc::MemoryPressure::MachineIsLow);
    EXPECT_EQ(pressureWith(2'000), cc::MemoryPressure::Normal);
    EXPECT_EQ(pressureWith(1'999), cc::MemoryPressure::Normal);
}

TEST(MemoryPressureTest, AFullPageFileIsPressureToo)
{
    MemoryFixture fixture;
    foundation::system::SystemMemory machine = MachineWith(k_CalmBytes);
    machine.AvailableCommitBytes = 999;

    EXPECT_EQ(fixture.Executor->CheckMemory(machine, ProcessWith(0)).Pressure, cc::MemoryPressure::MachineIsLow);
}

TEST(MemoryPressureTest, OnlyMemoryThatTheExecutorCannotExplainCountsAsALeak)
{
    MemoryFixture fixture;
    fixture.Executor->SetUnexplainedMemoryLimit(4'000);
    cc::Root running{ *fixture.Executor };
    running.Retarget(fixture.Ram, cc::Transience::Committed);
    fixture.Scheduler.Tick();
    // the Number is the one result, and Ram runs
    constexpr uint64_t k_Explained = k_RamBytes + sizeof(float);
    const foundation::system::SystemMemory calm = MachineWith(k_CalmBytes);

    const cc::MemoryReport atLimit = fixture.Executor->CheckMemory(calm, ProcessWith(k_Explained + 4'000));
    EXPECT_EQ(atLimit.Pressure, cc::MemoryPressure::Normal);
    EXPECT_EQ(atLimit.ResultBytes, sizeof(float));
    EXPECT_EQ(atLimit.RunningBytes, k_RamBytes);
    EXPECT_EQ(atLimit.UnexplainedBytes, 4'000u);

    EXPECT_EQ(fixture.Executor->CheckMemory(calm, ProcessWith(k_Explained + 4'001)).Pressure, cc::MemoryPressure::ProcessIsLarge);
    EXPECT_EQ(fixture.Executor->CheckMemory(calm, ProcessWith(k_Explained + 3'001)).Pressure, cc::MemoryPressure::ProcessIsLarge);
    EXPECT_EQ(fixture.Executor->CheckMemory(calm, ProcessWith(k_Explained + 3'000)).Pressure, cc::MemoryPressure::Normal);
    // a run can use less than it stated
    EXPECT_EQ(fixture.Executor->CheckMemory(calm, ProcessWith(10)).UnexplainedBytes, 0u);
}

TEST(MemoryPressureTest, PressureFreesEveryResultThatNobodyWants)
{
    MemoryFixture fixture;
    fixture.Executor->SetTransientBudget(cc::k_DefaultTransientBudgetBytes);
    cc::Root shown{ *fixture.Executor };
    g_Heavy.Finish = { k_Free, k_Small };
    shown.Retarget(fixture.Small, cc::Transience::Transient);
    fixture.Scheduler.Tick();
    shown.Retarget(fixture.Free, cc::Transience::Transient);
    fixture.Scheduler.Tick();
    // the Number, Small and Free
    ASSERT_EQ(fixture.Executor->Artifacts().HeapBytes(), 3 * sizeof(float));

    fixture.Executor->CheckMemory(MachineWith(100), ProcessWith(0));
    EXPECT_EQ(fixture.Executor->Artifacts().HeapBytes(), sizeof(float));
    EXPECT_FALSE(shown.View().Stale);

    // the budget is back when the pressure ends
    fixture.Executor->CheckMemory(MachineWith(k_CalmBytes), ProcessWith(0));
    shown.Retarget(fixture.Small, cc::Transience::Transient);
    fixture.Scheduler.Tick();
    EXPECT_EQ(fixture.Executor->Artifacts().HeapBytes(), 3 * sizeof(float));
}

TEST(MemoryPressureTest, TheMessageTellsWhichOfTheTwoItIs)
{
    constexpr uint64_t k_Gigabyte = 1ull << 30;
    cc::MemoryReport report
    {
        .Pressure = cc::MemoryPressure::MachineIsLow,
        .MachineRamBytes = 32 * k_Gigabyte,
        .AvailableRamBytes = k_Gigabyte,
        .ProcessBytes = 12 * k_Gigabyte,
        .UnexplainedBytes = 9 * k_Gigabyte,
    };
    EXPECT_THAT(cc::MessageOf(report), testing::HasSubstr("1.0 of 32.0 GB are free"));
    report.Pressure = cc::MemoryPressure::ProcessIsLarge;
    EXPECT_THAT(cc::MessageOf(report), testing::HasSubstr("9.0 GB"));
    report.Pressure = cc::MemoryPressure::Normal;
    EXPECT_THAT(cc::MessageOf(report), IsEmpty());
}

TEST(MemoryPressureTest, TheNumbersComeFromThisMachine)
{
    MemoryFixture fixture;
    const std::optional<foundation::system::SystemMemory> machine = foundation::system::QuerySystemMemory();
    ASSERT_TRUE(machine.has_value());
    const cc::MemoryReport report = fixture.Executor->CheckMemory();

    EXPECT_NE(report.Pressure, cc::MemoryPressure::Invalid);
    EXPECT_EQ(report.MachineRamBytes, machine->TotalRamBytes);
    EXPECT_GT(report.ProcessBytes, 0u);
    EXPECT_NE(report.Pressure, cc::MemoryPressure::ProcessIsLarge) << cc::MessageOf(report);
}

TEST(RetryTest, ARetryRunsTheFailedInputAgainForEveryRootThatItStopped)
{
    MemoryFixture fixture;
    cc::Root below{ *fixture.Executor };
    cc::Root large{ *fixture.Executor };
    cc::Root alsoLarge{ *fixture.Executor };
    cc::Root other{ *fixture.Executor };
    below.Retarget(fixture.Below, cc::Transience::Transient);
    large.Retarget(fixture.Large, cc::Transience::Transient);
    alsoLarge.Retarget(fixture.Large, cc::Transience::Transient);
    other.Retarget(fixture.TooMuchRam, cc::Transience::Transient);
    g_Heavy.Fail = { k_Large };
    fixture.Scheduler.Tick();
    ASSERT_EQ(below.View().Error.Code, cc::ContentErrorCode::InputFailed);
    ASSERT_EQ(large.View().Error.Code, cc::ContentErrorCode::KindFailed);

    g_Heavy.Fail = {};
    g_Heavy.Finish = { k_Large, k_Below };
    below.Retry();
    EXPECT_EQ(below.View().Error.Code, cc::ContentErrorCode::Invalid);
    EXPECT_EQ(large.View().Error.Code, cc::ContentErrorCode::Invalid);
    fixture.Scheduler.Tick();

    EXPECT_THAT(g_Heavy.Started, ElementsAre(k_Large, k_Large, k_Below));
    EXPECT_EQ(below.View().State, cc::TargetState::Succeeded);
    EXPECT_FALSE(large.View().Stale);
    EXPECT_FALSE(alsoLarge.View().Stale);
    EXPECT_EQ(other.View().State, cc::TargetState::Failed);

    // a row that was counted wrongly would keep its result
    below.Clear();
    large.Clear();
    EXPECT_EQ(large.View().Outputs.size(), 1u);
    alsoLarge.Clear();
    EXPECT_EQ(fixture.Executor->UnusedTransientBytes(), 0u);
    fixture.Scheduler.Tick();
    large.Retarget(fixture.Large, cc::Transience::Transient);
    fixture.Scheduler.Tick();
    EXPECT_THAT(g_Heavy.Started, ElementsAre(k_Large, k_Large, k_Below, k_Large));
}

TEST(RetryTest, ARetryDoesNothingWithoutAFailure)
{
    MemoryFixture fixture;
    cc::Root root{ *fixture.Executor };
    root.Retry();
    root.Retarget(fixture.Large, cc::Transience::Transient);
    fixture.Scheduler.Tick();
    root.Retry();
    g_Heavy.Finish = { k_Large };
    fixture.Scheduler.Tick();
    root.Retry();
    fixture.Scheduler.Tick();

    EXPECT_THAT(g_Heavy.Started, ElementsAre(k_Large));
    EXPECT_EQ(root.View().State, cc::TargetState::Succeeded);
}

TEST(RetryTest, ARunThatFailsAgainReportsANewFailure)
{
    MemoryFixture fixture;
    cc::Root root{ *fixture.Executor };
    root.Retarget(fixture.TooMuchRam, cc::Transience::Transient);
    fixture.Scheduler.Tick();
    const cc::FailureId first = root.View().Error.Failure;

    root.Retry();
    fixture.Scheduler.Tick();

    EXPECT_EQ(root.View().State, cc::TargetState::Failed);
    EXPECT_NE(root.View().Error.Failure, first);
}

TEST(RamBudgetTest, ARunWaitsUntilItsRamFits)
{
    MemoryFixture fixture;
    fixture.Executor->SetRamBudget(k_RamBytes * 3 / 2);
    cc::Root first{ *fixture.Executor };
    cc::Root second{ *fixture.Executor };
    cc::Root gpu{ *fixture.Executor };
    first.Retarget(fixture.Ram, cc::Transience::Committed);
    second.Retarget(fixture.OtherRam, cc::Transience::Committed);
    gpu.Retarget(fixture.Large, cc::Transience::Committed);
    fixture.Scheduler.Tick();

    EXPECT_THAT(g_Heavy.Started, ElementsAre(k_Ram, k_Large));
    EXPECT_EQ(second.View().State, cc::TargetState::WaitingForMemory);
    EXPECT_EQ(fixture.Executor->RamInUse(), k_RamBytes);
    EXPECT_EQ(fixture.Executor->GpuMemoryInUse(), 10 * k_BytesPerUnit);

    g_Heavy.Finish = { k_Ram };
    fixture.Scheduler.Tick();
    EXPECT_THAT(g_Heavy.Started, ElementsAre(k_Ram, k_Large, k_OtherRam));
}

TEST(RamBudgetTest, ALargerRamBudgetStartsAWaitingRun)
{
    MemoryFixture fixture;
    fixture.Executor->SetRamBudget(k_RamBytes);
    cc::Root first{ *fixture.Executor };
    cc::Root second{ *fixture.Executor };
    first.Retarget(fixture.Ram, cc::Transience::Committed);
    second.Retarget(fixture.OtherRam, cc::Transience::Committed);
    fixture.Scheduler.Tick();
    ASSERT_THAT(g_Heavy.Started, ElementsAre(k_Ram));

    fixture.Executor->SetRamBudget(2 * k_RamBytes);
    fixture.Scheduler.Tick();
    EXPECT_THAT(g_Heavy.Started, ElementsAre(k_Ram, k_OtherRam));
}

TEST(RamBudgetTest, ABudgetOfZeroStaysZero)
{
    MemoryFixture fixture;
    fixture.Executor->SetRamBudget(0);
    cc::Root first{ *fixture.Executor };
    cc::Root second{ *fixture.Executor };
    first.Retarget(fixture.Ram, cc::Transience::Committed);
    second.Retarget(fixture.OtherRam, cc::Transience::Committed);
    fixture.Scheduler.Tick();

    EXPECT_THAT(g_Heavy.Started, ElementsAre(k_Ram));
}

TEST(RamBudgetTest, WithoutACallTheBudgetComesFromTheMachine)
{
    const std::optional<foundation::system::SystemMemory> memory = foundation::system::QuerySystemMemory();
    ASSERT_TRUE(memory.has_value());

    if (cc::DefaultRamBudget(*memory) < k_BytesPerUnit)
    {
        GTEST_SKIP() << "too little RAM is available to prove it";
    }

    MemoryFixture fixture;
    cc::Root first{ *fixture.Executor };
    cc::Root second{ *fixture.Executor };
    first.Retarget(fixture.Ram, cc::Transience::Committed);
    second.Retarget(fixture.OtherRam, cc::Transience::Committed);
    fixture.Scheduler.Tick();

    EXPECT_THAT(g_Heavy.Started, ElementsAre(k_Ram, k_OtherRam));
}

TEST(RamBudgetTest, ARunThatNeedsMoreRamThanTheMachineHasFailsWithAMessage)
{
    MemoryFixture fixture;
    cc::Root running{ *fixture.Executor };
    cc::Root refused{ *fixture.Executor };
    running.Retarget(fixture.Ram, cc::Transience::Committed);
    refused.Retarget(fixture.BelowTooMuch, cc::Transience::Committed);
    fixture.Scheduler.Tick();

    // it does not wait for the run that holds RAM
    EXPECT_THAT(g_Heavy.Started, ElementsAre(k_Ram));
    EXPECT_EQ(fixture.Executor->RamInUse(), k_RamBytes);
    const cc::ContentError error = refused.View().Error;
    ASSERT_EQ(error.Code, cc::ContentErrorCode::InputFailed);
    EXPECT_EQ(error.Origin, fixture.TooMuchRam);
    const std::span<const cc::Diagnostic> diagnostics = fixture.Executor->FailureDiagnostics(error.Failure);
    ASSERT_EQ(diagnostics.size(), 1u);
    EXPECT_EQ(diagnostics[0].Code, cc::DiagnosticCode::NotEnoughRam);
    EXPECT_THAT(diagnostics[0].Message, testing::HasSubstr("memorytest.Heavy"));
}

namespace
{
    uint64_t HeavyKind::RamBytes(const Params& params, const cc::Inputs&)
    {
        return params.RamBytes;
    }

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
            const uint32_t node = cctest::AddNode(graph, HeavyKind::Name, cc::ParamsBox::Make(HeavyParams{ tag, units, 0 }));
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
        const auto addRam = [&graph](int32_t tag, uint64_t bytes, uint32_t source)
        {
            const uint32_t node = cctest::AddNode(graph, HeavyKind::Name, cc::ParamsBox::Make(HeavyParams{ tag, 0, bytes }));
            cctest::Connect(graph, source, "Value", node, "Source");

            return node;
        };
        const uint32_t ram = addRam(k_Ram, k_RamBytes, number);
        const uint32_t otherRam = addRam(k_OtherRam, k_RamBytes, number);
        const uint32_t belowRam = addRam(k_BelowRam, k_RamBytes, ram);
        const uint32_t tooMuchRam = addRam(k_TooMuchRam, std::numeric_limits<uint64_t>::max(), number);
        const uint32_t belowTooMuch = addRam(k_BelowRam, k_RamBytes, tooMuchRam);

        const auto ingest = cc::Ingest(graph, registry, recipes);

        if (!ingest.has_value())
        {
            ADD_FAILURE() << "the test graph was refused";
            std::abort();
        }

        openGraph = *ingest;
        const std::vector<cc::RecipeId>& ids = ingest->NodeRecipes;
        Large = ids[large];
        OtherLarge = ids[otherLarge];
        Small = ids[small];
        Free = ids[free];
        Below = ids[below];
        Huge = ids[huge];
        SizedByInput = ids[sizedByInput];
        Ram = ids[ram];
        OtherRam = ids[otherRam];
        BelowRam = ids[belowRam];
        TooMuchRam = ids[tooMuchRam];
        BelowTooMuch = ids[belowTooMuch];

        Executor = std::make_unique<cc::Executor>(Scheduler, registry, recipes);
        Executor->SetTransientBudget(0);
        Executor->SetGpuMemoryBudget(k_Budget);
    }

    MemoryFixture::~MemoryFixture()
    {
        g_Heavy.Finish = { k_Large, k_OtherLarge, k_Small, k_Free, k_Below, k_Huge, k_SizedByInput,
                           k_Ram, k_OtherRam, k_BelowRam };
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

    cc::MemoryAmounts Gpu(uint64_t bytes)
    {
        return cc::MemoryAmounts{ .GpuBytes = bytes };
    }

    cc::MemoryAmounts Ram(uint64_t bytes)
    {
        return cc::MemoryAmounts{ .RamBytes = bytes };
    }

    foundation::system::SystemMemory MachineWith(uint64_t available_bytes)
    {
        return foundation::system::SystemMemory
        {
            .TotalRamBytes = k_MachineBytes,
            .AvailableRamBytes = available_bytes,
            .CommitLimitBytes = 3 * k_MachineBytes,
            .AvailableCommitBytes = 2 * k_MachineBytes,
        };
    }

    foundation::system::ProcessMemory ProcessWith(uint64_t committed_bytes)
    {
        return foundation::system::ProcessMemory{ .CommittedBytes = committed_bytes };
    }

    std::vector<uint32_t> TakeAll(cc::MemoryQueue& queue)
    {
        std::vector<uint32_t> taken;

        while (const std::optional<cc::RecipeId> next = queue.TakeNext())
        {
            taken.push_back(next->Value);
        }

        return taken;
    }
}
