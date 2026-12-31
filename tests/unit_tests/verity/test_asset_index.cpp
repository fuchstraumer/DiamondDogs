#include "io/TextFile.hpp"
#include "reflect/Describe.hpp"
#include "reflect/SchemaHash.hpp"
#include "verity/AssetFile.hpp"
#include "verity/AssetHeader.hpp"
#include "verity/AssetIndex.hpp"
#include "verity/BlobStore.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include <gtest/gtest.h>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace
{
struct IndexTarget
{
    int32_t Seed{ 0 };
};

struct IndexNode
{
    vy::Ref<IndexTarget> Source;
    vy::Link<IndexTarget> Preview;
    vy::BlobRef Payload;
    int32_t Octaves{ 1 };
};

std::vector<std::byte> BytesOf(std::string_view text)
{
    std::vector<std::byte> out;
    out.reserve(text.size());

    for (const char ch : text)
    {
        out.push_back(static_cast<std::byte>(ch));
    }

    return out;
}
} // namespace

namespace foundation::reflect
{
template<>
struct Describe<IndexTarget>
{
    static constexpr std::string_view Name = "test.IndexTarget";
    static constexpr std::tuple Fields
    {
        Field<IndexTarget, int32_t>{ "Seed", &IndexTarget::Seed, {} },
    };
};

template<>
struct Describe<IndexNode>
{
    static constexpr std::string_view Name = "test.IndexNode";
    static constexpr std::tuple Fields
    {
        Field<IndexNode, vy::Ref<IndexTarget>>{ "Source", &IndexNode::Source, {} },
        Field<IndexNode, vy::Link<IndexTarget>>{ "Preview", &IndexNode::Preview, {} },
        Field<IndexNode, vy::BlobRef>{ "Payload", &IndexNode::Payload, {} },
        Field<IndexNode, int32_t>{ "Octaves", &IndexNode::Octaves, {} },
    };
};
} // namespace foundation::reflect

namespace
{
class AssetIndexTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        const vy::AssetId unique = vy::GenerateAssetId();
        projectRoot = std::filesystem::temp_directory_path() / ("vy_index_test_" + unique.ShortHex());
        std::filesystem::remove_all(projectRoot);
        std::filesystem::create_directories(projectRoot / "assets");
        std::filesystem::create_directories(projectRoot / "blobs");

        constexpr uint64_t k_TargetHash = foundation::reflect::SchemaHash<IndexTarget>();
        constexpr uint64_t k_NodeHash = foundation::reflect::SchemaHash<IndexNode>();

        const vy::RegisterResult targetReg = registry.Register<IndexTarget, k_TargetHash>(
            vy::TypeRegistrationSpec
            {
                .Name = "test.IndexTarget",
                .ShortType = "target",
                .SchemaVersion = 1,
                .Storage = vy::StorageKind::Leaf,
                .Migrations = {},
                .Validator = nullptr,
            });
        ASSERT_TRUE(targetReg.Succeeded()) << targetReg.Message;

        const vy::RegisterResult nodeReg = registry.Register<IndexNode, k_NodeHash>(
            vy::TypeRegistrationSpec
            {
                .Name = "test.IndexNode",
                .ShortType = "node",
                .SchemaVersion = 1,
                .Storage = vy::StorageKind::Leaf,
                .Migrations = {},
                .Validator = nullptr,
            });
        ASSERT_TRUE(nodeReg.Succeeded()) << nodeReg.Message;

        registry.Freeze();
    }

    void TearDown() override
    {
        std::error_code ec;
        std::filesystem::remove_all(projectRoot, ec);
    }

    template<typename T>
    std::filesystem::path WriteAsset(std::string_view rel_dir,
                                     std::string_view slug,
                                     std::string_view short_type,
                                     const vy::AssetHeader& header,
                                     const T& value)
    {
        const vy::AssetWriteResult written = vy::WriteTypedAsset(header, value, {});
        EXPECT_TRUE(written.Succeeded());

        const std::filesystem::path dir = rel_dir.empty() ? (projectRoot / "assets")
                                                          : (projectRoot / "assets" / rel_dir);
        std::filesystem::create_directories(dir);
        const std::filesystem::path fullPath = dir / vy::MakeAssetFileName(slug, header.Id, short_type);
        EXPECT_TRUE(foundation::io::ReplaceTextFile(fullPath, written.JsonText));
        return fullPath;
    }

    std::filesystem::path projectRoot;
    vy::TypeRegistry registry;
};
} // namespace

TEST_F(AssetIndexTest, OpensDiskDatabaseInWalMode)
{
    vy::AssetIndex index;
    const std::filesystem::path dbPath = projectRoot / ".vy" / "index.sqlite";

    const vy::IndexResult openResult = index.Open(dbPath);
    ASSERT_TRUE(openResult.Succeeded()) << openResult.Message;
    EXPECT_TRUE(index.IsOpen());
    EXPECT_EQ(index.JournalMode(), "wal");

    index.Close();
    EXPECT_FALSE(index.IsOpen());
}

TEST_F(AssetIndexTest, RebuildIsDeterministicAndTracksOrphanBlobs)
{
    const vy::BlobStore blobStore{ projectRoot / "blobs" };
    const vy::BlobWriteResult usedBlob = blobStore.Write(BytesOf("used payload"));
    const vy::BlobWriteResult orphanBlob = blobStore.Write(BytesOf("orphan payload"));
    ASSERT_TRUE(usedBlob.Succeeded());
    ASSERT_TRUE(orphanBlob.Succeeded());

    const vy::AssetId targetId = vy::GenerateAssetId();
    const vy::AssetId nodeId = vy::GenerateAssetId();

    vy::AssetHeader targetHeader{};
    targetHeader.Type = "test.IndexTarget";
    targetHeader.Id = targetId;
    targetHeader.Name = "Base Noise Target";
    targetHeader.Tags = { "ocean", "base" };

    vy::AssetHeader nodeHeader{};
    nodeHeader.Type = "test.IndexNode";
    nodeHeader.Id = nodeId;
    nodeHeader.Name = "Foam texture graph";
    nodeHeader.Tags = { "ocean", "foam" };

    IndexNode nodeValue{};
    nodeValue.Source = vy::Ref<IndexTarget>{ .Id = targetId, .PathHint = "ocean/base-target", .Object = {} };
    nodeValue.Payload = usedBlob.Ref;
    nodeValue.Octaves = 5;

    WriteAsset("ocean", "base-target", "target", targetHeader, IndexTarget{ .Seed = 7 });
    WriteAsset("ocean", "foam-texture", "node", nodeHeader, nodeValue);

    vy::AssetIndex index;
    ASSERT_TRUE(index.Open(projectRoot / ".vy" / "index.sqlite").Succeeded());

    ASSERT_TRUE(index.Rebuild(projectRoot, registry).Succeeded());
    const std::vector<vy::IndexedAsset> assetsFirst = index.ListAllAssets();
    const std::vector<vy::BlobRef> orphansFirst = index.OrphanBlobs();
    const std::vector<vy::IndexedProblem> problemsFirst = index.Problems();

    ASSERT_TRUE(index.Rebuild(projectRoot, registry).Succeeded());
    const std::vector<vy::IndexedAsset> assetsSecond = index.ListAllAssets();
    const std::vector<vy::BlobRef> orphansSecond = index.OrphanBlobs();
    const std::vector<vy::IndexedProblem> problemsSecond = index.Problems();

    ASSERT_EQ(assetsFirst.size(), 2u);
    ASSERT_EQ(assetsSecond.size(), 2u);

    for (size_t i = 0; i < assetsFirst.size(); ++i)
    {
        EXPECT_EQ(assetsFirst[i].Id, assetsSecond[i].Id);
        EXPECT_EQ(assetsFirst[i].Path, assetsSecond[i].Path);
        EXPECT_EQ(assetsFirst[i].FileHash, assetsSecond[i].FileHash);
        EXPECT_EQ(assetsFirst[i].Slug, assetsSecond[i].Slug);
    }

    const std::optional<vy::IndexedAsset> foundNode = index.FindById(nodeId);
    ASSERT_TRUE(foundNode.has_value());
    EXPECT_EQ(foundNode->Path, "ocean/foam-texture");
    EXPECT_EQ(foundNode->Slug, "foam-texture");
    EXPECT_EQ(index.TagsOf(nodeId), (std::vector<std::string>{ "foam", "ocean" }));

    ASSERT_EQ(orphansFirst.size(), 1u);
    EXPECT_EQ(orphansFirst[0], orphanBlob.Ref);
    EXPECT_EQ(orphansSecond, orphansFirst);
    EXPECT_EQ(problemsFirst.size(), problemsSecond.size());
    EXPECT_TRUE(problemsFirst.empty());
}

TEST_F(AssetIndexTest, SearchSupportsTrigramSpecialCharsShortFallbackAndTags)
{
    const vy::AssetId id1 = vy::GenerateAssetId();
    const vy::AssetId id2 = vy::GenerateAssetId();

    vy::AssetHeader h1{};
    h1.Type = "test.IndexTarget";
    h1.Id = id1;
    h1.Name = "Foam texture graph";
    h1.Tags = { "ocean", "foam" };

    vy::AssetHeader h2{};
    h2.Type = "test.IndexTarget";
    h2.Id = id2;
    h2.Name = "foo-bar \"quoted\" preset";
    h2.Tags = { "ocean", "preset" };

    WriteAsset("ocean", "foam-texture", "target", h1, IndexTarget{ .Seed = 1 });
    WriteAsset("presets", "foo-bar", "target", h2, IndexTarget{ .Seed = 2 });

    vy::AssetIndex index;
    ASSERT_TRUE(index.Open(projectRoot / ".vy" / "index.sqlite").Succeeded());
    ASSERT_TRUE(index.Rebuild(projectRoot, registry).Succeeded());

    // FTS5 trigram substring match.
    const std::vector<vy::IndexedAsset> trigram = index.Search("oam", {});
    ASSERT_EQ(trigram.size(), 1u);
    EXPECT_EQ(trigram[0].Id, id1);

    // Special characters (hyphen, quotes) must not break FTS5 syntax.
    const std::vector<vy::IndexedAsset> hyphen = index.Search("foo-bar", {});
    ASSERT_EQ(hyphen.size(), 1u);
    EXPECT_EQ(hyphen[0].Id, id2);

    const std::vector<vy::IndexedAsset> quoted = index.Search("\"quoted\"", {});
    ASSERT_EQ(quoted.size(), 1u);
    EXPECT_EQ(quoted[0].Id, id2);

    // Short (<3 char) LIKE fallback.
    const std::vector<vy::IndexedAsset> shortQuery = index.Search("fo", {});
    ASSERT_EQ(shortQuery.size(), 2u);

    // Tag intersection.
    const std::array<std::string_view, 2> requiredTags{ "ocean", "foam" };
    const std::vector<vy::IndexedAsset> tagged = index.Search("", requiredTags);
    ASSERT_EQ(tagged.size(), 1u);
    EXPECT_EQ(tagged[0].Id, id1);
}

TEST_F(AssetIndexTest, DependencyQueriesCoverTransitivePrototypesLinksAndCycles)
{
    const vy::AssetId idA = vy::GenerateAssetId();
    const vy::AssetId idB = vy::GenerateAssetId();
    const vy::AssetId idC = vy::GenerateAssetId();
    const vy::AssetId idProto = vy::GenerateAssetId();
    const vy::AssetId idLinkOnly = vy::GenerateAssetId();

    vy::AssetHeader hProto{};
    hProto.Type = "test.IndexNode";
    hProto.Id = idProto;
    hProto.Name = "Proto";

    vy::AssetHeader hC{};
    hC.Type = "test.IndexNode";
    hC.Id = idC;
    hC.Name = "C";
    hC.Prototype = idProto;

    vy::AssetHeader hB{};
    hB.Type = "test.IndexNode";
    hB.Id = idB;
    hB.Name = "B";

    vy::AssetHeader hA{};
    hA.Type = "test.IndexNode";
    hA.Id = idA;
    hA.Name = "A";

    vy::AssetHeader hLink{};
    hLink.Type = "test.IndexNode";
    hLink.Id = idLinkOnly;
    hLink.Name = "LinkOnly";

    IndexNode nodeA{};
    nodeA.Source = vy::Ref<IndexTarget>{ .Id = idB, .PathHint = "g/b", .Object = {} };

    IndexNode nodeB{};
    nodeB.Source = vy::Ref<IndexTarget>{ .Id = idC, .PathHint = "g/c", .Object = {} };

    IndexNode nodeC{};
    // Create cycle C -> A.
    nodeC.Source = vy::Ref<IndexTarget>{ .Id = idA, .PathHint = "g/a", .Object = {} };

    IndexNode nodeLink{};
    nodeLink.Preview = vy::Link<IndexTarget>{ .Id = idC, .PathHint = "g/c" };

    WriteAsset("g", "proto", "node", hProto, IndexNode{});
    WriteAsset("g", "c", "node", hC, nodeC);
    WriteAsset("g", "b", "node", hB, nodeB);
    WriteAsset("g", "a", "node", hA, nodeA);
    WriteAsset("g", "link-only", "node", hLink, nodeLink);

    vy::AssetIndex index;
    ASSERT_TRUE(index.Open(projectRoot / ".vy" / "index.sqlite").Succeeded());
    ASSERT_TRUE(index.Rebuild(projectRoot, registry).Succeeded());

    const std::vector<vy::IndexedDependency> usesNoLinks = index.WhatUses(idC, false);
    // B (depth 1), A (depth 2). LinkOnly excluded.
    ASSERT_EQ(usesNoLinks.size(), 2u);
    EXPECT_EQ(usesNoLinks[0].Id, idB);
    EXPECT_EQ(usesNoLinks[0].Depth, 1);
    EXPECT_EQ(usesNoLinks[1].Id, idA);
    EXPECT_EQ(usesNoLinks[1].Depth, 2);

    const std::vector<vy::IndexedDependency> usesWithLinks = index.WhatUses(idC, true);
    ASSERT_EQ(usesWithLinks.size(), 3u);

    const std::vector<vy::IndexedDependency> needsOfA = index.WhatNeeds(idA, false);
    // B (depth 1), C (depth 2), Proto (depth 3). Cycle A -> B -> C -> A terminates cleanly.
    ASSERT_EQ(needsOfA.size(), 3u);
    EXPECT_EQ(needsOfA[0].Id, idB);
    EXPECT_EQ(needsOfA[0].Depth, 1);
    EXPECT_EQ(needsOfA[1].Id, idC);
    EXPECT_EQ(needsOfA[1].Depth, 2);
    EXPECT_EQ(needsOfA[2].Id, idProto);
    EXPECT_EQ(needsOfA[2].Depth, 3);

    const std::vector<vy::IndexedDependency> protoUsers = index.WhatUses(idProto, false);
    ASSERT_EQ(protoUsers.size(), 3u);
}

TEST_F(AssetIndexTest, HandlesDuplicateIdsAndMalformedFilesWithoutCrashing)
{
    const vy::AssetId dupId = vy::GenerateAssetId();
    const vy::AssetId goodId = vy::GenerateAssetId();

    vy::AssetHeader dupHeader{};
    dupHeader.Type = "test.IndexTarget";
    dupHeader.Id = dupId;
    dupHeader.Name = "Duplicate";

    vy::AssetHeader goodHeader{};
    goodHeader.Type = "test.IndexTarget";
    goodHeader.Id = goodId;
    goodHeader.Name = "Healthy";

    WriteAsset("dup", "copy-one", "target", dupHeader, IndexTarget{ .Seed = 1 });
    WriteAsset("dup", "copy-two", "target", dupHeader, IndexTarget{ .Seed = 2 });
    WriteAsset("ok", "healthy", "target", goodHeader, IndexTarget{ .Seed = 3 });

    const std::filesystem::path brokenPath = projectRoot / "assets" / "broken.aaaaaa.target.vy.json";
    ASSERT_TRUE(foundation::io::ReplaceTextFile(brokenPath, "{ not valid json"));

    vy::AssetIndex index;
    ASSERT_TRUE(index.Open(projectRoot / ".vy" / "index.sqlite").Succeeded());
    ASSERT_TRUE(index.Rebuild(projectRoot, registry).Succeeded());

    // Neither duplicate file silently wins in assets; only Healthy is present.
    const std::vector<vy::IndexedAsset> assets = index.ListAllAssets();
    ASSERT_EQ(assets.size(), 1u);
    EXPECT_EQ(assets[0].Id, goodId);
    EXPECT_FALSE(index.FindById(dupId).has_value());

    const std::vector<vy::IndexedProblem> problems = index.Problems();
    bool sawDuplicate = false;
    bool sawParseError = false;

    for (const vy::IndexedProblem& problem : problems)
    {
        if (problem.Code == "DuplicateAssetId")
        {
            sawDuplicate = true;
        }
        else if (problem.Code == "ParseError")
        {
            sawParseError = true;
        }
    }

    EXPECT_TRUE(sawDuplicate);
    EXPECT_TRUE(sawParseError);
}

TEST_F(AssetIndexTest, ApplyBatchClearsProjectWideProblems)
{
    const vy::AssetId nodeId = vy::GenerateAssetId();
    const vy::AssetId missingTargetId = vy::GenerateAssetId();

    vy::AssetHeader nodeHeader{};
    nodeHeader.Type = "test.IndexNode";
    nodeHeader.Id = nodeId;
    nodeHeader.Name = "Dangling";

    IndexNode nodeValue{};
    nodeValue.Source = vy::Ref<IndexTarget>{ .Id = missingTargetId, .PathHint = "missing/target", .Object = {} };

    WriteAsset("ok", "dangling", "node", nodeHeader, nodeValue);

    vy::AssetIndex index;
    ASSERT_TRUE(index.Open(projectRoot / ".vy" / "index.sqlite").Succeeded());
    ASSERT_TRUE(index.Rebuild(projectRoot, registry).Succeeded());

    const std::vector<vy::IndexedProblem> beforeProblems = index.Problems();
    bool sawProjectWide = false;

    for (const vy::IndexedProblem& problem : beforeProblems)
    {
        if (!problem.Id.IsValid())
        {
            sawProjectWide = true;
        }
    }

    ASSERT_TRUE(sawProjectWide);

    const std::array<vy::AssetId, 1> deleted{ missingTargetId };
    ASSERT_TRUE(index.ApplyBatch({}, deleted).Succeeded());

    const std::vector<vy::IndexedProblem> afterProblems = index.Problems();

    for (const vy::IndexedProblem& problem : afterProblems)
    {
        EXPECT_TRUE(problem.Id.IsValid()) << "Expected project-wide problem rows (asset_id = '') to be cleared.";
    }
}

TEST_F(AssetIndexTest, TwentyLayerDiamondDependencyQueryIsExactAndFast)
{
    constexpr int32_t k_Layers = 20;
    std::vector<std::array<vy::AssetId, 2>> layerIds(static_cast<size_t>(k_Layers));

    for (int32_t layer = 0; layer < k_Layers; ++layer)
    {
        layerIds[static_cast<size_t>(layer)][0] = vy::GenerateAssetId();
        layerIds[static_cast<size_t>(layer)][1] = vy::GenerateAssetId();
    }

    const vy::AssetId rootId = vy::GenerateAssetId();
    const vy::AssetId sinkId = vy::GenerateAssetId();

    vy::AssetHeader sinkHeader{};
    sinkHeader.Type = "test.IndexTarget";
    sinkHeader.Id = sinkId;
    sinkHeader.Name = "Sink";
    WriteAsset("diamond", "sink", "target", sinkHeader, IndexTarget{ .Seed = 0 });

    std::vector<vy::AssetLinkEntry> noLinks;
    vy::AssetIndex index;
    ASSERT_TRUE(index.Open(projectRoot / ".vy" / "index.sqlite").Succeeded());

    std::vector<vy::IndexedAssetUpdate> updates;
    updates.reserve(static_cast<size_t>(k_Layers * 2 + 2));

    vy::IndexedAssetUpdate sinkUpdate{};
    sinkUpdate.Header = sinkHeader;
    sinkUpdate.LogicalPath = "diamond/sink";
    sinkUpdate.DiskPath = "diamond/sink.target.vy.json";
    sinkUpdate.Slug = "sink";
    sinkUpdate.FileHash = "0";
    updates.push_back(std::move(sinkUpdate));

    for (int32_t layer = 0; layer < k_Layers; ++layer)
    {
        for (int32_t branch = 0; branch < 2; ++branch)
        {
            vy::IndexedAssetUpdate update{};
            update.Header.Type = "test.IndexNode";
            update.Header.Id = layerIds[static_cast<size_t>(layer)][static_cast<size_t>(branch)];
            update.Header.Name = "L" + std::to_string(layer) + "_B" + std::to_string(branch);
            update.LogicalPath = "diamond/l" + std::to_string(layer) + "_b" + std::to_string(branch);
            update.DiskPath = update.LogicalPath + ".node.vy.json";
            update.Slug = "l" + std::to_string(layer) + "_b" + std::to_string(branch);
            update.FileHash = "0";

            if (layer == 0)
            {
                vy::AssetRefRecord ref{};
                ref.FieldPath = "Source";
                ref.TargetId = sinkId;
                update.Refs.push_back(std::move(ref));
            }
            else
            {
                for (int32_t prevBranch = 0; prevBranch < 2; ++prevBranch)
                {
                    vy::AssetRefRecord ref{};
                    ref.FieldPath = "Source" + std::to_string(prevBranch);
                    ref.TargetId = layerIds[static_cast<size_t>(layer - 1)][static_cast<size_t>(prevBranch)];
                    update.Refs.push_back(std::move(ref));
                }
            }

            updates.push_back(std::move(update));
        }
    }

    vy::IndexedAssetUpdate rootUpdate{};
    rootUpdate.Header.Type = "test.IndexNode";
    rootUpdate.Header.Id = rootId;
    rootUpdate.Header.Name = "Root";
    rootUpdate.LogicalPath = "diamond/root";
    rootUpdate.DiskPath = "diamond/root.node.vy.json";
    rootUpdate.Slug = "root";
    rootUpdate.FileHash = "0";

    for (int32_t branch = 0; branch < 2; ++branch)
    {
        vy::AssetRefRecord ref{};
        ref.FieldPath = "Source" + std::to_string(branch);
        ref.TargetId = layerIds[static_cast<size_t>(k_Layers - 1)][static_cast<size_t>(branch)];
        rootUpdate.Refs.push_back(std::move(ref));
    }

    updates.push_back(std::move(rootUpdate));
    ASSERT_TRUE(index.ApplyBatch(updates, {}).Succeeded());

    const auto start = std::chrono::steady_clock::now();
    const std::vector<vy::IndexedDependency> needs = index.WhatNeeds(rootId, false);
    const std::vector<vy::IndexedDependency> uses = index.WhatUses(sinkId, false);
    const auto elapsedMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();

    EXPECT_EQ(needs.size(), static_cast<size_t>(k_Layers * 2 + 1));
    EXPECT_EQ(uses.size(), static_cast<size_t>(k_Layers * 2 + 1));
    EXPECT_EQ(needs.back().Id, sinkId);
    EXPECT_EQ(needs.back().Depth, k_Layers + 1);
    EXPECT_EQ(uses.back().Id, rootId);
    EXPECT_EQ(uses.back().Depth, k_Layers + 1);
    EXPECT_LT(elapsedMs, 100) << "20-layer diamond dependency walk took " << elapsedMs << " ms";
}
