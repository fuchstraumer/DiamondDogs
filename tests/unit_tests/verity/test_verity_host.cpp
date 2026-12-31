#include "io/TextFile.hpp"
#include "reflect/Describe.hpp"
#include "reflect/SchemaHash.hpp"
#include "verity/AssetFile.hpp"
#include "verity/AssetIndex.hpp"
#include "verity/Proposer.hpp"
#include "verity/SessionJournal.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityHost.hpp"
#include "verity/VerityRefs.hpp"
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <vector>

namespace verityhosttest
{
struct Item
{
    int32_t Value{ 0 };
    std::string Label;
};

struct Holder
{
    vy::Ref<Item> Target{};
};
} // namespace verityhosttest

namespace foundation::reflect
{
template<>
struct Describe<verityhosttest::Item>
{
    using T = verityhosttest::Item;

    static constexpr std::string_view Name = "verityhosttest.Item";
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>{ "Value", &T::Value },
        Field<T, std::string>{ "Label", &T::Label },
    };
};

template<>
struct Describe<verityhosttest::Holder>
{
    using T = verityhosttest::Holder;

    static constexpr std::string_view Name = "verityhosttest.Holder";
    static constexpr std::tuple Fields
    {
        Field<T, vy::Ref<verityhosttest::Item>>{ "Target", &T::Target },
    };
};
} // namespace foundation::reflect

namespace
{
class TempProjectDir
{
public:
    explicit TempProjectDir(std::string_view prefix)
    {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        root = std::filesystem::temp_directory_path() /
               (std::string{ prefix } + "_" + std::to_string(stamp));
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
        std::filesystem::create_directories(root / "assets", ec);
        std::filesystem::create_directories(root / "blobs", ec);
    }

    ~TempProjectDir()
    {
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }

    [[nodiscard]] const std::filesystem::path& Path() const noexcept
    {
        return root;
    }

private:
    std::filesystem::path root;
};

vy::TypeRegistry MakeRegistry()
{
    vy::TypeRegistry registry;

    const vy::RegisterResult itemRes =
        registry.Register<verityhosttest::Item, foundation::reflect::SchemaHash<verityhosttest::Item>()>(
            vy::TypeRegistrationSpec
            {
                .Name = "verityhosttest.Item",
                .ShortType = "itm",
                .SchemaVersion = 1,
                .Storage = vy::StorageKind::Leaf,
            });
    EXPECT_TRUE(itemRes.Succeeded());

    const vy::RegisterResult holderRes =
        registry.Register<verityhosttest::Holder, foundation::reflect::SchemaHash<verityhosttest::Holder>()>(
            vy::TypeRegistrationSpec
            {
                .Name = "verityhosttest.Holder",
                .ShortType = "hld",
                .SchemaVersion = 1,
                .Storage = vy::StorageKind::Leaf,
            });
    EXPECT_TRUE(holderRes.Succeeded());

    registry.Freeze();
    return registry;
}

std::string MakeItemJson(int32_t value, std::string_view label)
{
    nlohmann::ordered_json json;
    json["Value"] = value;
    json["Label"] = std::string{ label };
    return json.dump();
}

int32_t ReadItemValue(const vy::AssetSnapshot& asset)
{
    const nlohmann::ordered_json parsed = nlohmann::ordered_json::parse(asset.Document.DataJson, nullptr, false);

    if (parsed.is_discarded() || !parsed.contains("Value"))
    {
        return -1;
    }

    return parsed["Value"].get<int32_t>();
}

struct ConflictRecorder
{
    std::atomic<int32_t> Count{ 0 };
    std::atomic<bool> SawStale{ false };
    std::atomic<int32_t> LastDiagnosticCount{ 0 };

    static void OnConflict(void* user_data, const vy::OutsideEditConflict& conflict)
    {
        auto* self = static_cast<ConflictRecorder*>(user_data);

        if (self == nullptr)
        {
            return;
        }

        if (!conflict.StaleObjects.empty())
        {
            self->SawStale.store(true, std::memory_order_release);
        }

        self->LastDiagnosticCount.store(static_cast<int32_t>(conflict.Diagnostics.size()),
                                        std::memory_order_release);
        self->Count.fetch_add(1, std::memory_order_acq_rel);
    }
};

vy::CommitResult CreateItem(vy::Committer& committer,
                            const vy::ProposerId& proposer,
                            const vy::AssetId& id,
                            std::string logical_path,
                            std::string name,
                            int32_t value,
                            std::string_view label,
                            std::vector<std::string> tags)
{
    vy::Proposal proposal;
    proposal.Proposer = proposer;
    proposal.Description = "create " + name;
    proposal.Ops.push_back(vy::OpCreateAsset
    {
        .Asset = id,
        .Type = "verityhosttest.Item",
        .LogicalPath = std::move(logical_path),
        .Name = std::move(name),
        .InitialDataJson = MakeItemJson(value, label),
        .Tags = std::move(tags),
        .Prototype = std::nullopt,
    });
    return committer.Submit(std::move(proposal));
}
} // namespace

TEST(VerityHostTests, LockExclusivityAndReadOnlyFallback)
{
    const TempProjectDir project{ "verity_host_lock" };
    const vy::TypeRegistry registry = MakeRegistry();

    vy::HostOptions primaryOpts;
    primaryOpts.WriteDebounceMs = 50;
    primaryOpts.EnableFileWatcher = false;
    primaryOpts.EnableIndexWriter = false;

    vy::VerityHost primary;
    const vy::HostOpenResult primaryOpen = primary.Open(project.Path(), registry, primaryOpts);
    ASSERT_TRUE(primaryOpen.Succeeded());
    EXPECT_FALSE(primaryOpen.ReadOnlyMode);
    EXPECT_TRUE(primary.IsOpen());
    EXPECT_FALSE(primary.IsReadOnly());

    vy::VerityHost blocked;
    const vy::HostOpenResult blockedOpen = blocked.Open(project.Path(), registry, primaryOpts);
    EXPECT_FALSE(blockedOpen.Succeeded());
    EXPECT_EQ(blockedOpen.Code, vy::VerityCode::HostAlreadyLocked);
    EXPECT_FALSE(blocked.IsOpen());

    vy::HostOptions readOnlyOpts = primaryOpts;
    readOnlyOpts.AllowReadOnlyFallback = true;

    vy::VerityHost reader;
    const vy::HostOpenResult readerOpen = reader.Open(project.Path(), registry, readOnlyOpts);
    ASSERT_TRUE(readerOpen.Succeeded());
    EXPECT_TRUE(readerOpen.ReadOnlyMode);
    EXPECT_TRUE(reader.IsOpen());
    EXPECT_TRUE(reader.IsReadOnly());

    reader.Close();
    primary.Close();

    vy::VerityHost reopened;
    const vy::HostOpenResult reopenedRes = reopened.Open(project.Path(), registry, primaryOpts);
    ASSERT_TRUE(reopenedRes.Succeeded());
    EXPECT_FALSE(reopenedRes.ReadOnlyMode);
    reopened.Close();
}

TEST(VerityHostTests, CommitWriteThroughAndReopen)
{
    const TempProjectDir project{ "verity_host_roundtrip" };
    const vy::TypeRegistry registry = MakeRegistry();
    const vy::AssetId itemId = vy::GenerateAssetId();
    const vy::ProposerId user{ .Kind = vy::ProposerKind::User, .Name = "editor" };

    vy::HostOptions options;
    options.WriteDebounceMs = 50;
    options.EnableFileWatcher = false;
    options.EnableIndexWriter = true;

    {
        vy::VerityHost host;
        ASSERT_TRUE(host.Open(project.Path(), registry, options).Succeeded());

        const vy::CommitResult created = CreateItem(
            host.GetCommitter(),
            user,
            itemId,
            "items/sword",
            "Sword",
            42,
            "sharp",
            { "weapon" });
        ASSERT_TRUE(created.Succeeded());

        host.FlushAll();
        host.Close();
    }

    {
        vy::VerityHost reopened;
        const vy::HostOpenResult openRes = reopened.Open(project.Path(), registry, options);
        ASSERT_TRUE(openRes.Succeeded());
        EXPECT_EQ(openRes.LoadedAssets, 1);
        EXPECT_EQ(openRes.ReplayedJournalEntries, 0);

        vy::SnapshotHandle snap = reopened.ReadSnapshot();
        const vy::AssetSnapshot* found = snap->Find(itemId);
        ASSERT_NE(found, nullptr);
        EXPECT_EQ(found->Document.Header.Name, "Sword");
        EXPECT_EQ(ReadItemValue(*found), 42);
        snap.Reset();

        reopened.Close();
    }
}

TEST(VerityHostTests, CrashRecoveryReplaysJournalOverStaleDiskFile)
{
    const TempProjectDir project{ "verity_host_recovery" };
    const vy::TypeRegistry registry = MakeRegistry();
    const vy::AssetId itemId = vy::GenerateAssetId();
    const vy::ProposerId user{ .Kind = vy::ProposerKind::User, .Name = "editor" };

    vy::HostOptions options;
    options.WriteDebounceMs = 50;
    options.EnableFileWatcher = false;
    options.EnableIndexWriter = false;

    std::filesystem::path assetFilePath;
    std::string oldDiskText;

    // Seed an initial committed asset on disk and close cleanly.
    {
        vy::VerityHost host;
        ASSERT_TRUE(host.Open(project.Path(), registry, options).Succeeded());
        ASSERT_TRUE(CreateItem(
            host.GetCommitter(),
            user,
            itemId,
            "items/shield",
            "Shield",
            10,
            "wood",
            {}).Succeeded());
        host.FlushAll();

        vy::SnapshotHandle snap = host.ReadSnapshot();
        const vy::AssetSnapshot* found = snap->Find(itemId);
        ASSERT_NE(found, nullptr);
        assetFilePath = project.Path() / "assets" / found->DiskPath;
        snap.Reset();
        host.Close();
    }

    const std::optional<std::string> savedOldText = foundation::io::ReadTextFile(assetFilePath);
    ASSERT_TRUE(savedOldText.has_value());
    oldDiskText = *savedOldText;

    // Simulate a crash where a journal entry committed Value = 99, while disk still has Value = 10.
    const std::filesystem::path journalDir = project.Path() / ".vy" / "journal";
    {
        vy::SessionJournal crashJournal;
        ASSERT_TRUE(crashJournal.Open(journalDir, "crash_session").Succeeded());

        vy::OpSetField setOp;
        setOp.Asset = itemId;
        setOp.Object = vy::ObjectId{ 0 };
        setOp.FieldPath = "Value";
        setOp.ValueJson = vy::MakeIntJson(99);

        const vy::ProposalOp ops[] = { setOp };
        ASSERT_TRUE(crashJournal.Append(vy::Revision{ 2u }, user, "bump value", ops).Succeeded());
        crashJournal.Close();
    }

    ASSERT_TRUE(foundation::io::ReplaceTextFile(assetFilePath, oldDiskText));

    // Reopening must replay the journal, update both snapshot and disk file to Value = 99.
    {
        vy::VerityHost recovered;
        const vy::HostOpenResult openRes = recovered.Open(project.Path(), registry, options);
        ASSERT_TRUE(openRes.Succeeded());
        EXPECT_GT(openRes.ReplayedJournalEntries, 0);

        vy::SnapshotHandle snap = recovered.ReadSnapshot();
        const vy::AssetSnapshot* found = snap->Find(itemId);
        ASSERT_NE(found, nullptr);
        EXPECT_EQ(ReadItemValue(*found), 99);
        snap.Reset();

        const std::optional<std::string> diskAfter = foundation::io::ReadTextFile(assetFilePath);
        ASSERT_TRUE(diskAfter.has_value());
        const vy::AssetReadResult readAfter = vy::ReadAssetDocument(*diskAfter, registry);
        ASSERT_TRUE(readAfter.Succeeded());
        const nlohmann::ordered_json parsedAfter =
            nlohmann::ordered_json::parse(readAfter.Document.DataJson, nullptr, false);
        ASSERT_FALSE(parsedAfter.is_discarded());
        EXPECT_EQ(parsedAfter["Value"].get<int32_t>(), 99);

        recovered.Close();
    }
}

TEST(VerityHostTests, OutsideEditCleanConflictAndInvalidJson)
{
    const TempProjectDir project{ "verity_host_outside" };
    const vy::TypeRegistry registry = MakeRegistry();
    const vy::AssetId itemId = vy::GenerateAssetId();
    const vy::ProposerId user{ .Kind = vy::ProposerKind::User, .Name = "editor" };

    vy::HostOptions options;
    options.WriteDebounceMs = 5000;
    options.EnableFileWatcher = true;
    options.EnableIndexWriter = false;

    ConflictRecorder conflicts;
    vy::VerityHost host;
    host.SetConflictCallback(&ConflictRecorder::OnConflict, &conflicts);
    ASSERT_TRUE(host.Open(project.Path(), registry, options).Succeeded());

    ASSERT_TRUE(CreateItem(
        host.GetCommitter(),
        user,
        itemId,
        "items/gem",
        "Gem",
        5,
        "rough",
        {}).Succeeded());
    host.FlushAll();

    std::filesystem::path assetFilePath;
    {
        vy::SnapshotHandle snap = host.ReadSnapshot();
        const vy::AssetSnapshot* found = snap->Find(itemId);
        ASSERT_NE(found, nullptr);
        assetFilePath = project.Path() / "assets" / found->DiskPath;
        snap.Reset();
    }

    // (a) Clean external edit updates the snapshot as ProposerKind::Disk.
    {
        const std::optional<std::string> currentText = foundation::io::ReadTextFile(assetFilePath);
        ASSERT_TRUE(currentText.has_value());
        vy::AssetReadResult read = vy::ReadAssetDocument(*currentText, registry);
        ASSERT_TRUE(read.Succeeded());

        nlohmann::ordered_json data = nlohmann::ordered_json::parse(read.Document.DataJson, nullptr, false);
        ASSERT_FALSE(data.is_discarded());
        data["Value"] = 25;
        data["Label"] = "polished";
        read.Document.DataJson = data.dump();

        const vy::AssetWriteResult written = vy::WriteAssetDocument(read.Document);
        ASSERT_TRUE(written.Succeeded());
        ASSERT_TRUE(foundation::io::ReplaceTextFile(assetFilePath, written.JsonText));

        host.ScanOutsideEditsNow();

        vy::SnapshotHandle snap = host.ReadSnapshot();
        const vy::AssetSnapshot* found = snap->Find(itemId);
        ASSERT_NE(found, nullptr);
        EXPECT_EQ(ReadItemValue(*found), 25);
        EXPECT_EQ(found->LastModifiedBy.Kind, vy::ProposerKind::Disk);
        snap.Reset();
        EXPECT_EQ(conflicts.Count.load(std::memory_order_acquire), 0);
    }

    // (b) Editor edits asset while disk still holds the older revision -> external edit conflicts (Stale).
    {
        vy::Proposal editorEdit;
        editorEdit.Proposer = user;
        editorEdit.Description = "editor update";
        editorEdit.Ops.push_back(vy::OpSetField
        {
            .Asset = itemId,
            .Object = vy::ObjectId{ 0 },
            .FieldPath = "Value",
            .ValueJson = vy::MakeIntJson(77),
        });
        ASSERT_TRUE(host.GetCommitter().Submit(std::move(editorEdit)).Succeeded());

        // Write a different external version BEFORE FileWriter flushes the editor edit.
        const std::optional<std::string> diskText = foundation::io::ReadTextFile(assetFilePath);
        ASSERT_TRUE(diskText.has_value());
        vy::AssetReadResult read = vy::ReadAssetDocument(*diskText, registry);
        ASSERT_TRUE(read.Succeeded());
        nlohmann::ordered_json data = nlohmann::ordered_json::parse(read.Document.DataJson, nullptr, false);
        data["Value"] = 123;
        read.Document.DataJson = data.dump();
        const vy::AssetWriteResult written = vy::WriteAssetDocument(read.Document);
        ASSERT_TRUE(written.Succeeded());
        ASSERT_TRUE(foundation::io::ReplaceTextFile(assetFilePath, written.JsonText));

        host.ScanOutsideEditsNow();

        EXPECT_TRUE(conflicts.SawStale.load(std::memory_order_acquire));
        EXPECT_GE(conflicts.Count.load(std::memory_order_acquire), 1);

        vy::SnapshotHandle snap = host.ReadSnapshot();
        const vy::AssetSnapshot* found = snap->Find(itemId);
        ASSERT_NE(found, nullptr);
        EXPECT_EQ(ReadItemValue(*found), 77);
        snap.Reset();
    }

    // (c) External write of invalid JSON is refused and leaves the snapshot untouched.
    {
        const int32_t priorConflicts = conflicts.Count.load(std::memory_order_acquire);
        ASSERT_TRUE(foundation::io::ReplaceTextFile(assetFilePath, "{ not valid json !!!"));
        host.ScanOutsideEditsNow();

        EXPECT_GT(conflicts.Count.load(std::memory_order_acquire), priorConflicts);
        EXPECT_GT(conflicts.LastDiagnosticCount.load(std::memory_order_acquire), 0);

        vy::SnapshotHandle snap = host.ReadSnapshot();
        const vy::AssetSnapshot* found = snap->Find(itemId);
        ASSERT_NE(found, nullptr);
        EXPECT_EQ(ReadItemValue(*found), 77);
        snap.Reset();
    }

    host.Close();
}

TEST(VerityHostTests, BatchedIndexWriterMatchesRebuildAndHasNoBusyStatements)
{
    const TempProjectDir project{ "verity_host_index_batch" };
    const vy::TypeRegistry registry = MakeRegistry();
    const vy::ProposerId user{ .Kind = vy::ProposerKind::User, .Name = "editor" };

    vy::HostOptions options;
    options.WriteDebounceMs = 50;
    options.EnableFileWatcher = false;
    options.EnableIndexWriter = true;

    vy::VerityHost host;
    ASSERT_TRUE(host.Open(project.Path(), registry, options).Succeeded());

    const vy::AssetId targetItemId = vy::GenerateAssetId();
    ASSERT_TRUE(CreateItem(
        host.GetCommitter(),
        user,
        targetItemId,
        "items/core",
        "Core Crystal",
        100,
        "alpha",
        { "rare", "core" }).Succeeded());

    // Create a Holder referencing targetItemId.
    const vy::AssetId holderId = vy::GenerateAssetId();
    {
        vy::Proposal holderProposal;
        holderProposal.Proposer = user;
        holderProposal.Description = "create holder";
        nlohmann::ordered_json holderJson;
        holderJson["Target"] = nlohmann::ordered_json
        {
            {
                "ref",
                nlohmann::ordered_json
                {
                    { "id", targetItemId.ToUuidString() },
                    { "path", "items/core" },
                },
            },
        };
        holderProposal.Ops.push_back(vy::OpCreateAsset
        {
            .Asset = holderId,
            .Type = "verityhosttest.Holder",
            .LogicalPath = "holders/pedestal",
            .Name = "Pedestal",
            .InitialDataJson = holderJson.dump(),
            .Tags = { "prop" },
            .Prototype = std::nullopt,
        });
        ASSERT_TRUE(host.GetCommitter().Submit(std::move(holderProposal)).Succeeded());
    }

    // 50 rapid creates, updates, and deletes.
    std::vector<vy::AssetId> createdIds;
    createdIds.reserve(30);

    for (int32_t i = 0; i < 30; ++i)
    {
        const vy::AssetId id = vy::GenerateAssetId();
        createdIds.push_back(id);
        ASSERT_TRUE(CreateItem(
            host.GetCommitter(),
            user,
            id,
            "items/item_" + std::to_string(i),
            "Item " + std::to_string(i),
            i,
            "batch",
            { "batch", (i % 2 == 0) ? "even" : "odd" }).Succeeded());
    }

    for (int32_t i = 0; i < 10; ++i)
    {
        vy::Proposal update;
        update.Proposer = user;
        update.Description = "update item";
        update.Ops.push_back(vy::OpSetField
        {
            .Asset = createdIds[static_cast<size_t>(i)],
            .Object = vy::ObjectId{ 0 },
            .FieldPath = "Value",
            .ValueJson = vy::MakeIntJson(1000 + i),
        });
        ASSERT_TRUE(host.GetCommitter().Submit(std::move(update)).Succeeded());
    }

    for (int32_t i = 20; i < 30; ++i)
    {
        vy::Proposal del;
        del.Proposer = user;
        del.Description = "delete item";
        del.Ops.push_back(vy::OpDeleteAsset
        {
            .Asset = createdIds[static_cast<size_t>(i)],
        });
        ASSERT_TRUE(host.GetCommitter().Submit(std::move(del)).Succeeded());
    }

    host.FlushAll();

    EXPECT_GT(host.IndexCompletedBatchCount(), 0);
    EXPECT_LT(host.IndexCompletedBatchCount(), 50);
    EXPECT_GE(host.IndexTotalItemsApplied(), 20);

    vy::AssetIndex liveIndex;
    ASSERT_TRUE(host.OpenReadOnlyIndex(liveIndex).Succeeded());
    EXPECT_FALSE(liveIndex.HasBusyStatements());

    vy::AssetIndex rebuiltIndex;
    ASSERT_TRUE(rebuiltIndex.Open(":memory:").Succeeded());
    ASSERT_TRUE(rebuiltIndex.Rebuild(project.Path(), registry).Succeeded());
    EXPECT_FALSE(rebuiltIndex.HasBusyStatements());

    const std::vector<vy::IndexedAsset> liveAll = liveIndex.ListAllAssets();
    const std::vector<vy::IndexedAsset> rebuiltAll = rebuiltIndex.ListAllAssets();
    ASSERT_EQ(liveAll.size(), rebuiltAll.size());

    for (size_t i = 0; i < liveAll.size(); ++i)
    {
        EXPECT_EQ(liveAll[i].Id, rebuiltAll[i].Id);
        EXPECT_EQ(liveAll[i].Type, rebuiltAll[i].Type);
        EXPECT_EQ(liveAll[i].Path, rebuiltAll[i].Path);
        EXPECT_EQ(liveAll[i].Name, rebuiltAll[i].Name);
        EXPECT_EQ(liveAll[i].Slug, rebuiltAll[i].Slug);
        EXPECT_EQ(liveAll[i].FileHash, rebuiltAll[i].FileHash);
        EXPECT_EQ(liveAll[i].ReadOnly, rebuiltAll[i].ReadOnly);
    }

    const std::string_view coreTag[] = { "core" };
    const std::vector<vy::IndexedAsset> liveSearch = liveIndex.Search("Crystal", coreTag);
    const std::vector<vy::IndexedAsset> rebuiltSearch = rebuiltIndex.Search("Crystal", coreTag);
    ASSERT_EQ(liveSearch.size(), rebuiltSearch.size());
    ASSERT_EQ(liveSearch.size(), 1u);
    EXPECT_EQ(liveSearch[0].Id, targetItemId);

    const std::vector<vy::IndexedDependency> liveUses = liveIndex.WhatUses(targetItemId, true);
    const std::vector<vy::IndexedDependency> rebuiltUses = rebuiltIndex.WhatUses(targetItemId, true);
    ASSERT_EQ(liveUses.size(), rebuiltUses.size());
    ASSERT_EQ(liveUses.size(), 1u);
    EXPECT_EQ(liveUses[0].Id, holderId);

    EXPECT_EQ(liveIndex.TagsOf(targetItemId), rebuiltIndex.TagsOf(targetItemId));
    EXPECT_FALSE(liveIndex.HasBusyStatements());
    EXPECT_FALSE(rebuiltIndex.HasBusyStatements());

    liveIndex.Close();
    rebuiltIndex.Close();
    host.Close();
}

TEST(VerityHostTests, JournalReplayHandlesAbsentPreStateForCreateEditDeleteChain)
{
    const TempProjectDir project{ "verity_host_absent_chain" };
    const vy::TypeRegistry registry = MakeRegistry();
    const vy::AssetId itemId = vy::GenerateAssetId();
    const vy::ProposerId user{ .Kind = vy::ProposerKind::User, .Name = "editor" };
    const std::filesystem::path journalDir = project.Path() / ".vy" / "journal";
    const std::filesystem::path backupDir = project.Path() / "journal_backup";

    vy::HostOptions options;
    options.WriteDebounceMs = 60000;
    options.EnableFileWatcher = false;
    options.EnableIndexWriter = false;

    {
        vy::VerityHost host;
        ASSERT_TRUE(host.Open(project.Path(), registry, options).Succeeded());

        ASSERT_TRUE(CreateItem(
            host.GetCommitter(),
            user,
            itemId,
            "items/ephemeral",
            "Ephemeral",
            10,
            "v1",
            {}).Succeeded());

        vy::Proposal edit;
        edit.Proposer = user;
        edit.Description = "edit ephemeral";
        edit.Ops.push_back(vy::OpSetField
        {
            .Asset = itemId,
            .Object = vy::ObjectId{ 0 },
            .FieldPath = "Value",
            .ValueJson = vy::MakeIntJson(42),
        });
        ASSERT_TRUE(host.GetCommitter().Submit(std::move(edit)).Succeeded());

        vy::Proposal del;
        del.Proposer = user;
        del.Description = "delete ephemeral";
        del.Ops.push_back(vy::OpDeleteAsset{ .Asset = itemId });
        ASSERT_TRUE(host.GetCommitter().Submit(std::move(del)).Succeeded());

        // Capture un-flushed journal before Close() truncates it.
        std::error_code ec;
        std::filesystem::create_directories(backupDir, ec);
        for (const std::filesystem::directory_entry& entry :
             std::filesystem::directory_iterator(journalDir, ec))
        {
            if (entry.is_regular_file(ec) && entry.path().extension() == ".vyj")
            {
                std::filesystem::copy_file(
                    entry.path(),
                    backupDir / entry.path().filename(),
                    std::filesystem::copy_options::overwrite_existing,
                    ec);
            }
        }

        host.Close();
    }

    // Restore un-flushed journal onto an empty assets directory (simulating crash before flush).
    std::error_code ec;
    std::filesystem::remove_all(project.Path() / "assets", ec);
    std::filesystem::create_directories(project.Path() / "assets", ec);
    for (const std::filesystem::directory_entry& entry :
         std::filesystem::directory_iterator(backupDir, ec))
    {
        std::filesystem::copy_file(
            entry.path(),
            journalDir / entry.path().filename(),
            std::filesystem::copy_options::overwrite_existing,
            ec);
    }

    {
        vy::VerityHost reopened;
        const vy::HostOpenResult openRes = reopened.Open(project.Path(), registry, options);
        ASSERT_TRUE(openRes.Succeeded());
        EXPECT_FALSE(openRes.JournalQuarantined);
        EXPECT_EQ(openRes.ReplayedJournalEntries, 3);

        vy::SnapshotHandle snap = reopened.ReadSnapshot();
        EXPECT_EQ(snap->Find(itemId), nullptr);
        EXPECT_EQ(snap->AssetCount(), 0);
        snap.Reset();

        reopened.Close();
    }
}

TEST(VerityHostTests, JournalReplayQuarantinesMismatchedBranchOnStartup)
{
    const TempProjectDir project{ "verity_host_quarantine" };
    const vy::TypeRegistry registry = MakeRegistry();
    const vy::AssetId itemId = vy::GenerateAssetId();
    const vy::ProposerId user{ .Kind = vy::ProposerKind::User, .Name = "editor" };
    const std::filesystem::path journalDir = project.Path() / ".vy" / "journal";
    const std::filesystem::path backupDir = project.Path() / "journal_backup";

    vy::HostOptions options;
    options.WriteDebounceMs = 60000;
    options.EnableFileWatcher = false;
    options.EnableIndexWriter = false;

    std::filesystem::path assetFilePath;

    // Seed an initial committed asset on disk and close cleanly.
    {
        vy::VerityHost host;
        ASSERT_TRUE(host.Open(project.Path(), registry, options).Succeeded());
        ASSERT_TRUE(CreateItem(
            host.GetCommitter(),
            user,
            itemId,
            "items/branch_item",
            "BranchItem",
            10,
            "base",
            {}).Succeeded());
        host.FlushAll();

        vy::SnapshotHandle snap = host.ReadSnapshot();
        const vy::AssetSnapshot* found = snap->Find(itemId);
        ASSERT_NE(found, nullptr);
        assetFilePath = project.Path() / "assets" / found->DiskPath;
        snap.Reset();
        host.Close();
    }

    // Reopen, commit an edit with long debounce, and capture the un-flushed journal.
    {
        vy::VerityHost host;
        ASSERT_TRUE(host.Open(project.Path(), registry, options).Succeeded());

        vy::Proposal edit;
        edit.Proposer = user;
        edit.Description = "unflushed edit";
        edit.Ops.push_back(vy::OpSetField
        {
            .Asset = itemId,
            .Object = vy::ObjectId{ 0 },
            .FieldPath = "Value",
            .ValueJson = vy::MakeIntJson(999),
        });
        ASSERT_TRUE(host.GetCommitter().Submit(std::move(edit)).Succeeded());

        std::error_code ec;
        std::filesystem::create_directories(backupDir, ec);
        for (const std::filesystem::directory_entry& entry :
             std::filesystem::directory_iterator(journalDir, ec))
        {
            if (entry.is_regular_file(ec) && entry.path().extension() == ".vyj")
            {
                std::filesystem::copy_file(
                    entry.path(),
                    backupDir / entry.path().filename(),
                    std::filesystem::copy_options::overwrite_existing,
                    ec);
            }
        }

        host.Close();
    }

    // Simulate `git checkout` changing the file on disk to a completely different branch value.
    const std::optional<std::string> baseText = foundation::io::ReadTextFile(assetFilePath);
    ASSERT_TRUE(baseText.has_value());
    vy::AssetReadResult branchRead = vy::ReadAssetDocument(*baseText, registry);
    ASSERT_TRUE(branchRead.Succeeded());
    nlohmann::ordered_json branchData =
        nlohmann::ordered_json::parse(branchRead.Document.DataJson, nullptr, false);
    ASSERT_FALSE(branchData.is_discarded());
    branchData["Value"] = 555;
    branchData["Label"] = "other-branch";
    branchRead.Document.DataJson = branchData.dump();
    const vy::AssetWriteResult branchWritten = vy::WriteAssetDocument(branchRead.Document);
    ASSERT_TRUE(branchWritten.Succeeded());
    ASSERT_TRUE(foundation::io::ReplaceTextFile(assetFilePath, branchWritten.JsonText));

    // Restore un-flushed journal.
    std::error_code ec;
    for (const std::filesystem::directory_entry& entry :
         std::filesystem::directory_iterator(backupDir, ec))
    {
        std::filesystem::copy_file(
            entry.path(),
            journalDir / entry.path().filename(),
            std::filesystem::copy_options::overwrite_existing,
            ec);
    }

    {
        vy::VerityHost reopened;
        const vy::HostOpenResult openRes = reopened.Open(project.Path(), registry, options);
        ASSERT_TRUE(openRes.Succeeded());
        EXPECT_TRUE(openRes.JournalQuarantined);
        EXPECT_EQ(openRes.ReplayedJournalEntries, 0);

        const std::filesystem::path quarantineDir = journalDir / "quarantine";
        ASSERT_TRUE(std::filesystem::is_directory(quarantineDir));
        int32_t quarantinedFiles = 0;
        for (const std::filesystem::directory_entry& entry :
             std::filesystem::directory_iterator(quarantineDir, ec))
        {
            if (entry.is_regular_file(ec) && entry.path().extension() == ".vyj")
            {
                ++quarantinedFiles;
            }
        }
        EXPECT_GE(quarantinedFiles, 1);

        // Checked-out branch file on disk and in snapshot must NOT be overwritten.
        vy::SnapshotHandle snap = reopened.ReadSnapshot();
        const vy::AssetSnapshot* found = snap->Find(itemId);
        ASSERT_NE(found, nullptr);
        EXPECT_EQ(ReadItemValue(*found), 555);
        snap.Reset();

        const std::optional<std::string> diskAfter = foundation::io::ReadTextFile(assetFilePath);
        ASSERT_TRUE(diskAfter.has_value());
        EXPECT_EQ(*diskAfter, branchWritten.JsonText);

        reopened.Close();
    }
}

TEST(VerityHostTests, ExternalBatchIngestsCrossReferencingFilesAtomically)
{
    const TempProjectDir project{ "verity_host_batch_refs" };
    const vy::TypeRegistry registry = MakeRegistry();

    vy::HostOptions options;
    options.WriteDebounceMs = 5000;
    options.WatcherQuietWindowMs = 50;
    options.EnableFileWatcher = true;
    options.EnableIndexWriter = false;

    ConflictRecorder conflicts;
    vy::VerityHost host;
    host.SetConflictCallback(&ConflictRecorder::OnConflict, &conflicts);
    ASSERT_TRUE(host.Open(project.Path(), registry, options).Succeeded());

    const vy::AssetId targetId = vy::GenerateAssetId();
    const vy::AssetId consumerId = vy::GenerateAssetId();

    vy::AssetDocument targetDoc;
    targetDoc.Header.FormatVersion = 1;
    targetDoc.Header.Id = targetId;
    targetDoc.Header.Type = "verityhosttest.Item";
    targetDoc.Header.SchemaVersion = 1;
    targetDoc.Header.Name = "Target";
    targetDoc.DataJson = MakeItemJson(7, "target");
    const vy::AssetWriteResult targetWritten = vy::WriteAssetDocument(targetDoc);
    ASSERT_TRUE(targetWritten.Succeeded());

    nlohmann::ordered_json holderData;
    holderData["Target"] = nlohmann::ordered_json
    {
        {
            "ref",
            nlohmann::ordered_json
            {
                { "id", targetId.ToUuidString() },
                { "path", "items/target" },
            },
        },
    };
    vy::AssetDocument consumerDoc;
    consumerDoc.Header.FormatVersion = 1;
    consumerDoc.Header.Id = consumerId;
    consumerDoc.Header.Type = "verityhosttest.Holder";
    consumerDoc.Header.SchemaVersion = 1;
    consumerDoc.Header.Name = "Consumer";
    consumerDoc.DataJson = holderData.dump();
    const vy::AssetWriteResult consumerWritten = vy::WriteAssetDocument(consumerDoc);
    ASSERT_TRUE(consumerWritten.Succeeded());

    const std::filesystem::path itemsDir = project.Path() / "assets" / "items";
    std::error_code ec;
    std::filesystem::create_directories(itemsDir, ec);
    ASSERT_TRUE(foundation::io::ReplaceTextFile(
        itemsDir / ("target." + targetId.ShortHex() + ".itm.vy.json"),
        targetWritten.JsonText));
    ASSERT_TRUE(foundation::io::ReplaceTextFile(
        itemsDir / ("consumer." + consumerId.ShortHex() + ".hld.vy.json"),
        consumerWritten.JsonText));

    host.ScanOutsideEditsNow();

    EXPECT_EQ(conflicts.Count.load(std::memory_order_acquire), 0);

    vy::SnapshotHandle snap = host.ReadSnapshot();
    const vy::AssetSnapshot* targetSnap = snap->Find(targetId);
    const vy::AssetSnapshot* consumerSnap = snap->Find(consumerId);
    ASSERT_NE(targetSnap, nullptr);
    ASSERT_NE(consumerSnap, nullptr);
    EXPECT_EQ(targetSnap->LastModifiedBy.Kind, vy::ProposerKind::Disk);
    EXPECT_EQ(consumerSnap->LastModifiedBy.Kind, vy::ProposerKind::Disk);
    EXPECT_EQ(targetSnap->AssetRevision, consumerSnap->AssetRevision);
    snap.Reset();

    host.Close();
}
