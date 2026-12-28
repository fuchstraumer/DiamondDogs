#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include "test_kinds.hpp"
#include "ContentDiagnostic.hpp"
#include "FieldKinds.hpp"
#include "GraphAutosave.hpp"
#include "GraphJson.hpp"
#include "Ingest.hpp"
#include "KindRegistry.hpp"
#include "ParamsBox.hpp"
#include "RecipeTable.hpp"
#include "SourceKind.hpp"
#include "SourceTable.hpp"

#include <bit>
#include <cmath>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <limits>
#include <random>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

using testing::ElementsAre;
using testing::HasSubstr;
using testing::IsEmpty;

namespace
{
    constexpr int64_t k_Interval = 1'000;

    class GraphSaveTest : public testing::Test
    {
    protected:
        void SetUp() override;
        void TearDown() override;

        // what a new session reads
        cc::GraphFile ReadBack() const;
        std::string TextOnDisk() const;

        std::filesystem::path folder;
        std::filesystem::path path;
        cc::KindRegistry registry{ cctest::MakeFrozenRegistry() };
    };

    // Const with every type of params field -> Scale -> Blend.A, and Const -> Blend.B
    cc::GraphFile MakeGraph(float factor);
    std::vector<foundation::content::RecipeKey> KeysOf(const cc::AuthoredGraph& graph, const cc::KindRegistry& registry);
    float FactorOf(const cc::GraphFile& file);
}

TEST_F(GraphSaveTest, ASavedGraphComesBackWithTheSameKeys)
{
    // values that a short text would round
    const cc::GraphFile graph = MakeGraph(0.1f + 0.2f);
    EXPECT_THAT(cc::SaveGraphFile(path, graph), IsEmpty());

    const cc::GraphFile back = ReadBack();
    EXPECT_EQ(back.NodeNames, graph.NodeNames);
    EXPECT_EQ(KeysOf(back.Graph, registry), KeysOf(graph.Graph, registry));
    ASSERT_EQ(back.Graph.Edges.size(), 3u);
    EXPECT_EQ(back.Graph.Edges[2].FromNode, 0u);
    EXPECT_EQ(back.Graph.Edges[2].ToSlot, "B");
    EXPECT_FALSE(std::filesystem::exists(folder / "graph.json.part"));
}

TEST_F(GraphSaveTest, RandomParamsComeBackBitForBit)
{
    std::mt19937 random{ 7 };
    std::uniform_int_distribution<uint32_t> bits;

    for (int32_t round = 0; round < 2'000; ++round)
    {
        const cc::GraphFile graph = MakeGraph(std::bit_cast<float>(bits(random) & 0xFF7F'FFFFu));
        const std::expected<std::string, std::vector<cc::Diagnostic>> text = cc::WriteGraphJson(graph);
        ASSERT_TRUE(text.has_value());
        const auto back = cc::ReadGraphJson(*text, registry);
        ASSERT_TRUE(back.has_value()) << *text;
        ASSERT_EQ(std::bit_cast<uint32_t>(FactorOf(*back)), std::bit_cast<uint32_t>(FactorOf(graph)));
    }
}

TEST_F(GraphSaveTest, AnUnfinishedGraphCanBeSaved)
{
    // a cycle, a slot with no edge, and a NaN: ingestion refuses all of them, and none is a reason to lose work
    cc::GraphFile graph = MakeGraph(std::numeric_limits<float>::quiet_NaN());
    cctest::Connect(graph.Graph, 1, "Value", 1, "Source");
    graph.Graph.Edges.erase(graph.Graph.Edges.begin());
    EXPECT_THAT(cc::SaveGraphFile(path, graph), IsEmpty());

    const cc::GraphFile back = ReadBack();
    EXPECT_EQ(back.Graph.Edges.size(), 3u);
    EXPECT_TRUE(std::isnan(FactorOf(back)));
}

TEST_F(GraphSaveTest, AnInfinityComesBack)
{
    EXPECT_THAT(cc::SaveGraphFile(path, MakeGraph(-std::numeric_limits<float>::infinity())), IsEmpty());
    EXPECT_EQ(FactorOf(ReadBack()), -std::numeric_limits<float>::infinity());
}

TEST_F(GraphSaveTest, ASourceNodeKeepsItsRelativePath)
{
    std::ofstream{ folder / u8"grün.field", std::ios::binary } << "bytes";
    const std::string text = R"json({ "schema": "cc.AuthoredGraph", "version": 1, "data": { "nodes": [
        { "name": "scale", "kind": "field.ScaleBias" },
        { "name": "file", "kind": "cc.Source", "file": "grün.field" } ],
        "edges": [ { "from": "file", "output": "Contents", "to": "scale", "slot": "Source" } ] } })json";
    cc::KindRegistry withSource;
    ASSERT_TRUE(withSource.Register<cc::SourceKind>().has_value());
    ASSERT_THAT(cc::field::RegisterFieldKinds(withSource), IsEmpty());
    withSource.Freeze();
    cc::SourceTable sources;
    const auto file = cc::ReadGraphJson(text, withSource, folder, sources);
    ASSERT_TRUE(file.has_value());

    EXPECT_THAT(cc::SaveGraphFile(path, *file), IsEmpty());

    const auto back = cc::ReadGraphJson(TextOnDisk(), withSource, folder, sources);
    ASSERT_TRUE(back.has_value());
    EXPECT_THAT(back->NodeFiles, ElementsAre("", "grün.field"));
    EXPECT_EQ(KeysOf(back->Graph, withSource), KeysOf(file->Graph, withSource));
}

TEST_F(GraphSaveTest, AGraphThatCouldNotBeReadAgainIsRefusedAndTheOldFileStays)
{
    ASSERT_THAT(cc::SaveGraphFile(path, MakeGraph(1.0f)), IsEmpty());
    const std::string before = TextOnDisk();

    const auto codesAfter = [&](auto damage)
    {
        cc::GraphFile graph = MakeGraph(2.0f);
        damage(graph);

        return cctest::CodesOf(cc::SaveGraphFile(path, graph));
    };

    EXPECT_THAT(codesAfter([](cc::GraphFile& graph) { graph.NodeNames[2] = "const"; }),
                ElementsAre(cc::DiagnosticCode::DuplicateNodeName));
    EXPECT_THAT(codesAfter([](cc::GraphFile& graph) { graph.NodeNames.pop_back(); }),
                ElementsAre(cc::DiagnosticCode::GraphNotSaved));
    EXPECT_THAT(codesAfter([](cc::GraphFile& graph) { graph.Graph.Edges[1].ToNode = 3; }),
                ElementsAre(cc::DiagnosticCode::DanglingEdge));
    EXPECT_THAT(codesAfter([](cc::GraphFile& graph) { graph.Graph.Nodes[0] = cc::MakeSourceNode({}); }),
                ElementsAre(cc::DiagnosticCode::GraphNotSaved));
    EXPECT_THAT(codesAfter([](cc::GraphFile& graph) { graph.NodeNames[0] = "\xFF"; }),
                ElementsAre(cc::DiagnosticCode::GraphNotSaved));
    EXPECT_EQ(TextOnDisk(), before);
}

TEST_F(GraphSaveTest, AFailedWriteIsReportedAndKeepsTheOldFile)
{
    ASSERT_THAT(cc::SaveGraphFile(path, MakeGraph(1.0f)), IsEmpty());
    // a folder with the name of the unfinished file stops the write
    std::filesystem::create_directories(folder / "graph.json.part" / "inside");

    const std::vector<cc::Diagnostic> problems = cc::SaveGraphFile(path, MakeGraph(2.0f));
    ASSERT_EQ(problems.size(), 1u);
    EXPECT_EQ(problems[0].Code, cc::DiagnosticCode::GraphNotSaved);
    EXPECT_THAT(problems[0].Message, HasSubstr("graph.json"));
    EXPECT_EQ(FactorOf(ReadBack()), 1.0f);
}

TEST_F(GraphSaveTest, AShorterGraphReplacesAFileThatACrashLeft)
{
    std::ofstream{ folder / "graph.json.part" } << std::string(100'000, 'x');
    EXPECT_THAT(cc::SaveGraphFile(path, MakeGraph(3.0f)), IsEmpty());
    EXPECT_EQ(FactorOf(ReadBack()), 3.0f);
}

TEST_F(GraphSaveTest, TheFirstEditIsSavedAtOnceAndTheLastOneOfADragSoonAfter)
{
    cc::GraphAutosave autosave{ path, k_Interval };
    EXPECT_THAT(autosave.Tick(MakeGraph(1.0f), 0), IsEmpty());
    EXPECT_FALSE(std::filesystem::exists(path));

    autosave.MarkChanged();
    EXPECT_THAT(autosave.Tick(MakeGraph(1.0f), 10), IsEmpty());
    EXPECT_EQ(FactorOf(ReadBack()), 1.0f);

    // a drag
    autosave.MarkChanged();
    EXPECT_THAT(autosave.Tick(MakeGraph(2.0f), 500), IsEmpty());
    autosave.MarkChanged();
    EXPECT_THAT(autosave.Tick(MakeGraph(3.0f), 1'009), IsEmpty());
    EXPECT_EQ(FactorOf(ReadBack()), 1.0f);
    EXPECT_TRUE(autosave.HasUnsavedChanges());

    // nothing changes any more, and the last value is still saved
    EXPECT_THAT(autosave.Tick(MakeGraph(3.0f), 1'010), IsEmpty());
    EXPECT_EQ(FactorOf(ReadBack()), 3.0f);
    EXPECT_FALSE(autosave.HasUnsavedChanges());
}

TEST_F(GraphSaveTest, SaveNowDoesNotWaitAndDoesNothingWithoutAChange)
{
    cc::GraphAutosave autosave{ path, k_Interval };
    EXPECT_THAT(autosave.SaveNow(MakeGraph(1.0f)), IsEmpty());
    EXPECT_FALSE(std::filesystem::exists(path));

    autosave.MarkChanged();
    EXPECT_THAT(autosave.Tick(MakeGraph(1.0f), 0), IsEmpty());
    autosave.MarkChanged();
    EXPECT_THAT(autosave.SaveNow(MakeGraph(2.0f)), IsEmpty());
    EXPECT_EQ(FactorOf(ReadBack()), 2.0f);
}

TEST_F(GraphSaveTest, AFailedAutosaveIsTriedAgainAfterTheInterval)
{
    std::filesystem::create_directories(folder / "graph.json.part" / "inside");
    cc::GraphAutosave autosave{ path, k_Interval };
    autosave.MarkChanged();
    EXPECT_EQ(autosave.Tick(MakeGraph(1.0f), 0).size(), 1u);
    EXPECT_THAT(autosave.Tick(MakeGraph(1.0f), 999), IsEmpty());
    EXPECT_TRUE(autosave.HasUnsavedChanges());

    std::filesystem::remove_all(folder / "graph.json.part");
    EXPECT_THAT(autosave.Tick(MakeGraph(1.0f), 1'000), IsEmpty());
    EXPECT_EQ(FactorOf(ReadBack()), 1.0f);
}

namespace
{
    void GraphSaveTest::SetUp()
    {
        const std::string testName = testing::UnitTest::GetInstance()->current_test_info()->name();
        folder = std::filesystem::temp_directory_path() / "dd_cc_graph" / (testName + std::to_string(std::random_device{}()));
        ASSERT_TRUE(std::filesystem::create_directories(folder));
        path = folder / "graph.json";
    }

    void GraphSaveTest::TearDown()
    {
        std::error_code error;
        std::filesystem::remove_all(folder, error);
    }

    cc::GraphFile GraphSaveTest::ReadBack() const
    {
        const std::string text = TextOnDisk();
        const auto file = cc::ReadGraphJson(text, registry);

        if (!file.has_value())
        {
            ADD_FAILURE() << file.error()[0].Message << "\n" << text;
            return MakeGraph(-1.0f);
        }

        return *file;
    }

    std::string GraphSaveTest::TextOnDisk() const
    {
        std::ifstream file{ path, std::ios::binary };

        return std::string{ std::istreambuf_iterator<char>{ file }, std::istreambuf_iterator<char>{} };
    }

    cc::GraphFile MakeGraph(float factor)
    {
        const cctest::ConstParams constParams
        {
            .Value = 1.0e-7f,
            .Seed = 4'000'000'000u,
            .Mode = cctest::Shape::Ridged,
            .Nested = { .Amplitude = -0.0f, .Weights = { 0.1f, 1.0e30f } },
        };
        cc::GraphFile file;
        file.NodeNames = { "const", "scale \"quoted\"", "blend" };
        const uint32_t constant = cctest::AddNode(file.Graph, cctest::ConstKind::Name, cc::ParamsBox::Make(constParams));
        const uint32_t scale = cctest::AddNode(file.Graph, cctest::ScaleKind::Name,
                                               cc::ParamsBox::Make(cctest::ScaleParams{ factor }));
        const uint32_t blend = cctest::AddNode(file.Graph, cctest::BlendKind::Name,
                                               cc::ParamsBox::Make(cctest::BlendParams{ 0.25f, true }));
        cctest::Connect(file.Graph, constant, "Value", scale, "Source");
        cctest::Connect(file.Graph, scale, "Value", blend, "A");
        cctest::Connect(file.Graph, constant, "Value", blend, "B");

        return file;
    }

    std::vector<foundation::content::RecipeKey> KeysOf(const cc::AuthoredGraph& graph, const cc::KindRegistry& registry)
    {
        cc::RecipeTable table;
        const auto result = cc::Ingest(graph, registry, table);
        std::vector<foundation::content::RecipeKey> keys;

        if (!result.has_value())
        {
            ADD_FAILURE() << result.error()[0].Message;
            return keys;
        }

        for (const cc::RecipeId recipe : result->NodeRecipes)
        {
            keys.push_back(table.Get(recipe).Key);
        }

        return keys;
    }

    float FactorOf(const cc::GraphFile& file)
    {
        const cctest::ScaleParams* params = file.Graph.Nodes[1].Params.As<cctest::ScaleParams>();

        return params == nullptr ? -1.0f : params->Factor;
    }
}
