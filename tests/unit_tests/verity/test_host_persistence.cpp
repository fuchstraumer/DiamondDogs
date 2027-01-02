#include "io/TextFile.hpp"
#include "process/ChildProcess.hpp"
#include "reflect/Describe.hpp"
#include "reflect/SchemaHash.hpp"
#include "verity/BlobStore.hpp"
#include "verity/Committer.hpp"
#include "verity/FileWatcher.hpp"
#include "verity/FileWriter.hpp"
#include "verity/HostLock.hpp"
#include "verity/SessionJournal.hpp"
#include "verity/TypeRegistry.hpp"
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <tuple>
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
        registry.Register<persistencetest::Counter>(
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

TEST(HostPersistenceTest, SessionJournalRoundTripsImagesPreStatesAndRecoversTornTail)
{
    TempDirGuard temp{ "journal" };
    const std::filesystem::path journalDir = temp.Path() / "journal";

    vy::SessionJournal journal;
    ASSERT_TRUE(journal.Open(journalDir, "session_001").Succeeded());
    ASSERT_TRUE(journal.IsOpen());

    const vy::AssetId existingAssetId = vy::GenerateAssetId();
    const vy::AssetId newAssetId = vy::GenerateAssetId();
    const vy::AssetId deletedAssetId = vy::GenerateAssetId();
    const vy::ProposerId user{ .Kind = vy::ProposerKind::User, .Name = "Tester" };

    vy::BlobDigest preHash{};
    preHash.Bytes[0] = 0xAB;
    preHash.Bytes[1] = 0xCD;
    preHash.Bytes[31] = 0xEF;

    std::vector<vy::JournalPreState> preAssets;
    preAssets.push_back(vy::JournalPreState
    {
        .Id = existingAssetId,
        .DiskPath = "counters/a.vy.json",
        .Existed = true,
        .FileHash = preHash,
    });
    preAssets.push_back(vy::JournalPreState
    {
        .Id = newAssetId,
        .DiskPath = "counters/new.vy.json",
        .Existed = false,
        .FileHash = {},
    });

    std::vector<vy::JournalAssetImage> postAssets;
    postAssets.push_back(vy::JournalAssetImage
    {
        .Id = existingAssetId,
        .LogicalPath = "counters/a",
        .DiskPath = "counters/a.vy.json",
        .CanonicalJson = R"({"Count":42})",
    });
    postAssets.push_back(vy::JournalAssetImage
    {
        .Id = newAssetId,
        .LogicalPath = "counters/new",
        .DiskPath = "counters/new.vy.json",
        .CanonicalJson = R"({"Count":1})",
    });

    std::vector<vy::AssetId> deletedAssets;
    deletedAssets.push_back(deletedAssetId);

    ASSERT_TRUE(journal.Append(vy::Revision{ 1 }, user, "Image record", preAssets, postAssets, deletedAssets).Succeeded());
    const std::filesystem::path journalFile = journal.FilePath();
    journal.Close();

    // Append a torn half-line to simulate crash mid-write.
    {
        std::ofstream out(journalFile, std::ios::binary | std::ios::app);
        out << "{\"payload\":{\"desc\":\"torn\",\"postAssets\":[";
    }

    const vy::JournalReplayResult replay = vy::SessionJournal::ReadAll(journalDir);
    ASSERT_TRUE(replay.Succeeded());
    EXPECT_EQ(replay.DiscardedTailLines, 1);
    EXPECT_EQ(replay.CorruptRecordCount, 0);
    ASSERT_EQ(replay.Records.size(), 1u);

    const vy::JournalRecord& rec = replay.Records[0];
    EXPECT_EQ(rec.CommittedRevision, vy::Revision{ 1 });
    EXPECT_EQ(rec.Proposer, user);
    EXPECT_EQ(rec.Description, "Image record");
    EXPECT_TRUE(rec.HasPreState);
    EXPECT_TRUE(rec.HasPostState);
    ASSERT_EQ(rec.PreAssets.size(), 2u);
    EXPECT_EQ(rec.PreAssets[0].Id, existingAssetId);
    EXPECT_EQ(rec.PreAssets[0].DiskPath, "counters/a.vy.json");
    EXPECT_TRUE(rec.PreAssets[0].Existed);
    EXPECT_EQ(rec.PreAssets[0].FileHash, preHash);
    EXPECT_EQ(rec.PreAssets[1].Id, newAssetId);
    EXPECT_EQ(rec.PreAssets[1].DiskPath, "counters/new.vy.json");
    EXPECT_FALSE(rec.PreAssets[1].Existed);
    ASSERT_EQ(rec.PostAssets.size(), 2u);
    EXPECT_EQ(rec.PostAssets[0].Id, existingAssetId);
    EXPECT_EQ(rec.PostAssets[0].LogicalPath, "counters/a");
    EXPECT_EQ(rec.PostAssets[0].DiskPath, "counters/a.vy.json");
    EXPECT_EQ(rec.PostAssets[0].CanonicalJson, R"({"Count":42})");
    EXPECT_EQ(rec.PostAssets[1].Id, newAssetId);
    EXPECT_EQ(rec.PostAssets[1].LogicalPath, "counters/new");
    EXPECT_EQ(rec.PostAssets[1].DiskPath, "counters/new.vy.json");
    EXPECT_EQ(rec.PostAssets[1].CanonicalJson, R"({"Count":1})");
    ASSERT_EQ(rec.DeletedAssets.size(), 1u);
    EXPECT_EQ(rec.DeletedAssets[0], deletedAssetId);
}

TEST(HostPersistenceTest, SessionJournalSkipsCorruptMidFileLineAndRecoversLaterRecords)
{
    TempDirGuard temp{ "journal_corrupt_mid" };
    const std::filesystem::path journalDir = temp.Path() / "journal";

    vy::SessionJournal journal;
    ASSERT_TRUE(journal.Open(journalDir, "session_mid").Succeeded());

    const vy::ProposerId user{ .Kind = vy::ProposerKind::User, .Name = "Tester" };
    for (int32_t i = 1; i <= 6; ++i)
    {
        const vy::AssetId id = vy::GenerateAssetId();
        const std::vector<vy::JournalAssetImage> postAssets{
            vy::JournalAssetImage
            {
                .Id = id,
                .LogicalPath = "counters/c" + std::to_string(i),
                .DiskPath = "counters/c" + std::to_string(i) + ".vy.json",
                .CanonicalJson = R"({"Count":)" + std::to_string(i) + "}",
            },
        };
        ASSERT_TRUE(journal.Append(vy::Revision{ static_cast<uint64_t>(i) },
                                   user,
                                   "Record " + std::to_string(i),
                                   postAssets,
                                   {}).Succeeded());
    }

    const std::filesystem::path journalFile = journal.FilePath();
    journal.Close();

    // Cut line 3 (index 2) in half on disk.
    std::vector<std::string> lines;
    {
        std::ifstream in(journalFile, std::ios::binary);
        std::string line;
        while (std::getline(in, line))
        {
            if (!line.empty() && line.back() == '\r')
            {
                line.pop_back();
            }
            lines.push_back(std::move(line));
        }
    }
    ASSERT_EQ(lines.size(), 6u);
    lines[2].resize(lines[2].size() / 2);

    {
        std::ofstream out(journalFile, std::ios::binary | std::ios::trunc);
        for (const std::string& line : lines)
        {
            out << line << '\n';
        }
    }

    const vy::JournalReplayResult replay = vy::SessionJournal::ReadAll(journalDir);
    EXPECT_EQ(replay.Code, vy::VerityCode::JournalCorrupt);
    EXPECT_EQ(replay.CorruptRecordCount, 1);
    EXPECT_EQ(replay.DiscardedTailLines, 0);
    ASSERT_EQ(replay.Records.size(), 5u);
    EXPECT_EQ(replay.Records[0].CommittedRevision, vy::Revision{ 1 });
    EXPECT_EQ(replay.Records[1].CommittedRevision, vy::Revision{ 2 });
    EXPECT_EQ(replay.Records[2].CommittedRevision, vy::Revision{ 4 });
    EXPECT_EQ(replay.Records[3].CommittedRevision, vy::Revision{ 5 });
    EXPECT_EQ(replay.Records[4].CommittedRevision, vy::Revision{ 6 });
}

TEST(HostPersistenceTest, SessionJournalIsolatesLineAfterFailedAppend)
{
    TempDirGuard temp{ "journal_torn_middle" };
    const std::filesystem::path journalDir = temp.Path() / "journal";

    vy::SessionJournal journal;
    ASSERT_TRUE(journal.Open(journalDir, "session_torn").Succeeded());

    const vy::ProposerId user{ .Kind = vy::ProposerKind::User, .Name = "Tester" };
    const vy::AssetId id1 = vy::GenerateAssetId();
    const vy::AssetId id2 = vy::GenerateAssetId();
    const std::vector<vy::JournalAssetImage> post1{
        vy::JournalAssetImage
        {
            .Id = id1,
            .LogicalPath = "counters/one",
            .DiskPath = "counters/one.vy.json",
            .CanonicalJson = R"({"Count":1})",
        },
    };
    const std::vector<vy::JournalAssetImage> post2{
        vy::JournalAssetImage
        {
            .Id = id2,
            .LogicalPath = "counters/two",
            .DiskPath = "counters/two.vy.json",
            .CanonicalJson = R"({"Count":2})",
        },
    };

    ASSERT_TRUE(journal.Append(vy::Revision{ 1 }, user, "First", post1, {}).Succeeded());
    const std::filesystem::path journalFile = journal.FilePath();
    journal.Close();

    // Simulate a torn partial write without a trailing newline, followed by a newline-isolated valid record.
    {
        std::ofstream out(journalFile, std::ios::binary | std::ios::app);
        out << "{\"payload\":{\"desc\":\"partial\"";
        out << '\n';
    }

    ASSERT_TRUE(journal.Open(journalDir, "session_torn").Succeeded());
    ASSERT_TRUE(journal.Append(vy::Revision{ 2 }, user, "Second", post2, {}).Succeeded());
    journal.Close();

    const vy::JournalReplayResult replay = vy::SessionJournal::ReadAll(journalDir);
    EXPECT_EQ(replay.Code, vy::VerityCode::JournalCorrupt);
    EXPECT_EQ(replay.CorruptRecordCount, 1);
    EXPECT_EQ(replay.DiscardedTailLines, 0);
    ASSERT_EQ(replay.Records.size(), 2u);
    EXPECT_EQ(replay.Records[0].CommittedRevision, vy::Revision{ 1 });
    EXPECT_EQ(replay.Records[1].CommittedRevision, vy::Revision{ 2 });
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

        static void OnBatch(void* user_data,
                            std::span<const vy::OutsideFileChange> changes,
                            std::span<uint64_t> out_accepted_revisions)
        {
            auto* self = static_cast<BatchRecorder*>(user_data);
            self->TotalChanges.fetch_add(static_cast<int32_t>(changes.size()), std::memory_order_acq_rel);
            self->BatchCount.fetch_add(1, std::memory_order_acq_rel);
            for (uint64_t& rev : out_accepted_revisions)
            {
                rev = 1u;
            }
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

TEST(HostPersistenceTest, FileWatcherScanDoesNotDeleteAssetsAfterBrokenJunction)
{
    TempDirGuard temp{ "watcher_broken_link" };
    const std::filesystem::path assetsRoot = temp.Path() / "assets";
    std::filesystem::create_directories(assetsRoot);

    const vy::AssetId knownId = vy::GenerateAssetId();
    const std::string knownText =
        R"({"format":1,"id":")" + knownId.ToUuidString() +
        R"(","type":"persistencetest.Counter","data":{"Count":7}})";
    const std::filesystem::path knownFile = assetsRoot / "z_known.vy.json";
    ASSERT_TRUE(foundation::io::ReplaceTextFile(knownFile, knownText));

    const vy::BlobDigest knownHash = vy::ComputeBlobDigest(std::as_bytes(std::span{ knownText }));

    // Create a broken link that sorts before z_known.vy.json so a naive scan breaks mid-loop.
    const std::filesystem::path brokenLink = assetsRoot / "a_broken_link";
#if defined(_WIN32)
    const std::filesystem::path missingTarget = temp.Path() / "ephemeral_target";
    std::filesystem::create_directories(missingTarget);

    const std::expected<std::filesystem::path, foundation::process::ProcessResult> cmdPath =
        foundation::process::FindOnPath("cmd.exe");
    ASSERT_TRUE(cmdPath.has_value());

    const foundation::process::ChildProcessDescription desc
    {
        .Program = *cmdPath,
        .Arguments = { "/c", "mklink", "/J", brokenLink.string(), missingTarget.string() },
        .Stdin = foundation::process::StdinMode::Empty,
        .Stdout = foundation::process::OutputMode::Capture,
        .Stderr = foundation::process::OutputMode::Capture,
        .SuppressErrorDialogs = true,
    };
    std::expected<foundation::process::ChildProcess, foundation::process::ProcessResult> proc =
        foundation::process::ChildProcess::Start(desc);
    ASSERT_TRUE(proc.has_value());

    const std::expected<foundation::process::ChildExit, foundation::process::ProcessResult> exit =
        proc->Wait();
    ASSERT_TRUE(exit.has_value());
    ASSERT_EQ(exit->ExitCode, 0) << exit->Stdout.Bytes << exit->Stderr.Bytes;

    std::error_code removeTargetEc;
    std::filesystem::remove(missingTarget, removeTargetEc);
    ASSERT_FALSE(removeTargetEc);
#else
    std::error_code linkEc;
    std::filesystem::create_symlink(temp.Path() / "does_not_exist", brokenLink, linkEc);
    ASSERT_FALSE(linkEc);
#endif

    struct ChangeRecorder
    {
        int32_t DeletedCount{ 0 };
        int32_t EditCount{ 0 };

        static void OnBatch(void* user_data,
                            std::span<const vy::OutsideFileChange> changes,
                            std::span<uint64_t> out_accepted_revisions)
        {
            auto* self = static_cast<ChangeRecorder*>(user_data);

            for (size_t i = 0u; i < changes.size(); ++i)
            {
                if (changes[i].Deleted)
                {
                    ++self->DeletedCount;
                }
                else
                {
                    ++self->EditCount;
                }

                out_accepted_revisions[i] = 1u;
            }
        }
    };

    ChangeRecorder recorder{};
    vy::FileWatcher watcher{ assetsRoot, &ChangeRecorder::OnBatch, &recorder, 50 };
    watcher.SeedKnownFile(knownId, "z_known.vy.json", knownHash, vy::Revision{ 1 });

    // Scan with the broken link present must not emit a bogus deletion for z_known.vy.json.
    watcher.ScanNow();
    EXPECT_EQ(recorder.DeletedCount, 0);
    EXPECT_EQ(recorder.EditCount, 0);

    // An actual external edit to z_known.vy.json after the broken link must still be detected.
    const std::string editedText =
        R"({"format":1,"id":")" + knownId.ToUuidString() +
        R"(","type":"persistencetest.Counter","data":{"Count":42}})";
    ASSERT_TRUE(foundation::io::ReplaceTextFile(knownFile, editedText));

    watcher.ScanNow();
    EXPECT_EQ(recorder.DeletedCount, 0);
    EXPECT_EQ(recorder.EditCount, 1);

    // Removing the file must still report a real deletion.
    std::error_code removeFileEc;
    std::filesystem::remove(knownFile, removeFileEc);
    ASSERT_FALSE(removeFileEc);

    watcher.ScanNow();
    EXPECT_EQ(recorder.DeletedCount, 1);
}
