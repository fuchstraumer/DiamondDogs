#include <gtest/gtest.h>

#include "test_executor_kinds.hpp"
#include "test_kinds.hpp"
#include "ArtifactStore.hpp"
#include "ContentTypes.hpp"
#include "Executor.hpp"
#include "ExecutorTypes.hpp"
#include "Ingest.hpp"
#include "KindRegistry.hpp"
#include "ParamsBox.hpp"
#include "RecipeTable.hpp"
#include "async/Scheduler.hpp"
#include "async/Task.hpp"
#include "content/Key.hpp"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

using foundation::content::RecipeKey;

// Which results a new driver or another card makes again. The rule: a result of the GPU is made again after a driver
// change, a kind can keep its results over a driver change, and two cards never share one.

namespace
{
    constexpr int32_t k_MaxTicks = 100;

    int32_t g_Runs{ 0 };

    // a CPU output that is made with GPU memory, stored on disk
    struct GpuMadeKind
    {
        static constexpr std::string_view Name{ "identitytest.Made" };
        static constexpr uint32_t Version{ 1 };
        static constexpr cc::StoreUse StoreUsage{ cc::StoreUse::Disk };
        static constexpr uint64_t ParamsSchema{ 14912191735577283144ull };
        using Params = cctest::NumberParams;
        static constexpr std::array<cc::Slot, 0> Slots{};
        static constexpr std::array Outputs
        {
            cc::Output{ "Value", cc::ArtifactKind::CpuBytes },
        };

        static uint64_t GpuMemoryBytes(const Params&, const cc::Inputs&)
        {
            return 0;
        }

        static foundation::Task<cc::KindResult> Run(const Params& params, cc::Inputs, cc::Context& context)
        {
            ++g_Runs;
            context.SetOutput(0, cctest::MakeFloatArtifact(params.Value));

            co_return cc::KindResult{ .Status = cc::KindStatus::Succeeded };
        }
    };

    struct KeptKind : GpuMadeKind
    {
        static constexpr std::string_view Name{ "identitytest.Kept" };
        static constexpr cc::GpuUse GpuUsage{ cc::GpuUse::CardOnly };
    };

    struct DeniesTheGpuKind : GpuMadeKind
    {
        static constexpr cc::GpuUse GpuUsage{ cc::GpuUse::NoGpu };
    };

    struct ReadsAnImageKind : cctest::OffsetKind
    {
        static constexpr std::array Slots
        {
            cc::Slot{ "Source", cc::SlotUse::Required, cc::ArtifactKind::GpuImage },
        };
    };

    // starts a program that uses the GPU, for example
    struct StatesItKind : cctest::NumberKind
    {
        static constexpr cc::GpuUse GpuUsage{ cc::GpuUse::CardOnly };
    };

    static_assert(!cc::Kind<DeniesTheGpuKind>);
    static_assert(cc::Kind<StatesItKind>);
    static_assert(cc::detail::GpuUseOf<cctest::NumberKind>() == cc::GpuUse::NoGpu);
    static_assert(cc::detail::GpuUseOf<GpuMadeKind>() == cc::GpuUse::CardAndDriver);
    static_assert(cc::detail::GpuUseOf<ReadsAnImageKind>() == cc::GpuUse::CardAndDriver);
    static_assert(cc::detail::GpuUseOf<StatesItKind>() == cc::GpuUse::CardOnly);

    // Number, Made -> Offset, Kept -> Offset
    struct Keys
    {
        RecipeKey Number;
        RecipeKey Made;
        RecipeKey BelowMade;
        RecipeKey Kept;
        RecipeKey BelowKept;
    };

    // One session of a program on this card and driver.
    class Session
    {
    public:
        Session(std::string_view card, std::string_view driver);

        [[nodiscard]] Keys AllKeys() const;
        // Commits the result below Made and the one below Kept with a store in this folder, and returns the runs.
        int32_t CountRuns(const std::filesystem::path& folder);

    private:
        cc::KindRegistry registry;
        cc::RecipeTable recipes;
        cc::IngestResult open;
    };
}

TEST(GpuIdentityTest, ANewDriverChangesTheKeysOfGpuResultsAndOfWhatReadsThem)
{
    const Keys before = Session{ "card", "driver 1" }.AllKeys();
    const Keys after = Session{ "card", "driver 2" }.AllKeys();

    EXPECT_EQ(before.Number, after.Number);
    EXPECT_NE(before.Made, after.Made);
    // a CPU kind, which reads the result of the GPU
    EXPECT_NE(before.BelowMade, after.BelowMade);
    EXPECT_EQ(before.Kept, after.Kept);
    EXPECT_EQ(before.BelowKept, after.BelowKept);
}

TEST(GpuIdentityTest, AnotherCardSharesNoGpuResult)
{
    const Keys here = Session{ "card 1", "driver" }.AllKeys();
    const Keys there = Session{ "card 2", "driver" }.AllKeys();

    EXPECT_EQ(here.Number, there.Number);
    EXPECT_NE(here.Made, there.Made);
    EXPECT_NE(here.Kept, there.Kept);
    EXPECT_NE(here.BelowKept, there.BelowKept);
}

TEST(GpuIdentityTest, AReturnToTheOldDriverFindsTheOldResults)
{
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "dd_cc_store" /
                                         ("identity" + std::to_string(std::random_device{}()));

    EXPECT_EQ(Session("card", "driver 1").CountRuns(folder), 2);
    EXPECT_EQ(Session("card", "driver 1").CountRuns(folder), 0);
    // Made only
    EXPECT_EQ(Session("card", "driver 2").CountRuns(folder), 1);
    EXPECT_EQ(Session("card", "driver 1").CountRuns(folder), 0);
    EXPECT_EQ(Session("other card", "driver 1").CountRuns(folder), 2);

    std::error_code error;
    std::filesystem::remove_all(folder, error);
}

namespace
{
    Session::Session(std::string_view card, std::string_view driver)
    {
        const bool allRegistered = registry.Register<cctest::NumberKind>().has_value() &&
                                   registry.Register<cctest::OffsetKind>().has_value() &&
                                   registry.Register<GpuMadeKind>().has_value() &&
                                   registry.Register<KeptKind>().has_value();
        EXPECT_TRUE(allRegistered);
        registry.SetGpuIdentity(cc::GpuIdentity{ .Card = std::string{ card }, .Driver = std::string{ driver } });
        registry.Freeze();

        const cc::ParamsBox one = cc::ParamsBox::Make(cctest::NumberParams{ 1.0f });
        const cc::ParamsBox delta = cc::ParamsBox::Make(cctest::DeltaParams{ 1.0f });
        cc::AuthoredGraph graph;
        cctest::AddNode(graph, cctest::NumberKind::Name, one);
        const uint32_t made = cctest::AddNode(graph, GpuMadeKind::Name, one);
        const uint32_t belowMade = cctest::AddNode(graph, cctest::OffsetKind::Name, delta);
        const uint32_t kept = cctest::AddNode(graph, KeptKind::Name, one);
        const uint32_t belowKept = cctest::AddNode(graph, cctest::OffsetKind::Name, delta);
        cctest::Connect(graph, made, "Value", belowMade, "Source");
        cctest::Connect(graph, kept, "Value", belowKept, "Source");
        auto ingest = cc::Ingest(graph, registry, recipes);

        if (!ingest.has_value())
        {
            ADD_FAILURE() << "the test graph was refused";
            std::abort();
        }

        open = std::move(*ingest);
    }

    Keys Session::AllKeys() const
    {
        const auto keyOf = [this](size_t node)
        {
            return recipes.Get(open.NodeRecipes[node]).Key;
        };

        return Keys{ keyOf(0), keyOf(1), keyOf(2), keyOf(3), keyOf(4) };
    }

    int32_t Session::CountRuns(const std::filesystem::path& folder)
    {
        g_Runs = 0;
        const auto store = cc::ArtifactStore::Open(cc::StoreOptions{ .Folder = folder, .MinFreeDiskBytes = 0 });
        EXPECT_TRUE(store.has_value());
        foundation::Scheduler scheduler;
        cc::Executor executor{ scheduler, registry, recipes };
        executor.UseStore(**store);

        {
            cc::Root made{ executor };
            cc::Root kept{ executor };
            made.Retarget(open.NodeRecipes[2], cc::Transience::Committed);
            kept.Retarget(open.NodeRecipes[4], cc::Transience::Committed);

            for (int32_t tick = 0; tick < k_MaxTicks && !executor.Idle(); ++tick)
            {
                scheduler.Tick();
            }

            EXPECT_EQ(made.View().Shown, open.NodeRecipes[2]);
            EXPECT_EQ(kept.View().Shown, open.NodeRecipes[4]);
        }

        executor.Shutdown();
        scheduler.Tick();

        return g_Runs;
    }
}
