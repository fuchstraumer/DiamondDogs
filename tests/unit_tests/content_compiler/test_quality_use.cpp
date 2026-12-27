#include <gtest/gtest.h>

#include "test_kinds.hpp"
#include "ContentTypes.hpp"
#include "Executor.hpp"
#include "ExecutorTypes.hpp"
#include "FieldKinds.hpp"
#include "Ingest.hpp"
#include "KindRegistry.hpp"
#include "ParamsBox.hpp"
#include "RecipeTable.hpp"
#include "async/Scheduler.hpp"
#include "async/Task.hpp"

#include <array>
#include <cstdint>
#include <expected>
#include <string_view>
#include <vector>

namespace
{
    // states no QualityUsage; a field of 1 sample for Preview and 2 for Final
    struct SizeByQualityKind
    {
        static constexpr std::string_view Name{ "qualitytest.Size" };
        static constexpr uint32_t Version{ 1 };
        using Params = cc::field::AddParams;
        static constexpr std::array Slots
        {
            cc::Slot{ "Source", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes },
        };
        static constexpr std::array Outputs
        {
            cc::Output{ cc::field::k_FieldOutput, cc::ArtifactKind::CpuBytes },
        };

        static foundation::Task<cc::KindResult> Run(const Params&, cc::Inputs, cc::Context& context)
        {
            const uint32_t width = context.Level() == cc::Quality::Final ? 2u : 1u;
            context.SetOutput(0, cc::field::MakeFieldArtifact({ width, 1u, std::vector<float>(width, 0.0f) }));

            co_return cc::KindResult{ .Status = cc::KindStatus::Succeeded };
        }
    };
}

TEST(QualityUseTest, AKindThatIgnoresQualityRunsOnceForPreviewAndFinal)
{
    cc::KindRegistry registry;
    ASSERT_TRUE(cc::field::RegisterFieldKinds(registry).empty());
    ASSERT_TRUE(registry.Register<SizeByQualityKind>().has_value());
    registry.Freeze();

    cc::AuthoredGraph graph;
    const uint32_t source = cctest::AddNode(graph, cc::field::ConstKind::Name,
                                            cc::ParamsBox::Make(cc::field::ConstParams{ 4u, 4u, 1.0f }));
    const uint32_t sized = cctest::AddNode(graph, SizeByQualityKind::Name,
                                           cc::ParamsBox::Make(cc::field::AddParams{}));
    cctest::Connect(graph, source, cc::field::k_FieldOutput, sized, "Source");

    cc::RecipeTable recipes;
    const auto preview = cc::Ingest(graph, cc::Quality::Preview, registry, recipes);
    const auto final = cc::Ingest(graph, cc::Quality::Final, registry, recipes);
    ASSERT_TRUE(preview.has_value() && final.has_value());

    EXPECT_EQ(preview->NodeRecipes[source], final->NodeRecipes[source]);
    EXPECT_EQ(recipes.Get(preview->NodeRecipes[source]).Level, cc::Quality::Any);
    // a kind that states nothing keeps a recipe for each quality
    EXPECT_NE(preview->NodeRecipes[sized], final->NodeRecipes[sized]);

    foundation::Scheduler scheduler;
    cc::Executor executor{ scheduler, registry, recipes };

    {
        cc::Root previewRoot{ executor };
        cc::Root finalRoot{ executor };
        previewRoot.Retarget(preview->NodeRecipes[sized], cc::Transience::Transient);
        finalRoot.Retarget(final->NodeRecipes[sized], cc::Transience::Transient);
        scheduler.Tick();

        EXPECT_EQ(executor.RunsStarted(), 3u);
        const auto small = cc::field::ReadFieldArtifact(executor.Artifacts().Get(previewRoot.View().Outputs[0]));
        const auto large = cc::field::ReadFieldArtifact(executor.Artifacts().Get(finalRoot.View().Outputs[0]));
        ASSERT_TRUE(small.has_value() && large.has_value());
        EXPECT_EQ(small->Width, 1u);
        EXPECT_EQ(large->Width, 2u);
    }

    scheduler.Tick();
}

TEST(QualityUseTest, InternSharesTheRecipeToo)
{
    cc::KindRegistry registry;
    ASSERT_TRUE(cc::field::RegisterFieldKinds(registry).empty());
    registry.Freeze();

    cc::RecipeTable recipes;
    const cc::KindId kind = *registry.Find(cc::field::ConstKind::Name);
    const cc::ParamsBox params = cc::ParamsBox::Make(cc::field::ConstParams{ 4u, 4u, 1.0f });
    const auto preview = recipes.Intern(registry, kind, cc::Quality::Preview, params, {});
    const auto final = recipes.Intern(registry, kind, cc::Quality::Final, params, {});

    ASSERT_TRUE(preview.has_value() && final.has_value());
    EXPECT_EQ(*preview, *final);
    EXPECT_EQ(recipes.Get(*preview).Level, cc::Quality::Any);
}
