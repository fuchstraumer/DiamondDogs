#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include "test_kinds.hpp"
#include "ArtifactTable.hpp"
#include "ContentTypes.hpp"
#include "Executor.hpp"
#include "ExecutorTypes.hpp"
#include "Ingest.hpp"
#include "KindRegistry.hpp"
#include "ParamsBox.hpp"
#include "RecipeTable.hpp"
#include "async/Scheduler.hpp"
#include "async/Task.hpp"
#include "reflect/Describe.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

using testing::ElementsAre;
using testing::IsEmpty;

// The GPU seam of the core, with no GPU (the module README, section "GPU kinds"): the artifact table gives each freed
// GPU artifact back to its owner once, a run sees its recipe and the batch, and a run that fails or leaves an output
// unset gives its GPU outputs back at once.
namespace
{
    constexpr int32_t k_MaxTicks = 100;

    // what the test kinds do
    constexpr uint32_t k_MakeGpu = 0;
    constexpr uint32_t k_MakeGpuThenFail = 1;

    // Records each GPU artifact that the table or the executor gives back.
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

        void ReportRunsTo(cc::GpuRunListener* listener) override
        {
            Listener = listener;
        }

        uint64_t AvailableGpuBytes() const override
        {
            return AvailableBytes;
        }

        std::vector<uint32_t> Released;
        cc::GpuRunListener* Listener{ nullptr };
        uint64_t AvailableBytes{ 0 };
    };

    // What one run of a test kind saw.
    struct SeenRun
    {
        cc::RecipeId Recipe;
        cc::GpuBatch* Batch{ nullptr };
    };

    // The runs of the current test, and the next GpuArtifactId to hand out. The fixture resets both.
    std::vector<SeenRun> g_Runs;
    uint32_t g_NextGpuId{ 1 };

    struct MakeParams
    {
        uint32_t Mode{ k_MakeGpu };
    };

    struct PairParams
    {
    };

    // no inputs; one GpuImage output, which the run makes up (there is no GPU)
    struct MakeKind
    {
        static constexpr std::string_view Name{ "gputest.Make" };
        static constexpr uint32_t Version{ 1 };
        using Params = MakeParams;
        static constexpr std::array<cc::Slot, 0> Slots{};
        static constexpr std::array Outputs
        {
            cc::Output{ "Image", cc::ArtifactKind::GpuImage },
        };

        static foundation::Task<cc::KindResult> Run(const Params& params, cc::Inputs inputs, cc::Context& context);
    };

    // no inputs; two GpuImage outputs, and the run sets only the first
    struct PairKind
    {
        static constexpr std::string_view Name{ "gputest.Pair" };
        static constexpr uint32_t Version{ 1 };
        using Params = PairParams;
        static constexpr std::array<cc::Slot, 0> Slots{};
        static constexpr std::array Outputs
        {
            cc::Output{ "First", cc::ArtifactKind::GpuImage },
            cc::Output{ "Second", cc::ArtifactKind::GpuImage },
        };

        static foundation::Task<cc::KindResult> Run(const Params& params, cc::Inputs inputs, cc::Context& context);
    };

    // An executor with a GPU seam whose batch is a stand-in address (the core never dereferences it) and whose owner
    // belongs to the test, so that the test can read the owner after the executor is gone.
    class SeamFixture
    {
    public:
        explicit SeamFixture(RecordingOwner& owner);
        ~SeamFixture();
        SeamFixture(const SeamFixture&) = delete;
        SeamFixture& operator=(const SeamFixture&) = delete;

        // A refusal fails the test, and the id is invalid.
        cc::RecipeId IngestOne(std::string_view kind_name, cc::ParamsBox params);
        void TickUntilIdle();
        cc::Executor& GetExecutor();
        cc::GpuBatch* Batch() noexcept;

    private:
        int32_t batchStandIn{ 0 };
        cc::KindRegistry registry;
        cc::RecipeTable recipes;
        std::vector<cc::IngestResult> openGraphs;
        foundation::Scheduler scheduler;
        std::unique_ptr<cc::Executor> executor;
    };

    cc::Artifact MakeGpuArtifact();
    cc::KindRegistry MakeSeamTestRegistry();
}

namespace foundation::reflect
{
    template<>
    struct Describe<MakeParams>
    {
        using T = MakeParams;

        static constexpr std::string_view Name = "gputest.MakeParams";
        static constexpr std::tuple Fields
        {
            Field<T, uint32_t>{ "Mode", &T::Mode },
        };
    };

    template<>
    struct Describe<PairParams>
    {
        static constexpr std::string_view Name = "gputest.PairParams";
        static constexpr std::tuple Fields{};
    };
}

TEST(ArtifactTableGpuTest, TheLastReleaseOfAGpuArtifactGoesToTheOwnerOnce)
{
    RecordingOwner owner;
    cc::ArtifactTable table{ owner };

    cc::Artifact artifact;
    artifact.Kind = cc::ArtifactKind::GpuImage;
    artifact.Gpu = cc::GpuArtifactId{ 7 };

    const cc::ArtifactRef ref = table.Add(artifact);
    table.Hold(ref);
    table.Release(ref);

    EXPECT_THAT(owner.Released, IsEmpty());

    table.Release(ref);

    EXPECT_THAT(owner.Released, ElementsAre(7u));
    EXPECT_FALSE(table.IsLive(ref));
}

TEST(ArtifactTableGpuTest, ACpuArtifactNeverReachesTheOwner)
{
    RecordingOwner owner;
    cc::ArtifactTable table{ owner };

    cc::Artifact artifact;
    artifact.Kind = cc::ArtifactKind::CpuBytes;
    artifact.Bytes.assign(4, std::byte{ 1 });

    const cc::ArtifactRef ref = table.Add(artifact);
    table.Release(ref);

    EXPECT_THAT(owner.Released, IsEmpty());
}

TEST(GpuSeamTest, ARunSeesItsRecipeAndTheBatchAndTheExecutorGivesItsOutputBackAtTheEnd)
{
    RecordingOwner owner;
    cc::GpuBatch* batch = nullptr;
    cc::RecipeId recipe;

    {
        SeamFixture fixture{ owner };
        batch = fixture.Batch();
        recipe = fixture.IngestOne(MakeKind::Name, cc::ParamsBox::Make(MakeParams{ k_MakeGpu }));
        ASSERT_NE(recipe, cc::RecipeId{});

        cc::Root root{ fixture.GetExecutor() };
        root.Retarget(recipe, cc::Transience::Committed);
        fixture.TickUntilIdle();

        const cc::RootView view = root.View();

        ASSERT_EQ(view.Shown, recipe);
        ASSERT_EQ(view.Outputs.size(), 1u);

        const cc::Artifact& shown = fixture.GetExecutor().Artifacts().Get(view.Outputs[0]);

        EXPECT_EQ(shown.Kind, cc::ArtifactKind::GpuImage);
        EXPECT_EQ(shown.Gpu, cc::GpuArtifactId{ 1 });
        // the row and the root still hold it
        EXPECT_THAT(owner.Released, IsEmpty());
    }

    ASSERT_EQ(g_Runs.size(), 1u);
    EXPECT_EQ(g_Runs[0].Recipe, recipe);
    EXPECT_EQ(g_Runs[0].Batch, batch);
    EXPECT_NE(batch, nullptr);
    EXPECT_THAT(owner.Released, ElementsAre(1u));
}

TEST(GpuSeamTest, AFailedRunGivesItsGpuOutputBackAtOnce)
{
    RecordingOwner owner;
    SeamFixture fixture{ owner };
    const cc::RecipeId recipe = fixture.IngestOne(MakeKind::Name, cc::ParamsBox::Make(MakeParams{ k_MakeGpuThenFail }));
    ASSERT_NE(recipe, cc::RecipeId{});

    cc::Root root{ fixture.GetExecutor() };
    root.Retarget(recipe, cc::Transience::Committed);
    fixture.TickUntilIdle();

    EXPECT_EQ(root.View().Error.Code, cc::ContentErrorCode::KindFailed);
    EXPECT_THAT(owner.Released, ElementsAre(1u));
}

TEST(GpuSeamTest, ARunThatLeavesAnOutputUnsetGivesTheOneItSetBack)
{
    RecordingOwner owner;
    SeamFixture fixture{ owner };
    const cc::RecipeId recipe = fixture.IngestOne(PairKind::Name, cc::ParamsBox::Make(PairParams{}));
    ASSERT_NE(recipe, cc::RecipeId{});

    cc::Root root{ fixture.GetExecutor() };
    root.Retarget(recipe, cc::Transience::Committed);
    fixture.TickUntilIdle();

    EXPECT_EQ(root.View().Error.Code, cc::ContentErrorCode::MissingOutput);
    EXPECT_THAT(owner.Released, ElementsAre(1u));
}

namespace
{
    foundation::Task<cc::KindResult> MakeKind::Run(const Params& params, cc::Inputs, cc::Context& context)
    {
        g_Runs.push_back(SeenRun{ .Recipe = context.Recipe(), .Batch = context.Gpu() });
        context.SetOutput(0, MakeGpuArtifact());

        const cc::KindStatus status = params.Mode == k_MakeGpuThenFail ? cc::KindStatus::Failed : cc::KindStatus::Succeeded;

        co_return cc::KindResult{ .Status = status };
    }

    foundation::Task<cc::KindResult> PairKind::Run(const Params&, cc::Inputs, cc::Context& context)
    {
        g_Runs.push_back(SeenRun{ .Recipe = context.Recipe(), .Batch = context.Gpu() });
        context.SetOutput(0, MakeGpuArtifact());

        co_return cc::KindResult{ .Status = cc::KindStatus::Succeeded };
    }

    SeamFixture::SeamFixture(RecordingOwner& owner) : registry{ MakeSeamTestRegistry() }
    {
        g_Runs.clear();
        g_NextGpuId = 1;

        // a stand-in address: the core passes the batch on and never reads through it
        const cc::GpuSeam seam{ .Batch = reinterpret_cast<cc::GpuBatch*>(&batchStandIn), .Owner = &owner };
        executor = std::make_unique<cc::Executor>(scheduler, registry, recipes, seam);
    }

    SeamFixture::~SeamFixture()
    {
        executor->Shutdown();

        for (int32_t tick = 0; tick < k_MaxTicks && !executor->Idle(); ++tick)
        {
            scheduler.Tick();
        }

        // one more, so that the scheduler destroys the roots of the runs that finished
        scheduler.Tick();

        EXPECT_TRUE(executor->Idle());

        executor.reset();
    }

    cc::RecipeId SeamFixture::IngestOne(std::string_view kind_name, cc::ParamsBox params)
    {
        cc::AuthoredGraph graph;
        cctest::AddNode(graph, kind_name, std::move(params));

        std::expected<cc::IngestResult, std::vector<cc::Diagnostic>> result =
            cc::Ingest(graph, registry, recipes);

        if (!result.has_value() || result->NodeRecipes.size() != 1u)
        {
            ADD_FAILURE() << "the one-node graph was refused";

            return cc::RecipeId{};
        }

        openGraphs.push_back(std::move(*result));

        return openGraphs.back().NodeRecipes[0];
    }

    void SeamFixture::TickUntilIdle()
    {
        for (int32_t tick = 0; tick < k_MaxTicks; ++tick)
        {
            scheduler.Tick();

            if (executor->Idle())
            {
                return;
            }
        }

        ADD_FAILURE() << "the executor was not Idle after " << k_MaxTicks << " ticks";
    }

    cc::Executor& SeamFixture::GetExecutor()
    {
        return *executor;
    }

    cc::GpuBatch* SeamFixture::Batch() noexcept
    {
        return reinterpret_cast<cc::GpuBatch*>(&batchStandIn);
    }

    cc::Artifact MakeGpuArtifact()
    {
        cc::Artifact artifact;
        artifact.Kind = cc::ArtifactKind::GpuImage;
        artifact.Gpu = cc::GpuArtifactId{ g_NextGpuId };
        ++g_NextGpuId;

        return artifact;
    }

    cc::KindRegistry MakeSeamTestRegistry()
    {
        cc::KindRegistry registry;

        const bool makeRegistered = registry.Register<MakeKind>().has_value();
        const bool pairRegistered = registry.Register<PairKind>().has_value();

        EXPECT_TRUE(makeRegistered);
        EXPECT_TRUE(pairRegistered);

        registry.Freeze();

        return registry;
    }
}
