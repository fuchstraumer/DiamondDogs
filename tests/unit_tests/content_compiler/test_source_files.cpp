#include <gtest/gtest.h>

#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "Executor.hpp"
#include "ExecutorTypes.hpp"
#include "FieldKinds.hpp"
#include "GraphJson.hpp"
#include "Ingest.hpp"
#include "KindRegistry.hpp"
#include "RecipeTable.hpp"
#include "SourceKind.hpp"
#include "SourceTable.hpp"
#include "async/Scheduler.hpp"
#include "content/Key.hpp"

#include <cstddef>
#include <expected>
#include <filesystem>
#include <fstream>
#include <ios>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace
{
    // a source field, then twice its samples
    constexpr std::string_view k_SourceGraph = R"json(
{
  "schema": "cc.AuthoredGraph",
  "version": 1,
  "data": {
    "nodes": [
      { "name": "file", "kind": "cc.Source", "file": "ground.field" },
      { "name": "twice", "kind": "field.ScaleBias", "params": { "Scale": 2.0 } }
    ],
    "edges": [ { "from": "file", "output": "Contents", "to": "twice", "slot": "Source" } ]
  }
}
)json";

    class SourceFilesTest : public testing::Test
    {
    protected:
        void SetUp() override;
        void TearDown() override;

        // false when the file could not be written
        bool WriteField(std::string_view name, float value) const;
        [[nodiscard]] std::filesystem::path PathOf(std::string_view name) const;

        std::filesystem::path directory;
        cc::KindRegistry registry;
    };
}

TEST_F(SourceFilesTest, TheKeyComesFromTheContentsAndNotFromThePath)
{
    ASSERT_TRUE(WriteField("a.field", 1.0f) && WriteField("moved.field", 1.0f) && WriteField("b.field", 2.0f));
    cc::SourceTable sources;

    const auto first = sources.Add(PathOf("a.field"));
    const auto moved = sources.Add(PathOf("moved.field"));
    const auto other = sources.Add(PathOf("b.field"));
    ASSERT_TRUE(first.has_value() && moved.has_value() && other.has_value());

    EXPECT_EQ(*first, *moved);
    EXPECT_NE(*first, *other);
    EXPECT_NE(sources.Find(*first), nullptr);
    EXPECT_EQ(sources.Find(foundation::content::BlobKey{}), nullptr);
}

TEST_F(SourceFilesTest, AGraphFileRunsFromASourceFileWithoutACopyOfIt)
{
    ASSERT_TRUE(WriteField("ground.field", 3.0f));
    cc::SourceTable sources;
    const auto file = cc::ReadGraphJson(k_SourceGraph, registry, directory, sources);
    ASSERT_TRUE(file.has_value());

    cc::RecipeTable recipes;
    const auto ingest = cc::Ingest(file->Graph, cc::Quality::Preview, registry, recipes);
    ASSERT_TRUE(ingest.has_value());

    foundation::Scheduler scheduler;
    cc::Executor executor{ scheduler, registry, recipes };
    executor.UseSources(sources);

    {
        cc::Root source{ executor };
        cc::Root twice{ executor };
        source.Retarget(ingest->NodeRecipes[0], cc::Transience::Transient);
        twice.Retarget(ingest->NodeRecipes[1], cc::Transience::Transient);
        scheduler.Tick();

        ASSERT_EQ(twice.View().Outputs.size(), 1u);
        const auto field = cc::field::ReadFieldArtifact(executor.Artifacts().Get(twice.View().Outputs[0]));
        ASSERT_TRUE(field.has_value());
        EXPECT_EQ(field->Samples, std::vector<float>(4u, 6.0f));

        const cc::Artifact& contents = executor.Artifacts().Get(source.View().Outputs[0]);
        EXPECT_TRUE(contents.Bytes.empty());
        EXPECT_EQ(contents.ReadBytes().data(), sources.Find(*sources.Add(PathOf("ground.field")))->Bytes.data());
    }

    scheduler.Tick();
}

TEST_F(SourceFilesTest, ChangedContentsGiveNewRecipesAndEqualContentsKeepThem)
{
    cc::RecipeTable recipes;

    const auto ingestNow = [&]() -> std::optional<cc::IngestResult>
    {
        // a new table for each read, because a table keeps its files open
        cc::SourceTable sources;
        const auto file = cc::ReadGraphJson(k_SourceGraph, registry, directory, sources);

        if (!file.has_value())
        {
            return std::nullopt;
        }

        const auto ingest = cc::Ingest(file->Graph, cc::Quality::Preview, registry, recipes);

        return ingest.has_value() ? std::optional{ *ingest } : std::nullopt;
    };

    ASSERT_TRUE(WriteField("ground.field", 1.0f));
    const std::optional<cc::IngestResult> before = ingestNow();
    // saved again with no change
    ASSERT_TRUE(WriteField("ground.field", 1.0f));
    const std::optional<cc::IngestResult> saved = ingestNow();
    ASSERT_TRUE(WriteField("ground.field", 5.0f));
    const std::optional<cc::IngestResult> changed = ingestNow();
    ASSERT_TRUE(before.has_value() && saved.has_value() && changed.has_value());

    EXPECT_EQ(before->NodeRecipes, saved->NodeRecipes);
    EXPECT_NE(before->NodeRecipes[0], changed->NodeRecipes[0]);
    EXPECT_NE(before->NodeRecipes[1], changed->NodeRecipes[1]);
}

#if defined(_WIN32)
TEST_F(SourceFilesTest, NobodyWritesToAFileWhileTheTableHasItsKey)
{
    ASSERT_TRUE(WriteField("a.field", 1.0f) && WriteField("same.field", 1.0f));

    {
        cc::SourceTable sources;
        ASSERT_TRUE(sources.Add(PathOf("a.field")).has_value());
        // the same contents as a.field, and still a file of its own that must not change
        ASSERT_TRUE(sources.Add(PathOf("same.field")).has_value());

        EXPECT_FALSE(WriteField("a.field", 2.0f));
        EXPECT_FALSE(WriteField("same.field", 2.0f));
    }

    EXPECT_TRUE(WriteField("a.field", 2.0f));
}
#endif

TEST_F(SourceFilesTest, EachUnreadableSourceIsReportedWithItsNode)
{
    cc::SourceTable sources;
    const auto missing = cc::ReadGraphJson(k_SourceGraph, registry, directory, sources);
    ASSERT_FALSE(missing.has_value());
    ASSERT_EQ(missing.error().size(), 1u);
    EXPECT_EQ(missing.error()[0].Code, cc::DiagnosticCode::SourceFileNotReadable);
    EXPECT_EQ(missing.error()[0].Nodes, std::vector<uint32_t>{ 0u });
    EXPECT_NE(missing.error()[0].Message.find("ground.field"), std::string::npos);

    ASSERT_TRUE(WriteField("ground.field", 1.0f));
    const auto noTable = cc::ReadGraphJson(k_SourceGraph, registry);
    ASSERT_FALSE(noTable.has_value());
    EXPECT_EQ(noTable.error()[0].Code, cc::DiagnosticCode::SourceFileNotReadable);
}

TEST_F(SourceFilesTest, ASourceNodeTakesAFileAndNoParams)
{
    std::string withParams{ k_SourceGraph };
    const std::string_view fileMember = "\"file\": \"ground.field\"";
    withParams.replace(withParams.find(fileMember), fileMember.size(), "\"params\": { \"ContentsLow\": 7 }");

    cc::SourceTable sources;
    const auto refused = cc::ReadGraphJson(withParams, registry, directory, sources);
    ASSERT_FALSE(refused.has_value());
    // the unknown member, and the missing one
    ASSERT_EQ(refused.error().size(), 2u);
    EXPECT_EQ(refused.error()[0].Code, cc::DiagnosticCode::MalformedGraphFile);
    EXPECT_EQ(refused.error()[1].Code, cc::DiagnosticCode::MalformedGraphFile);
}

TEST_F(SourceFilesTest, ARunWithNoSourceTableFailsAndSaysWhy)
{
    cc::AuthoredGraph graph;
    graph.Nodes.push_back(cc::MakeSourceNode(foundation::content::BlobKey{ .Low = 1u, .High = 2u }));
    cc::RecipeTable recipes;
    const auto ingest = cc::Ingest(graph, cc::Quality::Preview, registry, recipes);
    ASSERT_TRUE(ingest.has_value());

    foundation::Scheduler scheduler;
    cc::Executor executor{ scheduler, registry, recipes };

    {
        cc::Root root{ executor };
        root.Retarget(ingest->NodeRecipes[0], cc::Transience::Transient);
        scheduler.Tick();

        const cc::ContentError error = root.View().Error;
        ASSERT_EQ(error.Code, cc::ContentErrorCode::KindFailed);
        const std::span<const cc::Diagnostic> diagnostics = executor.FailureDiagnostics(error.Failure);
        ASSERT_EQ(diagnostics.size(), 1u);
        EXPECT_EQ(diagnostics[0].Code, cc::DiagnosticCode::SourceFileNotReadable);
    }

    scheduler.Tick();
}

namespace
{
    void SourceFilesTest::SetUp()
    {
        const std::string testName = testing::UnitTest::GetInstance()->current_test_info()->name();
        directory = std::filesystem::temp_directory_path() / "dd_cc_source_files" /
                    (testName + std::to_string(std::random_device{}()));
        std::error_code error;
        std::filesystem::remove_all(directory, error);
        ASSERT_TRUE(std::filesystem::create_directories(directory, error));

        ASSERT_TRUE(cc::field::RegisterFieldKinds(registry).empty());
        ASSERT_TRUE(registry.Register<cc::SourceKind>().has_value());
        registry.Freeze();
    }

    void SourceFilesTest::TearDown()
    {
        std::error_code error;
        std::filesystem::remove_all(directory, error);
    }

    bool SourceFilesTest::WriteField(std::string_view name, float value) const
    {
        const cc::Artifact field = cc::field::MakeFieldArtifact({ 2u, 2u, std::vector<float>(4u, value) });
        std::ofstream file{ PathOf(name), std::ios::binary | std::ios::trunc };
        file.write(reinterpret_cast<const char*>(field.Bytes.data()), static_cast<std::streamsize>(field.Bytes.size()));
        file.close();

        return !file.fail();
    }

    std::filesystem::path SourceFilesTest::PathOf(std::string_view name) const
    {
        return directory / name;
    }
}
