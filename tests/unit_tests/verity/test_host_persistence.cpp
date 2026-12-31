#include "verity/Committer.hpp"
#include "verity/FileWatcher.hpp"
#include "verity/FileWriter.hpp"
#include "verity/HostLock.hpp"
#include "verity/SessionJournal.hpp"
#include "verity/TypeRegistry.hpp"
#include "io/TextFile.hpp"
#include "reflect/Describe.hpp"
#include "reflect/SchemaHash.hpp"
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <thread>
#include <tuple>
#include <variant>
#include <vector>

namespace persistencetest
{
struct Counter
{
    int32_t Count{ 0 };
};
} // namespace persistencetest

namespace foundation::reflect
{
template<>
struct Describe<persistencetest::Counter>
{
    using T = persistencetest::Counter;

    static constexpr std::string_view Name = "persistencetest.Counter";
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>{ "Count", &T::Count },
    };
};
} // namespace foundation::reflect

namespace
{
class TempDirGuard
{
public:
    explicit TempDirGuard(std::string_view name) :
        path{ std::filesystem::temp_directory_path() /
              ("vy_persistence_" + std::string{ name } + "_" + vy::GenerateAssetId().ShortHex()) }
    {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
        std::filesystem::create_directories(path, ec);
    }

    ~TempDirGuard()
    {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }

    [[nodiscard]] const std::filesystem::path& Path() const noexcept
    {
        return path;
    }

private:
    std::filesystem::path path;
};

vy::TypeRegistry MakeTestRegistry()
{
    vy::TypeRegistry registry;
    const vy::RegisterResult res =
        registry.Register<persistencetest::Counter, foundation::reflect::SchemaHash<persistencetest::Counter>()>(
            vy::TypeRegistrationSpec
            {
                .Name = "persistencetest.Counter",
                .ShortType = "ctr",
                .SchemaVersion = 1,
                .Storage = vy::StorageKind::Leaf,
            });
    EXPECT_TRUE(res.Succeeded());
    registry.Freeze();
    return registry;
}

std::string ReadAssetDiskPath(const vy::Committer& committer, const vy::AssetId& id)
{
    const vy::SnapshotHandle snap = committer.ReadSnapshot();
    const vy::AssetSnapshot* asset = snap->Find(id);
    if (asset == nullptr)
    {
        return {};
    }

    return asset->DiskPath;
}
} // namespace

TEST(HostPersistenceTest, HostLockAcquireConflictReleaseReacquire)
{
    TempDirGuard temp{ "hostlock" };

    vy::HostLock first;
    const vy::HostLockResult r1 = first.Acquire(temp.Path());
    ASSERT_TRUE(r1.Succeeded());
    EXPECT_TRUE(first.IsHeld());
    EXPECT_TRUE(std::filesystem::exists(first.LockFilePath()));

    vy::HostLock second;
    const vy::HostLockResult r2 = second.Acquire(temp.Path());
    EXPECT_EQ(r2.Code, vy::VerityCode::HostAlreadyLocked);
    EXPECT_FALSE(second.IsHeld());

    first.Release();
    EXPECT_FALSE(first.IsHeld());

    const vy::HostLockResult r3 = second.Acquire(temp.Path());
    ASSERT_TRUE(r3.Succeeded());
    EXPECT_TRUE(second.IsHeld());
    second.Release();
}

TEST(HostPersistenceTest, SessionJournalRoundTripsAllTwelveOpsAndRecoversTornTail)
{
    TempDirGuard temp{ "journal" };
    const std::filesystem::path journalDir = temp.Path() / "journal";

    vy::SessionJournal journal;
    ASSERT_TRUE(journal.Open(journalDir, "session_001").Succeeded());
    ASSERT_TRUE(journal.IsOpen());

    const vy::AssetId assetId = vy::GenerateAssetId();
    const vy::AssetId protoId = vy::GenerateAssetId();
    const vy::ProposerId user{ .Kind = vy::ProposerKind::User, .Name = "Tester" };

    std::vector<vy::ProposalOp> ops;
    ops.push_back(vy::OpSetField
    {
        .Asset = assetId,
        .Object = vy::ObjectId{ 1 },
        .FieldPath = "Count",
        .ValueJson = vy::MakeIntJson(42),
    });
    ops.push_back(vy::OpAddObject
    {
        .Asset = assetId,
        .Object = vy::ObjectId{ 2 },
        .ObjectJson = R"({"x":1})",
    });
    ops.push_back(vy::OpRemoveObject
    {
        .Asset = assetId,
        .Object = vy::ObjectId{ 3 },
    });
    ops.push_back(vy::OpResizeSequence
    {
        .Asset = assetId,
        .Object = vy::ObjectId{ 4 },
        .FieldPath = "Items",
        .NewSize = 7,
    });
    ops.push_back(vy::OpEmplaceOptional
    {
        .Asset = assetId,
        .Object = vy::ObjectId{ 5 },
        .FieldPath = "Opt",
        .ValueJson = vy::MakeStringJson("hello"),
    });
    ops.push_back(vy::OpResetOptional
    {
        .Asset = assetId,
        .Object = vy::ObjectId{ 6 },
        .FieldPath = "Opt",
    });
    ops.push_back(vy::OpSetVariantIndex
    {
        .Asset = assetId,
        .Object = vy::ObjectId{ 7 },
        .FieldPath = "Var",
        .VariantIndex = 2,
        .ValueJson = vy::MakeBoolJson(true),
    });
    ops.push_back(vy::OpCreateAsset
    {
        .Asset = assetId,
        .Type = "persistencetest.Counter",
        .LogicalPath = "counters/a",
        .Name = "CounterA",
        .InitialDataJson = R"({"Count":0})",
        .Tags = { "gameplay", "hud" },
        .Prototype = protoId,
    });
    ops.push_back(vy::OpDeleteAsset
    {
        .Asset = assetId,
    });
    ops.push_back(vy::OpMoveAsset
    {
        .Asset = assetId,
        .NewLogicalPath = "counters/b",
    });
    ops.push_back(vy::OpSetPrototype
    {
        .Asset = assetId,
        .Prototype = std::nullopt,
    });
    ops.push_back(vy::OpResetOverride
    {
        .Asset = assetId,
        .FieldPath = "Count",
    });

    ASSERT_TRUE(journal.Append(vy::Revision{ 1 }, user, "All twelve ops", ops).Succeeded());
    const std::filesystem::path journalFile = journal.FilePath();
    journal.Close();

    // Append a torn half-line to simulate crash mid-write.
    {
        std::ofstream out(journalFile, std::ios::binary | std::ios::app);
        out << "{\"payload\":{\"desc\":\"torn\",\"ops\":[";
    }

    const vy::JournalReplayResult replay = vy::SessionJournal::ReadAll(journalDir);
    ASSERT_TRUE(replay.Succeeded());
    EXPECT_EQ(replay.DiscardedTailLines, 1);
    ASSERT_EQ(replay.Records.size(), 1u);

    const vy::JournalRecord& rec = replay.Records[0];
    EXPECT_EQ(rec.CommittedRevision, vy::Revision{ 1 });
    EXPECT_EQ(rec.Proposer, user);
    EXPECT_EQ(rec.Description, "All twelve ops");
    ASSERT_EQ(rec.Ops.size(), 12u);

    {
        const auto* op = std::get_if<vy::OpSetField>(&rec.Ops[0]);
        ASSERT_NE(op, nullptr);
        EXPECT_EQ(op->Asset, assetId);
        EXPECT_EQ(op->Object, vy::ObjectId{ 1 });
        EXPECT_EQ(op->FieldPath, "Count");
        EXPECT_EQ(op->ValueJson, "42");
    }
    {
        const auto* op = std::get_if<vy::OpAddObject>(&rec.Ops[1]);
        ASSERT_NE(op, nullptr);
        EXPECT_EQ(op->Object, vy::ObjectId{ 2 });
        EXPECT_EQ(op->ObjectJson, R"({"x":1})");
    }
    {
        const auto* op = std::get_if<vy::OpRemoveObject>(&rec.Ops[2]);
        ASSERT_NE(op, nullptr);
        EXPECT_EQ(op->Object, vy::ObjectId{ 3 });
    }
    {
        const auto* op = std::get_if<vy::OpResizeSequence>(&rec.Ops[3]);
        ASSERT_NE(op, nullptr);
        EXPECT_EQ(op->FieldPath, "Items");
        EXPECT_EQ(op->NewSize, 7);
    }
    {
        const auto* op = std::get_if<vy::OpEmplaceOptional>(&rec.Ops[4]);
        ASSERT_NE(op, nullptr);
        EXPECT_EQ(op->FieldPath, "Opt");
        EXPECT_EQ(op->ValueJson, "\"hello\"");
    }
    {
        const auto* op = std::get_if<vy::OpResetOptional>(&rec.Ops[5]);
        ASSERT_NE(op, nullptr);
        EXPECT_EQ(op->FieldPath, "Opt");
    }
    {
        const auto* op = std::get_if<vy::OpSetVariantIndex>(&rec.Ops[6]);
        ASSERT_NE(op, nullptr);
        EXPECT_EQ(op->FieldPath, "Var");
        EXPECT_EQ(op->VariantIndex, 2);
        EXPECT_EQ(op->ValueJson, "true");
    }
    {
        const auto* op = std::get_if<vy::OpCreateAsset>(&rec.Ops[7]);
        ASSERT_NE(op, nullptr);
        EXPECT_EQ(op->Type, "persistencetest.Counter");
        EXPECT_EQ(op->LogicalPath, "counters/a");
        EXPECT_EQ(op->Name, "CounterA");
        EXPECT_EQ(op->InitialDataJson, R"({"Count":0})");
        ASSERT_EQ(op->Tags.size(), 2u);
        EXPECT_EQ(op->Tags[0], "gameplay");
        EXPECT_EQ(op->Tags[1], "hud");
        EXPECT_EQ(op->Prototype, protoId);
    }
    {
        const auto* op = std::get_if<vy::OpDeleteAsset>(&rec.Ops[8]);
        ASSERT_NE(op, nullptr);
        EXPECT_EQ(op->Asset, assetId);
    }
    {
        const auto* op = std::get_if<vy::OpMoveAsset>(&rec.Ops[9]);
        ASSERT_NE(op, nullptr);
        EXPECT_EQ(op->NewLogicalPath, "counters/b");
    }
    {
        const auto* op = std::get_if<vy::OpSetPrototype>(&rec.Ops[10]);
        ASSERT_NE(op, nullptr);
        EXPECT_FALSE(op->Prototype.has_value());
    }
    {
        const auto* op = std::get_if<vy::OpResetOverride>(&rec.Ops[11]);
        ASSERT_NE(op, nullptr);
        EXPECT_EQ(op->FieldPath, "Count");
    }
}

TEST(HostPersistenceTest, FileWriterCoalescesRapidEditsFlushesMovesAndDeletes)
{
    TempDirGuard temp{ "filewriter" };
    const std::filesystem::path assetsRoot = temp.Path() / "assets";
    std::filesystem::create_directories(assetsRoot);

    const vy::TypeRegistry registry = MakeTestRegistry();
    vy::Committer committer{ registry, nullptr };
    committer.Start();

    vy::FileWriter writer{ committer, assetsRoot, 80 };
    writer.Start();

    const vy::AssetId assetId = vy::GenerateAssetId();
    const vy::ProposerId user{ .Kind = vy::ProposerKind::User, .Name = "Writer" };

    vy::Proposal create{};
    create.Proposer = user;
    create.Description = "Create counter";
    create.Ops.push_back(vy::OpCreateAsset
    {
        .Asset = assetId,
        .Type = "persistencetest.Counter",
        .LogicalPath = "counters/main",
        .Name = "Main",
        .InitialDataJson = R"({"Count":0})",
    });
    ASSERT_TRUE(committer.Submit(std::move(create)).Succeeded());

    // 5 rapid edits within debounce window must coalesce into 1 write.
    for (int32_t i = 1; i <= 5; ++i)
    {
        vy::Proposal edit{};
        edit.Proposer = user;
        edit.Description = "Increment";
        edit.Ops.push_back(vy::OpSetField
        {
            .Asset = assetId,
            .Object = vy::ObjectId{ 0 },
            .FieldPath = "Count",
            .ValueJson = vy::MakeIntJson(i),
        });
        const vy::CommitResult res = committer.Submit(std::move(edit));
        ASSERT_TRUE(res.Succeeded());
        EXPECT_TRUE(writer.Enqueue(vy::FileWriteRequest
        {
            .Id = assetId,
            .RevisionValue = res.CommittedRevision.Value,
            .IsDelete = 0,
        }));
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    EXPECT_EQ(writer.CompletedWriteCount(), 1);

    const std::string oldDiskPath = ReadAssetDiskPath(committer, assetId);
    ASSERT_FALSE(oldDiskPath.empty());
    ASSERT_TRUE(std::filesystem::exists(assetsRoot / oldDiskPath));

    {
        const std::optional<std::string> text = foundation::io::ReadTextFile(assetsRoot / oldDiskPath);
        ASSERT_TRUE(text.has_value());
        const nlohmann::json parsed = nlohmann::json::parse(*text);
        EXPECT_EQ(parsed["data"]["Count"].get<int32_t>(), 5);
    }

    // FlushNow() writes immediately without waiting for debounce.
    {
        vy::Proposal edit{};
        edit.Proposer = user;
        edit.Description = "Set to 99";
        edit.Ops.push_back(vy::OpSetField
        {
            .Asset = assetId,
            .Object = vy::ObjectId{ 0 },
            .FieldPath = "Count",
            .ValueJson = vy::MakeIntJson(99),
        });
        const vy::CommitResult res = committer.Submit(std::move(edit));
        ASSERT_TRUE(res.Succeeded());
        EXPECT_TRUE(writer.Enqueue(vy::FileWriteRequest
        {
            .Id = assetId,
            .RevisionValue = res.CommittedRevision.Value,
            .IsDelete = 0,
        }));
        writer.FlushNow();
        EXPECT_EQ(writer.CompletedWriteCount(), 2);

        const std::optional<std::string> text = foundation::io::ReadTextFile(assetsRoot / oldDiskPath);
        ASSERT_TRUE(text.has_value());
        const nlohmann::json parsed = nlohmann::json::parse(*text);
        EXPECT_EQ(parsed["data"]["Count"].get<int32_t>(), 99);
    }

    // Move writes new file and removes old file.
    {
        vy::Proposal move{};
        move.Proposer = user;
        move.Description = "Move counter";
        move.Ops.push_back(vy::OpMoveAsset
        {
            .Asset = assetId,
            .NewLogicalPath = "moved/main",
        });
        const vy::CommitResult res = committer.Submit(std::move(move));
        ASSERT_TRUE(res.Succeeded());
        EXPECT_TRUE(writer.Enqueue(vy::FileWriteRequest
        {
            .Id = assetId,
            .RevisionValue = res.CommittedRevision.Value,
            .IsDelete = 0,
        }));
        writer.FlushNow();
    }

    const std::string newDiskPath = ReadAssetDiskPath(committer, assetId);
    ASSERT_FALSE(newDiskPath.empty());
    EXPECT_NE(newDiskPath, oldDiskPath);
    EXPECT_FALSE(std::filesystem::exists(assetsRoot / oldDiskPath));
    EXPECT_TRUE(std::filesystem::exists(assetsRoot / newDiskPath));

    // Delete removes file on disk.
    {
        vy::Proposal del{};
        del.Proposer = user;
        del.Description = "Delete counter";
        del.Ops.push_back(vy::OpDeleteAsset
        {
            .Asset = assetId,
        });
        const vy::CommitResult res = committer.Submit(std::move(del));
        ASSERT_TRUE(res.Succeeded());
        EXPECT_TRUE(writer.Enqueue(vy::FileWriteRequest
        {
            .Id = assetId,
            .RevisionValue = res.CommittedRevision.Value,
            .IsDelete = 1,
        }));
        writer.FlushNow();
    }

    EXPECT_FALSE(std::filesystem::exists(assetsRoot / newDiskPath));

    writer.Stop();
    committer.Stop();
}

TEST(HostPersistenceTest, FileWatcherWaitsOutGitIndexLockAndQuietWindow)
{
    TempDirGuard temp{ "watcher_git_lock" };
    const std::filesystem::path gitDir = temp.Path() / ".git";
    const std::filesystem::path lockPath = gitDir / "index.lock";
    const std::filesystem::path assetsRoot = temp.Path() / "assets";
    std::filesystem::create_directories(gitDir);
    std::filesystem::create_directories(assetsRoot);

    struct BatchRecorder
    {
        std::atomic<int32_t> BatchCount{ 0 };
        std::atomic<int32_t> TotalChanges{ 0 };

        static void OnBatch(void* user_data, std::span<const vy::OutsideFileChange> changes)
        {
            auto* self = static_cast<BatchRecorder*>(user_data);
            self->TotalChanges.fetch_add(static_cast<int32_t>(changes.size()), std::memory_order_acq_rel);
            self->BatchCount.fetch_add(1, std::memory_order_acq_rel);
        }
    };

    BatchRecorder recorder;
    ASSERT_TRUE(foundation::io::ReplaceTextFile(lockPath, "lock"));

    vy::FileWatcher watcher{ assetsRoot, &BatchRecorder::OnBatch, &recorder, 120 };
    watcher.Start();

    const std::filesystem::path assetFile = assetsRoot / "sample.vy.json";
    ASSERT_TRUE(foundation::io::ReplaceTextFile(assetFile, R"({"format":1,"id":"00000000-0000-4000-8000-000000000001","type":"persistencetest.Counter","data":{"Count":1}})"));

    // Explicit scan while lock exists must hold off without emitting partial reads.
    watcher.ScanNow();
    std::this_thread::sleep_for(std::chrono::milliseconds(180));
    EXPECT_EQ(recorder.BatchCount.load(std::memory_order_acquire), 0);

    // Simulate first unlock briefly, then a second lock/unlock cycle (git rebase).
    std::error_code ec;
    std::filesystem::remove(lockPath, ec);
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    ASSERT_TRUE(foundation::io::ReplaceTextFile(lockPath, "lock2"));
    std::this_thread::sleep_for(std::chrono::milliseconds(180));
    EXPECT_EQ(recorder.BatchCount.load(std::memory_order_acquire), 0);

    // Final unlock: edit must land once after quiet window expires.
    std::filesystem::remove(lockPath, ec);
    for (int32_t i = 0; i < 40; ++i)
    {
        if (recorder.BatchCount.load(std::memory_order_acquire) >= 1)
        {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }

    EXPECT_EQ(recorder.BatchCount.load(std::memory_order_acquire), 1);
    EXPECT_EQ(recorder.TotalChanges.load(std::memory_order_acquire), 1);

    watcher.Stop();
}
