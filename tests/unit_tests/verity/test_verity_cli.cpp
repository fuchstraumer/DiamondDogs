#include "io/TextFile.hpp"
#include "process/ChildProcess.hpp"
#include "verity/VerityIds.hpp"
#include <gtest/gtest.h>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <vector>

namespace
{
using Json = nlohmann::json;

class VerityCliTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        const vy::AssetId unique = vy::GenerateAssetId();
        tempRoot = std::filesystem::temp_directory_path() / ("vy_cli_test_" + unique.ShortHex());
        std::error_code ec;
        std::filesystem::remove_all(tempRoot, ec);
        std::filesystem::create_directories(tempRoot);
    }

    void TearDown() override
    {
        std::error_code ec;
        std::filesystem::remove_all(tempRoot, ec);
    }

    foundation::process::ChildExit RunVy(std::vector<std::string> args) const
    {
        foundation::process::ChildProcessDescription desc;
        desc.Program = std::filesystem::path{ VERITY_CLI_PATH };
        desc.Arguments = std::move(args);
        desc.Stdin = foundation::process::StdinMode::Empty;
        desc.Stdout = foundation::process::OutputMode::Capture;
        desc.Stderr = foundation::process::OutputMode::Capture;

        auto started = foundation::process::ChildProcess::Start(desc);
        EXPECT_TRUE(started.has_value());

        if (!started.has_value())
        {
            return foundation::process::ChildExit{ .ExitCode = -1 };
        }

        auto waited = started->Wait();
        EXPECT_TRUE(waited.has_value());

        if (!waited.has_value())
        {
            return foundation::process::ChildExit{ .ExitCode = -1 };
        }

        return std::move(*waited);
    }

    std::filesystem::path tempRoot;
};
} // namespace

TEST_F(VerityCliTest, InitAdoptCheckMergeRebuildAndQuery)
{
    const std::filesystem::path projectDir = tempRoot / "project";

    // 1. vy init
    const foundation::process::ChildExit initExit = RunVy({ "init", projectDir.string() });
    ASSERT_EQ(initExit.ExitCode, 0) << initExit.Stderr.Bytes;
    EXPECT_TRUE(std::filesystem::exists(projectDir / "vy.project.json"));
    EXPECT_TRUE(std::filesystem::exists(projectDir / ".gitattributes"));

    // 2. vy adopt (real our_planet.json, a SeaState JSON, and a legacy GraphDocument JSON)
    const std::filesystem::path ourPlanet = std::filesystem::path{ VERITY_PLANET_WORLDS_DIR } / "our_planet.json";
    const foundation::process::ChildExit adoptPlanet = RunVy({
        "adopt", ourPlanet.string(), "--project", projectDir.string(), "--path", "worlds/our-planet"
    });
    ASSERT_EQ(adoptPlanet.ExitCode, 0) << adoptPlanet.Stderr.Bytes;

    const std::filesystem::path seaFile = tempRoot / "calm_sea.json";
    ASSERT_TRUE(foundation::io::ReplaceTextFile(
        seaFile,
        R"({"schema":"ocean.SeaState","version":1,"data":{"WindForce":3.5,"SwellHeight":0.8}})"));
    const foundation::process::ChildExit adoptSea = RunVy({
        "adopt", seaFile.string(), "--project", projectDir.string(), "--path", "ocean/calm-sea"
    });
    ASSERT_EQ(adoptSea.ExitCode, 0) << adoptSea.Stderr.Bytes;

    const std::filesystem::path graphFile = tempRoot / "foam_graph.json";
    ASSERT_TRUE(foundation::io::ReplaceTextFile(
        graphFile,
        R"({"schema":"graphdoc.GraphDocument","version":1,"data":{"nodes":[{"id":1,"kind":"Perlin","x":0,"y":0,"params":{"Octaves":3}},{"id":2,"kind":"Gain","x":50,"y":0,"params":{"Scale":1.0}}]}})"));
    const foundation::process::ChildExit adoptGraph = RunVy({
        "adopt", graphFile.string(), "--project", projectDir.string(), "--path", "ocean/foam-graph"
    });
    ASSERT_EQ(adoptGraph.ExitCode, 0) << adoptGraph.Stderr.Bytes;

    // 3. vy check passes
    const foundation::process::ChildExit checkOk = RunVy({ "check", projectDir.string() });
    ASSERT_EQ(checkOk.ExitCode, 0) << checkOk.Stderr.Bytes << checkOk.Stdout.Bytes;

    // Parse adopted graph file path from stdout: "<uuid> <path>\n"
    const std::string adoptGraphLine = adoptGraph.Stdout.Bytes;
    const size_t spacePos = adoptGraphLine.find(' ');
    ASSERT_NE(spacePos, std::string::npos);
    std::string graphAssetPathStr = adoptGraphLine.substr(spacePos + 1u);

    while (!graphAssetPathStr.empty() && (graphAssetPathStr.back() == '\n' || graphAssetPathStr.back() == '\r'))
    {
        graphAssetPathStr.pop_back();
    }

    const std::optional<std::string> baseText = foundation::io::ReadTextFile(graphAssetPathStr);
    ASSERT_TRUE(baseText.has_value());

    // 4. vy merge: clean disjoint edit and same-field conflict
    Json oursClean = Json::parse(*baseText, nullptr, false);
    Json theirsClean = Json::parse(*baseText, nullptr, false);
    oursClean["data"]["objects"]["1"]["params"]["Octaves"] = 5;
    theirsClean["data"]["objects"]["2"]["params"]["Scale"] = 2.5;

    const std::filesystem::path basePath = tempRoot / "base.vy.json";
    const std::filesystem::path oursPath = tempRoot / "ours.vy.json";
    const std::filesystem::path theirsPath = tempRoot / "theirs.vy.json";
    const std::filesystem::path outPath = tempRoot / "merged.vy.json";
    ASSERT_TRUE(foundation::io::ReplaceTextFile(basePath, *baseText));
    ASSERT_TRUE(foundation::io::ReplaceTextFile(oursPath, oursClean.dump(4)));
    ASSERT_TRUE(foundation::io::ReplaceTextFile(theirsPath, theirsClean.dump(4)));

    const foundation::process::ChildExit mergeClean = RunVy({
        "merge", basePath.string(), oursPath.string(), theirsPath.string(), outPath.string()
    });
    ASSERT_EQ(mergeClean.ExitCode, 0) << mergeClean.Stderr.Bytes;
    const std::optional<std::string> mergedCleanText = foundation::io::ReadTextFile(outPath);
    ASSERT_TRUE(mergedCleanText.has_value());
    const Json mergedCleanJson = Json::parse(*mergedCleanText, nullptr, false);
    ASSERT_FALSE(mergedCleanJson.is_discarded());
    EXPECT_EQ(mergedCleanJson["data"]["objects"]["1"]["params"]["Octaves"], 5);
    EXPECT_DOUBLE_EQ(mergedCleanJson["data"]["objects"]["2"]["params"]["Scale"].get<double>(), 2.5);

    theirsClean["data"]["objects"]["1"]["params"]["Octaves"] = 8;
    ASSERT_TRUE(foundation::io::ReplaceTextFile(theirsPath, theirsClean.dump(4)));
    const foundation::process::ChildExit mergeConflict = RunVy({
        "merge", basePath.string(), oursPath.string(), theirsPath.string(), outPath.string()
    });
    EXPECT_EQ(mergeConflict.ExitCode, 1);
    EXPECT_NE(mergeConflict.Stderr.Bytes.find("data.objects.1.params.Octaves"), std::string::npos);
    const std::optional<std::string> mergedConflictText = foundation::io::ReadTextFile(outPath);
    ASSERT_TRUE(mergedConflictText.has_value());
    EXPECT_FALSE(Json::parse(*mergedConflictText, nullptr, false).is_discarded());

    // 5. vy rebuild determinism & vy query
    const foundation::process::ChildExit rebuild1 = RunVy({ "rebuild", projectDir.string() });
    ASSERT_EQ(rebuild1.ExitCode, 0) << rebuild1.Stderr.Bytes;
    const foundation::process::ChildExit search1 = RunVy({ "query", projectDir.string(), "search", "foam" });
    ASSERT_EQ(search1.ExitCode, 0) << search1.Stderr.Bytes;
    EXPECT_NE(search1.Stdout.Bytes.find("ocean/foam-graph"), std::string::npos);

    const foundation::process::ChildExit rebuild2 = RunVy({ "rebuild", projectDir.string() });
    ASSERT_EQ(rebuild2.ExitCode, 0) << rebuild2.Stderr.Bytes;
    const foundation::process::ChildExit search2 = RunVy({ "query", projectDir.string(), "search", "foam" });
    ASSERT_EQ(search2.ExitCode, 0);
    EXPECT_EQ(search1.Stdout.Bytes, search2.Stdout.Bytes);

    const foundation::process::ChildExit problemsExit = RunVy({ "query", projectDir.string(), "problems" });
    ASSERT_EQ(problemsExit.ExitCode, 0);
    EXPECT_TRUE(problemsExit.Stdout.Bytes.empty());

    // 6. Duplicate ID causes vy check to fail with DuplicateAssetId
    const std::filesystem::path dupCopy = projectDir / "assets" / "dup_copy.vy.json";
    ASSERT_TRUE(foundation::io::ReplaceTextFile(dupCopy, *baseText));
    const foundation::process::ChildExit checkDup = RunVy({ "check", projectDir.string() });
    EXPECT_EQ(checkDup.ExitCode, 1);
    EXPECT_NE(checkDup.Stderr.Bytes.find("DuplicateAssetId"), std::string::npos);
}
