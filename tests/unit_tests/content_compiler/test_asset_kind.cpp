#include <gtest/gtest.h>

#include "AssetKind.hpp"
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "Executor.hpp"
#include "ExecutorTypes.hpp"
#include "Ingest.hpp"
#include "KindRegistry.hpp"
#include "ParamsBox.hpp"
#include "RecipeTable.hpp"
#include "async/Scheduler.hpp"
#include "reflect/Describe.hpp"
#include "test_executor_kinds.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace assettest
{
    struct Rock
    {
        float Size{ 2.0f };
        int32_t Count{ 3 };
    };

    struct NoParams
    {
    };

    // Size times Count of a Rock
    struct VolumeKind
    {
        static constexpr std::string_view Name{ "assettest.Volume" };
        static constexpr uint32_t Version{ 1 };
        using Params = NoParams;
        static constexpr std::array Slots
        {
            cc::Slot{ "Rock", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes, "Asset/assettest.Rock" },
        };
        static constexpr std::array Outputs
        {
            cc::Output{ "Value", cc::ArtifactKind::CpuBytes },
        };

        static foundation::Task<cc::KindResult> Run(const Params&, cc::Inputs inputs, cc::Context& context);
    };
}

template<>
struct foundation::reflect::Describe<assettest::Rock>
{
    using T = assettest::Rock;

    static constexpr std::string_view Name = "assettest.Rock";
    static constexpr std::tuple Fields
    {
        Field<T, float>{ "Size", &T::Size, { .Range = FieldRange{ 0.0, 100.0 } } },
        Field<T, int32_t>{ "Count", &T::Count },
    };
};

template<>
struct foundation::reflect::Describe<assettest::NoParams>
{
    static constexpr std::string_view Name = "assettest.NoParams";
    static constexpr std::tuple<> Fields{};
};

namespace
{
    constexpr std::string_view k_Rock{ "assettest.Rock" };

    class AssetKindTest : public testing::Test
    {
    protected:
        void SetUp() override;

        // An asset and the kind that reads it. Empty when the graph was refused.
        [[nodiscard]] std::optional<cc::IngestResult> Ingest(std::string_view type, std::string_view data);

        cc::KindRegistry registry;
        cc::RecipeTable recipes;
    };

    [[nodiscard]] cc::Artifact ArtifactOf(std::string_view text);
    // The problems of a decode that must fail.
    [[nodiscard]] std::vector<cc::Diagnostic> ProblemsOf(std::string_view artifact_text);
}

TEST_F(AssetKindTest, TheKeyComesFromTheTypeAndTheContent)
{
    const auto first = Ingest(k_Rock, R"({"Count":2,"Size":4.0})");
    const auto copy = Ingest(k_Rock, R"({"Count":2,"Size":4.0})");
    const auto edited = Ingest(k_Rock, R"({"Count":2,"Size":5.0})");
    const auto otherType = Ingest("assettest.Stone", R"({"Count":2,"Size":4.0})");
    ASSERT_TRUE(first.has_value() && copy.has_value() && edited.has_value() && otherType.has_value());

    EXPECT_EQ(first->NodeRecipes, copy->NodeRecipes);
    EXPECT_NE(first->NodeRecipes[0], edited->NodeRecipes[0]);
    EXPECT_NE(first->NodeRecipes[1], edited->NodeRecipes[1]);
    EXPECT_NE(first->NodeRecipes[0], otherType->NodeRecipes[0]);
}

TEST_F(AssetKindTest, AKindReadsTheAssetAndAnEditRunsItAgain)
{
    foundation::Scheduler scheduler;
    cc::Executor executor{ scheduler, registry, recipes };

    {
        cc::Root root{ executor };

        const auto open = [&](std::string_view data) -> float
        {
            const auto ingest = Ingest(k_Rock, data);

            if (!ingest.has_value())
            {
                ADD_FAILURE() << "the graph was refused";

                return 0.0f;
            }

            root.Retarget(ingest->NodeRecipes[1], cc::Transience::Transient);
            scheduler.Tick();
            const cc::RootView view = root.View();
            EXPECT_EQ(view.Outputs.size(), 1u);

            return view.Outputs.empty() ? 0.0f : cctest::FloatOf(executor.Artifacts().Get(view.Outputs[0]));
        };

        EXPECT_EQ(open(R"({"Count":2,"Size":4.0})"), 8.0f);
        EXPECT_EQ(open(R"({"Count":2,"Size":5.0})"), 10.0f);
        // Size takes its default
        EXPECT_EQ(open(R"({"Count":5})"), 10.0f);
    }

    scheduler.Tick();
}

TEST_F(AssetKindTest, AFailedReadIsReportedInTheFailureOfTheKind)
{
    foundation::Scheduler scheduler;
    cc::Executor executor{ scheduler, registry, recipes };

    {
        cc::Root root{ executor };
        const auto ingest = Ingest("assettest.Stone", R"({"Count":2})");
        ASSERT_TRUE(ingest.has_value());
        root.Retarget(ingest->NodeRecipes[1], cc::Transience::Transient);
        scheduler.Tick();

        const cc::ContentError error = root.View().Error;
        ASSERT_EQ(error.Code, cc::ContentErrorCode::KindFailed);
        const std::span<const cc::Diagnostic> problems = executor.FailureDiagnostics(error.Failure);
        ASSERT_EQ(problems.size(), 1u);
        EXPECT_EQ(problems[0].Code, cc::DiagnosticCode::AssetNotReadable);
        EXPECT_TRUE(problems[0].Message.contains("assettest.Stone"));
        EXPECT_TRUE(problems[0].Message.contains(k_Rock));
    }

    scheduler.Tick();
}

TEST_F(AssetKindTest, ATypeNameThatCannotBeReadBackFails)
{
    foundation::Scheduler scheduler;
    cc::Executor executor{ scheduler, registry, recipes };

    for (const std::string_view type : { std::string_view{}, std::string_view{ "two\nlines" } })
    {
        cc::Root root{ executor };
        const auto ingest = Ingest(type, "{}");
        ASSERT_TRUE(ingest.has_value());
        root.Retarget(ingest->NodeRecipes[0], cc::Transience::Transient);
        scheduler.Tick();
        EXPECT_EQ(root.View().Error.Code, cc::ContentErrorCode::KindFailed);
    }

    scheduler.Tick();
}

TEST_F(AssetKindTest, DecodeRefusesWhatTheTypeDoesNotAllow)
{
    const std::vector<cc::Diagnostic> unknown = ProblemsOf("assettest.Rock\n{\"Weight\":1.0}");
    ASSERT_EQ(unknown.size(), 1u);
    EXPECT_EQ(unknown[0].FieldPath, "Weight");

    const std::vector<cc::Diagnostic> outside = ProblemsOf("assettest.Rock\n{\"Size\":101.0}");
    ASSERT_EQ(outside.size(), 1u);
    EXPECT_EQ(outside[0].FieldPath, "Size");

    EXPECT_FALSE(ProblemsOf("assettest.Rock\nnot json").empty());
    // the output of another kind
    EXPECT_FALSE(ProblemsOf("").empty());
    EXPECT_FALSE(ProblemsOf("{}").empty());
    EXPECT_FALSE(ProblemsOf("\n{}").empty());
}

TEST_F(AssetKindTest, TheArtifactGivesTheTypeAndTheData)
{
    const cc::Artifact artifact = ArtifactOf("assettest.Rock\n{\n}");
    const auto view = cc::ReadAssetArtifact(artifact);
    ASSERT_TRUE(view.has_value());
    EXPECT_EQ(view->Type, k_Rock);
    EXPECT_EQ(view->Data, "{\n}");

    EXPECT_FALSE(cc::ReadAssetArtifact(ArtifactOf("\n{}")).has_value());
    EXPECT_FALSE(cc::ReadAssetArtifact(ArtifactOf("{}")).has_value());
}

namespace assettest
{
    foundation::Task<cc::KindResult> VolumeKind::Run(const Params&, cc::Inputs inputs, cc::Context& context)
    {
        const std::expected<Rock, std::vector<cc::Diagnostic>> rock = cc::DecodeAsset<Rock>(inputs.Get(0));

        if (!rock.has_value())
        {
            for (const cc::Diagnostic& problem : rock.error())
            {
                context.Report(problem);
            }

            co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
        }

        context.SetOutput(0, cctest::MakeFloatArtifact(rock->Size * static_cast<float>(rock->Count)));

        co_return cc::KindResult{ .Status = cc::KindStatus::Succeeded };
    }
}

namespace
{
    void AssetKindTest::SetUp()
    {
        ASSERT_TRUE(registry.Register<cc::AssetKind>().has_value());
        ASSERT_TRUE(registry.Register<assettest::VolumeKind>().has_value());
        registry.Freeze();
    }

    std::optional<cc::IngestResult> AssetKindTest::Ingest(std::string_view type, std::string_view data)
    {
        cc::AuthoredGraph graph;
        // a temporary, so a node that kept the view would read freed memory
        graph.Nodes.push_back(cc::MakeAssetNode(type, std::string{ data }));
        graph.Nodes.push_back(cc::AuthoredNode
        {
            .KindName = std::string{ assettest::VolumeKind::Name },
            .Params = cc::ParamsBox::Make(assettest::NoParams{}),
        });
        graph.Edges.push_back(cc::AuthoredEdge{ 0, "Content", 1, "Rock" });
        auto result = cc::Ingest(graph, registry, recipes);

        if (!result.has_value())
        {
            return std::nullopt;
        }

        return std::move(*result);
    }

    cc::Artifact ArtifactOf(std::string_view text)
    {
        const std::span<const std::byte> bytes = std::as_bytes(std::span{ text });
        cc::Artifact artifact;
        artifact.Kind = cc::ArtifactKind::CpuBytes;
        artifact.Bytes.assign(bytes.begin(), bytes.end());

        return artifact;
    }

    std::vector<cc::Diagnostic> ProblemsOf(std::string_view artifact_text)
    {
        const auto rock = cc::DecodeAsset<assettest::Rock>(ArtifactOf(artifact_text));

        return rock.has_value() ? std::vector<cc::Diagnostic>{} : rock.error();
    }
}
