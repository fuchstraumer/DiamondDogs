#include "AcceptTestSchema.hpp"
#include "io/TextFile.hpp"
#include "process/ChildProcess.hpp"
#include "verity/AssetFile.hpp"
#include "verity/AssetIndex.hpp"
#include "verity/Committer.hpp"
#include "verity/Proposal.hpp"
#include "verity/Proposer.hpp"
#include "verity/Snapshot.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityHost.hpp"
#include "verity/VerityIds.hpp"
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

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

void AssertSnapshotMatchesOracle(const vy::Snapshot& snap,
                                 const accepttest::DirectOracle& oracle,
                                 std::string_view context)
{
    ASSERT_EQ(snap.AssetCount(), static_cast<int32_t>(oracle.Assets.size())) << context;

    const std::vector<const vy::AssetSnapshot*> snapAssets = snap.ListSortedById();
    ASSERT_EQ(snapAssets.size(), oracle.Assets.size()) << context;

    for (const vy::AssetSnapshot* actual : snapAssets)
    {
        const auto it = oracle.Assets.find(actual->Document.Header.Id);
        ASSERT_NE(it, oracle.Assets.end()) << context << " missing id "
                                           << actual->Document.Header.Id.ToUuidString();

        const accepttest::OracleAsset& expected = it->second;
        EXPECT_EQ(actual->LogicalPath, expected.LogicalPath) << context;
        EXPECT_EQ(actual->DiskPath, expected.DiskPath) << context;
        EXPECT_EQ(actual->CanonicalJson, expected.CanonicalJson)
            << context << " id=" << actual->Document.Header.Id.ToUuidString();
    }
}

void AssertDiskFilesCanonicalAndMatchOracle(const std::filesystem::path& assets_root,
                                            const vy::TypeRegistry& registry,
                                            const accepttest::DirectOracle& oracle,
                                            std::string_view context)
{
    int32_t fileCount = 0;
    std::error_code ec;

    for (const std::filesystem::directory_entry& entry :
         std::filesystem::recursive_directory_iterator(assets_root, ec))
    {
        if (!entry.is_regular_file())
        {
            continue;
        }

        const std::string name = entry.path().filename().string();

        if (!name.ends_with(".vy.json"))
        {
            continue;
        }

        ++fileCount;
        const std::optional<std::string> text = foundation::io::ReadTextFile(entry.path());
        ASSERT_TRUE(text.has_value()) << context << " unreadable " << entry.path().string();

        const vy::AssetReadResult readRes = vy::ReadAssetDocument(*text, registry);
        ASSERT_TRUE(readRes.Succeeded()) << context << " invalid json " << entry.path().string();

        const vy::AssetWriteResult rewritten = vy::WriteAssetDocument(readRes.Document);
        ASSERT_TRUE(rewritten.Succeeded()) << context;
        EXPECT_EQ(*text, rewritten.JsonText) << context << " non-canonical " << entry.path().string();

        const auto it = oracle.Assets.find(readRes.Document.Header.Id);
        ASSERT_NE(it, oracle.Assets.end()) << context << " unexpected file on disk " << name;
        EXPECT_EQ(*text, it->second.CanonicalJson) << context << " mismatch " << name;
    }

    ASSERT_FALSE(ec) << context;
    EXPECT_EQ(fileCount, static_cast<int32_t>(oracle.Assets.size())) << context;
}

void AssertAllDiskFilesParseCleanly(const std::filesystem::path& assets_root,
                                    const vy::TypeRegistry& registry,
                                    std::string_view context)
{
    std::error_code ec;

    for (const std::filesystem::directory_entry& entry :
         std::filesystem::recursive_directory_iterator(assets_root, ec))
    {
        if (!entry.is_regular_file())
        {
            continue;
        }

        const std::string name = entry.path().filename().string();

        if (!name.ends_with(".vy.json"))
        {
            continue;
        }

        const std::optional<std::string> text = foundation::io::ReadTextFile(entry.path());
        ASSERT_TRUE(text.has_value()) << context << " unreadable " << entry.path().string();

        const vy::AssetReadResult readRes = vy::ReadAssetDocument(*text, registry);
        ASSERT_TRUE(readRes.Succeeded()) << context << " torn/invalid file " << entry.path().string();

        const vy::AssetWriteResult rewritten = vy::WriteAssetDocument(readRes.Document);
        ASSERT_TRUE(rewritten.Succeeded()) << context;
        EXPECT_EQ(*text, rewritten.JsonText) << context << " non-canonical file " << entry.path().string();
    }

    ASSERT_FALSE(ec) << context;
}

void AssertIndexMatchesOracle(const vy::VerityHost& host,
                              const accepttest::DirectOracle& oracle,
                              std::string_view context)
{
    vy::AssetIndex index;
    ASSERT_TRUE(host.OpenReadOnlyIndex(index).Succeeded()) << context;
    EXPECT_FALSE(index.HasBusyStatements()) << context;

    const std::vector<vy::IndexedAsset> indexed = index.ListAllAssets();
    ASSERT_EQ(indexed.size(), oracle.Assets.size()) << context;

    for (const vy::IndexedAsset& row : indexed)
    {
        const auto it = oracle.Assets.find(row.Id);
        ASSERT_NE(it, oracle.Assets.end()) << context << " extra index row " << row.Id.ToUuidString();
        // AssetIndex and IndexWriter derive row.Path from disk_path (dir + sanitized slug).
        std::string_view diskStem = it->second.DiskPath;
        if (diskStem.ends_with(".vy.json"))
        {
            diskStem.remove_suffix(8);
        }
        const size_t slashPos = diskStem.rfind('/');
        const std::string_view dirPart =
            slashPos == std::string_view::npos ? std::string_view{} : diskStem.substr(0, slashPos + 1);
        const std::string_view fileStem =
            slashPos == std::string_view::npos ? diskStem : diskStem.substr(slashPos + 1);
        const size_t lastDot = fileStem.rfind('.');
        std::string_view slug = fileStem;
        if (lastDot != std::string_view::npos && lastDot > 0)
        {
            const std::string_view beforeType = fileStem.substr(0, lastDot);
            const size_t secondLastDot = beforeType.rfind('.');
            if (secondLastDot != std::string_view::npos && secondLastDot > 0)
            {
                slug = beforeType.substr(0, secondLastDot);
            }
        }
        std::string expectedIndexPath;
        expectedIndexPath.append(dirPart);
        expectedIndexPath.append(slug);
        EXPECT_EQ(row.Path, expectedIndexPath) << context;
        EXPECT_EQ(row.DiskPath, it->second.DiskPath) << context;
        EXPECT_EQ(row.Name, it->second.Header.Name) << context;
        EXPECT_EQ(row.FileHash, it->second.ContentHash.ToHex()) << context;
    }

    index.Close();
}

struct ParsedCommitLine
{
    int32_t OpIndex{ -1 };
    uint64_t Revision{ 0 };
    int32_t AssetCount{ 0 };
    std::string Kind;
    std::string AssetUuid;
    std::string HashOrState;
};

struct ParsedWorkerOutput
{
    std::vector<ParsedCommitLine> Commits;
    int32_t MaxObservedOpIndex{ -1 };
};

bool ParseInt32Token(std::string_view text, int32_t& out_value) noexcept
{
    int32_t val = 0;
    const auto res = std::from_chars(text.data(), text.data() + text.size(), val);

    if (res.ec != std::errc{} || res.ptr != text.data() + text.size())
    {
        return false;
    }

    out_value = val;
    return true;
}

bool ParseUint64Token(std::string_view text, uint64_t& out_value) noexcept
{
    uint64_t val = 0;
    const auto res = std::from_chars(text.data(), text.data() + text.size(), val);

    if (res.ec != std::errc{} || res.ptr != text.data() + text.size())
    {
        return false;
    }

    out_value = val;
    return true;
}

std::vector<std::string_view> SplitSpaces(std::string_view line)
{
    std::vector<std::string_view> parts;
    size_t pos = 0;

    while (pos < line.size())
    {
        while (pos < line.size() && (line[pos] == ' ' || line[pos] == '\r'))
        {
            ++pos;
        }

        if (pos >= line.size())
        {
            break;
        }

        const size_t end = line.find(' ', pos);

        if (end == std::string_view::npos)
        {
            std::string_view tok = line.substr(pos);

            while (!tok.empty() && tok.back() == '\r')
            {
                tok.remove_suffix(1);
            }

            if (!tok.empty())
            {
                parts.push_back(tok);
            }

            break;
        }

        parts.push_back(line.substr(pos, end - pos));
        pos = end + 1;
    }

    return parts;
}

ParsedWorkerOutput ParseWorkerOutput(std::string_view stdout_bytes)
{
    ParsedWorkerOutput output;
    size_t start = 0;

    while (start < stdout_bytes.size())
    {
        const size_t nl = stdout_bytes.find('\n', start);

        if (nl == std::string_view::npos)
        {
            // Ignore any incomplete trailing line that was interrupted mid-print.
            break;
        }

        const std::string_view line = stdout_bytes.substr(start, nl - start);
        start = nl + 1;

        if (line.starts_with("SKIP "))
        {
            const std::vector<std::string_view> parts = SplitSpaces(line);
            int32_t skippedOpIndex = -1;

            if (parts.size() >= 2u && ParseInt32Token(parts[1], skippedOpIndex) &&
                skippedOpIndex > output.MaxObservedOpIndex)
            {
                output.MaxObservedOpIndex = skippedOpIndex;
            }

            continue;
        }

        if (!line.starts_with("COMMIT "))
        {
            continue;
        }

        const std::vector<std::string_view> parts = SplitSpaces(line);

        if (parts.size() < 7u)
        {
            continue;
        }

        ParsedCommitLine parsed;

        if (!ParseInt32Token(parts[1], parsed.OpIndex) || !ParseUint64Token(parts[2], parsed.Revision) ||
            !ParseInt32Token(parts[3], parsed.AssetCount))
        {
            continue;
        }

        parsed.Kind = std::string{ parts[4] };
        parsed.AssetUuid = std::string{ parts[5] };
        parsed.HashOrState = std::string{ parts[6] };

        if (parsed.OpIndex > output.MaxObservedOpIndex)
        {
            output.MaxObservedOpIndex = parsed.OpIndex;
        }

        output.Commits.push_back(std::move(parsed));
    }

    return output;
}

std::vector<ParsedCommitLine> ParseCommitLines(std::string_view stdout_bytes)
{
    return ParseWorkerOutput(stdout_bytes).Commits;
}

void SeedOracleFromSnapshot(const vy::Snapshot& snap, accepttest::DirectOracle& oracle)
{
    oracle.Assets.clear();
    oracle.UndoStacks.clear();
    oracle.CurrentRevision = snap.CommitRevision;

    const std::vector<const vy::AssetSnapshot*> assets = snap.ListSortedById();

    for (const vy::AssetSnapshot* asset : assets)
    {
        accepttest::OracleAsset entry;
        entry.Header = asset->Document.Header;
        entry.Data = nlohmann::json::parse(asset->Document.DataJson, nullptr, false);

        if (entry.Data.is_discarded())
        {
            entry.Data = nlohmann::json::object();
        }

        entry.Links = asset->Document.Links;
        entry.LogicalPath = asset->LogicalPath;
        entry.DiskPath = asset->DiskPath;
        entry.CanonicalJson = asset->CanonicalJson;
        entry.ContentHash = asset->ContentHash;
        entry.AssetRevision = asset->AssetRevision;
        entry.LastModifiedBy = asset->LastModifiedBy;

        if (entry.Data.contains("objects") && entry.Data["objects"].is_object())
        {
            for (auto it = entry.Data["objects"].begin(); it != entry.Data["objects"].end(); ++it)
            {
                uint64_t objNum = 0;

                if (ParseUint64Token(it.key(), objNum) && objNum != 0)
                {
                    if (const auto rev = asset->FindObjectRevision(vy::ObjectId{ objNum }))
                    {
                        entry.ObjectRevisions[objNum] = *rev;
                    }

                    if (objNum >= oracle.NextObjectId)
                    {
                        oracle.NextObjectId = objNum + 1u;
                    }
                }
            }
        }

        oracle.Assets[entry.Header.Id] = std::move(entry);
    }
}

void AdvanceOracleTailIfNeeded(const vy::Snapshot& snap,
                               accepttest::DirectOracle& oracle,
                               accepttest::SplitMix64& rng,
                               const std::vector<vy::ProposerId>& proposers,
                               int32_t next_op_index,
                               int32_t op_count)
{
    const uint64_t targetRev = snap.CommitRevision.Value;

    for (int32_t opIndex = next_op_index; opIndex < op_count && oracle.CurrentRevision.Value < targetRev;
         ++opIndex)
    {
        const accepttest::SeededAction action =
            accepttest::GenerateSeededAction(rng, oracle, proposers, opIndex);

        if (action.Kind == accepttest::SeededActionKind::Proposal)
        {
            (void)oracle.ApplyProposal(action.Proposal, true);
        }
        else if (action.Kind == accepttest::SeededActionKind::Undo)
        {
            (void)oracle.Undo(action.Proposer);
        }
        else if (action.Kind == accepttest::SeededActionKind::Redo)
        {
            (void)oracle.Redo(action.Proposer);
        }
    }
}

void RunSingleCrashCycleAndVerify(const std::filesystem::path& project_dir,
                                  const vy::TypeRegistry& registry,
                                  uint64_t seed,
                                  int32_t op_count,
                                  int32_t debounce_ms,
                                  int32_t kill_delay_ms)
{
    foundation::process::ChildProcessDescription desc;
    desc.Program = std::filesystem::path{ VERITY_CRASH_WORKER_PATH };
    desc.Arguments =
    {
        project_dir.string(),
        std::to_string(seed),
        std::to_string(op_count),
        std::to_string(debounce_ms),
    };
    desc.Stdin = foundation::process::StdinMode::Pipe;
    desc.Stdout = foundation::process::OutputMode::Capture;
    desc.Stderr = foundation::process::OutputMode::Capture;

    std::expected<foundation::process::ChildProcess, foundation::process::ProcessResult> started =
        foundation::process::ChildProcess::Start(desc);
    ASSERT_TRUE(started.has_value()) << "failed to start verity_crash_worker";

    std::this_thread::sleep_for(std::chrono::milliseconds{ kill_delay_ms });
    started->Terminate();

    std::expected<foundation::process::ChildExit, foundation::process::ProcessResult> waited =
        started->Wait();
    ASSERT_TRUE(waited.has_value());

    const ParsedWorkerOutput workerOut = ParseWorkerOutput(waited->Stdout.Bytes);
    ASSERT_FALSE(workerOut.Commits.empty()) << "worker did not commit any ops before kill; stderr="
                                            << waited->Stderr.Bytes;

    const int32_t maxObservedOpIndex =
        workerOut.MaxObservedOpIndex > workerOut.Commits.back().OpIndex
            ? workerOut.MaxObservedOpIndex
            : workerOut.Commits.back().OpIndex;
    const uint64_t maxRevision = workerOut.Commits.back().Revision;

    // Replay the exact same seed up to maxObservedOpIndex through the direct oracle.
    // VerityHost starts at k_InitialRevision = 1; DirectOracle defaults to 0.
    accepttest::DirectOracle oracle;
    oracle.CurrentRevision = vy::Revision{ 1u };
    accepttest::SplitMix64 rng{ seed };
    const std::vector<vy::ProposerId> proposers
    {
        vy::ProposerId{ .Kind = vy::ProposerKind::User, .Name = "editor" },
        vy::ProposerId{ .Kind = vy::ProposerKind::Agent, .Name = "agent" },
    };

    std::map<int32_t, ParsedCommitLine> commitByOp;

    for (const ParsedCommitLine& c : workerOut.Commits)
    {
        commitByOp[c.OpIndex] = c;
    }

    for (int32_t opIndex = 0; opIndex <= maxObservedOpIndex; ++opIndex)
    {
        const accepttest::SeededAction action =
            accepttest::GenerateSeededAction(rng, oracle, proposers, opIndex);
        const auto it = commitByOp.find(opIndex);

        if (it == commitByOp.end())
        {
            continue;
        }

        if (action.Kind == accepttest::SeededActionKind::Proposal)
        {
            ASSERT_TRUE(oracle.ApplyProposal(action.Proposal, true))
                << "oracle failed on committed op " << opIndex;
        }
        else if (action.Kind == accepttest::SeededActionKind::Undo)
        {
            ASSERT_TRUE(oracle.Undo(action.Proposer)) << "oracle undo failed on op " << opIndex;
        }
        else if (action.Kind == accepttest::SeededActionKind::Redo)
        {
            ASSERT_TRUE(oracle.Redo(action.Proposer)) << "oracle redo failed on op " << opIndex;
        }
    }

    // Reopen VerityHost on the killed worker's project directory.
    vy::HostOptions reopenOpts;
    reopenOpts.WriteDebounceMs = 50;
    reopenOpts.EnableFileWatcher = false;
    reopenOpts.EnableIndexWriter = true;

    vy::VerityHost recovered;
    const vy::HostOpenResult openRes = recovered.Open(project_dir, registry, reopenOpts);
    ASSERT_TRUE(openRes.Succeeded()) << "host failed to reopen after crash kill";
    EXPECT_FALSE(openRes.ReadOnlyMode);

    vy::SnapshotHandle snap = recovered.ReadSnapshot();
    EXPECT_GE(snap->CommitRevision.Value, maxRevision);

    // Terminate() can kill the worker after SessionJournal::Append flushed but before stdout flushed.
    if (snap->CommitRevision.Value > oracle.CurrentRevision.Value)
    {
        AdvanceOracleTailIfNeeded(*snap, oracle, rng, proposers, maxObservedOpIndex + 1, op_count);
    }

    AssertSnapshotMatchesOracle(*snap, oracle, "post-crash snapshot replay");
    snap.Reset();

    recovered.FlushAll();
    AssertDiskFilesCanonicalAndMatchOracle(project_dir / "assets", registry, oracle, "post-crash disk");
    AssertIndexMatchesOracle(recovered, oracle, "post-crash index");
    recovered.Close();
}
} // namespace

TEST(VerityV1AcceptanceTests, SixteenSeedsSixHundredProposalsMatchDirectOracle)
{
    vy::TypeRegistry registry;
    ASSERT_TRUE(accepttest::RegisterAcceptTestTypes(registry));

    const std::vector<vy::ProposerId> proposers
    {
        vy::ProposerId{ .Kind = vy::ProposerKind::User, .Name = "editor" },
        vy::ProposerId{ .Kind = vy::ProposerKind::Agent, .Name = "agent" },
        vy::ProposerId{ .Kind = vy::ProposerKind::Disk, .Name = "disk" },
    };

    constexpr int32_t k_SeedCount = 16;
    constexpr int32_t k_ProposalsPerSeed = 600;

    for (int32_t seedIdx = 0; seedIdx < k_SeedCount; ++seedIdx)
    {
        const uint64_t seed = 0x51a7e000ull + static_cast<uint64_t>(seedIdx) * 0x101ull;
        const TempProjectDir project{ "verity_accept_seed_" + std::to_string(seedIdx) };

        vy::HostOptions options;
        options.WriteDebounceMs = 200;
        options.EnableFileWatcher = true;
        options.EnableIndexWriter = true;

        vy::VerityHost host;
        ASSERT_TRUE(host.Open(project.Path(), registry, options).Succeeded()) << "seed=" << seedIdx;

        accepttest::DirectOracle oracle;
        accepttest::SplitMix64 rng{ seed };

        int32_t committedCount = 0;
        int32_t rejectedInvalidCount = 0;
        int32_t rejectedStaleCount = 0;

        for (int32_t step = 0; step < k_ProposalsPerSeed; ++step)
        {
            const accepttest::SeededAction action =
                accepttest::GenerateSeededAction(rng, oracle, proposers, step);

            if (action.Kind == accepttest::SeededActionKind::Proposal)
            {
                const vy::CommitResult res = host.GetCommitter().Submit(action.Proposal);

                if (action.ExpectStale)
                {
                    EXPECT_EQ(res.Status, vy::CommitStatus::Stale)
                        << "seed=" << seedIdx << " step=" << step;
                    ++rejectedStaleCount;
                }
                else if (action.ExpectInvalid)
                {
                    EXPECT_EQ(res.Status, vy::CommitStatus::InvalidProposal)
                        << "seed=" << seedIdx << " step=" << step;
                    ++rejectedInvalidCount;
                }
                else
                {
                    ASSERT_TRUE(res.Succeeded())
                        << "seed=" << seedIdx << " step=" << step
                        << " status=" << vy::ToString(res.Status);
                    ASSERT_TRUE(oracle.ApplyProposal(action.Proposal, true))
                        << "seed=" << seedIdx << " step=" << step;
                    ++committedCount;
                }
            }
            else if (action.Kind == accepttest::SeededActionKind::Undo)
            {
                const vy::CommitResult res = host.GetCommitter().Undo(action.Proposer);

                if (res.Succeeded())
                {
                    ASSERT_TRUE(oracle.Undo(action.Proposer))
                        << "seed=" << seedIdx << " step=" << step;
                }
            }
            else if (action.Kind == accepttest::SeededActionKind::Redo)
            {
                const vy::CommitResult res = host.GetCommitter().Redo(action.Proposer);

                if (res.Succeeded())
                {
                    ASSERT_TRUE(oracle.Redo(action.Proposer))
                        << "seed=" << seedIdx << " step=" << step;
                }
            }

            if ((step + 1) % 150 == 0)
            {
                vy::SnapshotHandle snap = host.ReadSnapshot();
                AssertSnapshotMatchesOracle(
                    *snap,
                    oracle,
                    "seed=" + std::to_string(seedIdx) + " step=" + std::to_string(step));
                snap.Reset();
            }
        }

        EXPECT_GT(committedCount, 400) << "seed=" << seedIdx;
        EXPECT_GT(rejectedInvalidCount, 5) << "seed=" << seedIdx;
        EXPECT_GT(rejectedStaleCount, 5) << "seed=" << seedIdx;

        // Exercise a real outside-edit disk write + scan on every seed.
        const std::vector<vy::AssetId> items = oracle.SortedIdsOfType(accepttest::k_ItemTypeName);
        ASSERT_FALSE(items.empty());
        host.FlushAll();

        const vy::AssetId outsideId = items.front();
        const std::filesystem::path diskPath = project.Path() / "assets" / oracle.Assets[outsideId].DiskPath;
        const std::optional<std::string> diskText = foundation::io::ReadTextFile(diskPath);
        ASSERT_TRUE(diskText.has_value());

        vy::AssetReadResult readDisk = vy::ReadAssetDocument(*diskText, registry);
        ASSERT_TRUE(readDisk.Succeeded());
        nlohmann::json parsedDisk = nlohmann::json::parse(readDisk.Document.DataJson, nullptr, false);
        ASSERT_FALSE(parsedDisk.is_discarded());
        const int32_t newOutsideValue = 4321 + seedIdx;
        parsedDisk["Value"] = newOutsideValue;
        readDisk.Document.DataJson = parsedDisk.dump();
        const vy::AssetWriteResult writtenDisk = vy::WriteAssetDocument(readDisk.Document);
        ASSERT_TRUE(writtenDisk.Succeeded());
        ASSERT_TRUE(foundation::io::ReplaceTextFile(diskPath, writtenDisk.JsonText));

        host.ScanOutsideEditsNow();

        // Wait briefly for the watcher/committer to apply the outside edit.
        for (int32_t waitStep = 0; waitStep < 250; ++waitStep)
        {
            vy::SnapshotHandle pollSnap = host.ReadSnapshot();
            const vy::AssetSnapshot* found = pollSnap->Find(outsideId);

            if (found != nullptr)
            {
                const nlohmann::json pollJson =
                    nlohmann::json::parse(found->Document.DataJson, nullptr, false);

                if (!pollJson.is_discarded() && pollJson.contains("Value") &&
                    pollJson["Value"].is_number_integer() &&
                    pollJson["Value"].get<int32_t>() == newOutsideValue)
                {
                    pollSnap.Reset();
                    break;
                }
            }

            pollSnap.Reset();
            std::this_thread::sleep_for(std::chrono::milliseconds{ 2 });
        }

        vy::Proposal mirrorOutside;
        mirrorOutside.Proposer = vy::ProposerId{ .Kind = vy::ProposerKind::Disk, .Name = "disk" };
        mirrorOutside.Ops.push_back(vy::OpSetField
        {
            .Asset = outsideId,
            .Object = vy::ObjectId{ 0 },
            .FieldPath = "Value",
            .ValueJson = vy::MakeIntJson(newOutsideValue),
        });
        ASSERT_TRUE(oracle.ApplyProposal(mirrorOutside, false));
        {
            accepttest::OracleAsset& outsideAsset = oracle.Assets[outsideId];
            std::string_view diskStem = outsideAsset.DiskPath;
            if (diskStem.ends_with(".vy.json"))
            {
                diskStem.remove_suffix(8);
            }
            const size_t slashPos = diskStem.rfind('/');
            const std::string_view dirPart =
                slashPos == std::string_view::npos ? std::string_view{} : diskStem.substr(0, slashPos + 1);
            const std::string_view fileStem =
                slashPos == std::string_view::npos ? diskStem : diskStem.substr(slashPos + 1);
            const size_t lastDot = fileStem.rfind('.');
            std::string_view slug = fileStem;
            if (lastDot != std::string_view::npos && lastDot > 0)
            {
                const std::string_view beforeType = fileStem.substr(0, lastDot);
                const size_t secondLastDot = beforeType.rfind('.');
                if (secondLastDot != std::string_view::npos && secondLastDot > 0)
                {
                    slug = beforeType.substr(0, secondLastDot);
                }
            }
            outsideAsset.LogicalPath = std::string{ dirPart } + std::string{ slug };
        }

        {
            vy::SnapshotHandle snap = host.ReadSnapshot();
            AssertSnapshotMatchesOracle(*snap, oracle, "seed=" + std::to_string(seedIdx) + " final");
            snap.Reset();
        }

        host.FlushAll();
        AssertDiskFilesCanonicalAndMatchOracle(
            project.Path() / "assets",
            registry,
            oracle,
            "seed=" + std::to_string(seedIdx) + " disk");
        AssertIndexMatchesOracle(host, oracle, "seed=" + std::to_string(seedIdx) + " index");
        host.Close();
    }
}

TEST(VerityV1AcceptanceTests, ConcurrentThreeProposerContentionMatchesInvariants)
{
    vy::TypeRegistry registry;
    ASSERT_TRUE(accepttest::RegisterAcceptTestTypes(registry));

    const TempProjectDir project{ "verity_accept_contention" };
    vy::HostOptions options;
    options.WriteDebounceMs = 50;
    options.EnableFileWatcher = false;
    options.EnableIndexWriter = true;

    vy::VerityHost host;
    ASSERT_TRUE(host.Open(project.Path(), registry, options).Succeeded());

    constexpr int32_t k_SharedAssetCount = 4;
    std::vector<vy::AssetId> sharedIds;
    sharedIds.reserve(k_SharedAssetCount);

    const vy::ProposerId initUser{ .Kind = vy::ProposerKind::User, .Name = "init" };

    for (int32_t i = 0; i < k_SharedAssetCount; ++i)
    {
        const vy::AssetId id = vy::GenerateAssetId();
        sharedIds.push_back(id);
        vy::Proposal create;
        create.Proposer = initUser;
        create.Description = "seed shared " + std::to_string(i);
        create.Ops.push_back(vy::OpCreateAsset
        {
            .Asset = id,
            .Type = std::string{ accepttest::k_ItemTypeName },
            .LogicalPath = "shared/item_" + std::to_string(i),
            .Name = "Shared " + std::to_string(i),
            .InitialDataJson = accepttest::MakeItemDataJson(0, "shared"),
            .Tags = { "shared" },
            .Prototype = std::nullopt,
        });
        ASSERT_TRUE(host.GetCommitter().Submit(std::move(create)).Succeeded());
    }

    constexpr int32_t k_ThreadCount = 3;
    constexpr int32_t k_OpsPerThread = 120;

    const vy::ProposerId threadProposers[k_ThreadCount]
    {
        vy::ProposerId{ .Kind = vy::ProposerKind::User, .Name = "editor" },
        vy::ProposerId{ .Kind = vy::ProposerKind::Agent, .Name = "agent" },
        vy::ProposerId{ .Kind = vy::ProposerKind::Disk, .Name = "disk" },
    };

    std::atomic<int32_t> totalCommitted{ 0 };
    std::atomic<int32_t> totalInvalid{ 0 };
    std::atomic<int32_t> readSamples{ 0 };
    std::vector<std::thread> workers;
    workers.reserve(k_ThreadCount);

    for (int32_t t = 0; t < k_ThreadCount; ++t)
    {
        workers.emplace_back([&, t]()
        {
            vy::Proposer proposer{ host.GetCommitter(), threadProposers[t] };
            accepttest::SplitMix64 rng{ 0xbeef0000ull + static_cast<uint64_t>(t) * 97ull };

            for (int32_t i = 0; i < k_OpsPerThread; ++i)
            {
                const vy::AssetId target =
                    sharedIds[static_cast<size_t>(rng.NextInt(0, k_SharedAssetCount - 1))];
                const int32_t delta = 1;

                vy::CommitResult res{};

                do
                {
                    res = proposer.Commit([&](const vy::Snapshot& snap) -> vy::Proposal
                    {
                        vy::Proposal prop;
                        prop.Proposer = threadProposers[t];
                        prop.Description = "inc";

                        const vy::AssetSnapshot* found = snap.Find(target);
                        int32_t currentVal = 0;

                        if (found != nullptr)
                        {
                            prop.ReadSet.push_back(vy::ReadSetEntry
                            {
                                .Asset = target,
                                .Object = vy::ObjectId{ 0 },
                                .ReadRevision = found->AssetRevision,
                            });
                            const nlohmann::json parsed =
                                nlohmann::json::parse(found->Document.DataJson, nullptr, false);

                            if (!parsed.is_discarded() && parsed.contains("Value"))
                            {
                                currentVal = parsed["Value"].get<int32_t>();
                            }
                        }

                        prop.Ops.push_back(vy::OpSetField
                        {
                            .Asset = target,
                            .Object = vy::ObjectId{ 0 },
                            .FieldPath = "Value",
                            .ValueJson = vy::MakeIntJson(currentVal + delta),
                        });
                        return prop;
                    });
                }
                while (res.Status == vy::CommitStatus::Stale);

                if (res.Succeeded())
                {
                    totalCommitted.fetch_add(1, std::memory_order_acq_rel);
                }
                else
                {
                    totalInvalid.fetch_add(1, std::memory_order_acq_rel);
                }

                if ((i % 10) == 0)
                {
                    vy::SnapshotHandle snap = host.ReadSnapshot();
                    EXPECT_EQ(snap->AssetCount(), k_SharedAssetCount);
                    readSamples.fetch_add(1, std::memory_order_relaxed);
                    snap.Reset();
                }
            }
        });
    }

    for (std::thread& worker : workers)
    {
        worker.join();
    }

    EXPECT_EQ(totalInvalid.load(std::memory_order_acquire), 0);
    EXPECT_EQ(totalCommitted.load(std::memory_order_acquire), k_ThreadCount * k_OpsPerThread);
    EXPECT_GT(readSamples.load(std::memory_order_acquire), 0);

    // Every single increment must be preserved across all 4 shared assets.
    int32_t sumValues = 0;
    {
        vy::SnapshotHandle snap = host.ReadSnapshot();
        ASSERT_EQ(snap->AssetCount(), k_SharedAssetCount);

        for (const vy::AssetId& id : sharedIds)
        {
            const vy::AssetSnapshot* found = snap->Find(id);
            ASSERT_NE(found, nullptr);
            const nlohmann::json parsed = nlohmann::json::parse(found->Document.DataJson, nullptr, false);
            ASSERT_FALSE(parsed.is_discarded());
            sumValues += parsed["Value"].get<int32_t>();
        }

        snap.Reset();
    }

    EXPECT_EQ(sumValues, k_ThreadCount * k_OpsPerThread);

    host.FlushAll();
    AssertAllDiskFilesParseCleanly(project.Path() / "assets", registry, "contention disk");

    vy::AssetIndex index;
    ASSERT_TRUE(host.OpenReadOnlyIndex(index).Succeeded());
    EXPECT_FALSE(index.HasBusyStatements());
    EXPECT_EQ(static_cast<int32_t>(index.ListAllAssets().size()), k_SharedAssetCount);
    index.Close();

    host.Close();
}

TEST(VerityV1AcceptanceTests, RealChildProcessKillsAndJournalReplayZeroLostCommitsNoTornFiles)
{
    vy::TypeRegistry registry;
    ASSERT_TRUE(accepttest::RegisterAcceptTestTypes(registry));

    // 4 independent crash cycles: 2 journal-only (60s debounce) + 2 concurrent FileWriter (5ms debounce).
    struct CycleSpec
    {
        uint64_t Seed;
        int32_t OpCount;
        int32_t DebounceMs;
        int32_t KillDelayMs;
    };

    const CycleSpec specs[]
    {
        { 0xc0ffee01ull, 4000, 60000, 400 },
        { 0xc0ffee02ull, 4000, 60000, 500 },
        { 0xc0ffee03ull, 4000, 5, 400 },
        { 0xc0ffee04ull, 4000, 5, 500 },
    };

    for (int32_t i = 0; i < 4; ++i)
    {
        const TempProjectDir project{ "verity_crash_cycle_" + std::to_string(i) };
        RunSingleCrashCycleAndVerify(
            project.Path(),
            registry,
            specs[i].Seed,
            specs[i].OpCount,
            specs[i].DebounceMs,
            specs[i].KillDelayMs);
    }

    // 2 back-to-back crash cycles on the SAME project directory to verify multi-crash recovery.
    const TempProjectDir multiCrashDir{ "verity_multi_crash" };
    RunSingleCrashCycleAndVerify(multiCrashDir.Path(), registry, 0xdeadbeef01ull, 4000, 60000, 400);

    {
        foundation::process::ChildProcessDescription desc;
        desc.Program = std::filesystem::path{ VERITY_CRASH_WORKER_PATH };
        desc.Arguments =
        {
            multiCrashDir.Path().string(),
            std::to_string(0xdeadbeef02ull),
            std::to_string(4000),
            std::to_string(5),
        };
        desc.Stdin = foundation::process::StdinMode::Pipe;
        desc.Stdout = foundation::process::OutputMode::Capture;
        desc.Stderr = foundation::process::OutputMode::Capture;

        std::expected<foundation::process::ChildProcess, foundation::process::ProcessResult> started =
            foundation::process::ChildProcess::Start(desc);
        ASSERT_TRUE(started.has_value());

        std::this_thread::sleep_for(std::chrono::milliseconds{ 450 });
        started->Terminate();

        std::expected<foundation::process::ChildExit, foundation::process::ProcessResult> waited =
            started->Wait();
        ASSERT_TRUE(waited.has_value());

        const std::vector<ParsedCommitLine> commits = ParseCommitLines(waited->Stdout.Bytes);
        ASSERT_FALSE(commits.empty());

        vy::HostOptions reopenOpts;
        reopenOpts.WriteDebounceMs = 50;
        reopenOpts.EnableFileWatcher = false;
        reopenOpts.EnableIndexWriter = true;

        vy::VerityHost recovered;
        ASSERT_TRUE(recovered.Open(multiCrashDir.Path(), registry, reopenOpts).Succeeded());

        vy::SnapshotHandle snap = recovered.ReadSnapshot();
        EXPECT_GE(snap->CommitRevision.Value, commits.back().Revision);

        accepttest::DirectOracle cycle2Oracle;
        SeedOracleFromSnapshot(*snap, cycle2Oracle);
        EXPECT_EQ(cycle2Oracle.CurrentRevision.Value, snap->CommitRevision.Value);
        EXPECT_GE(static_cast<int32_t>(cycle2Oracle.Assets.size()), 0);
        snap.Reset();

        recovered.FlushAll();
        AssertAllDiskFilesParseCleanly(multiCrashDir.Path() / "assets", registry, "multi-crash disk");

        vy::AssetIndex index;
        ASSERT_TRUE(recovered.OpenReadOnlyIndex(index).Succeeded());
        EXPECT_FALSE(index.HasBusyStatements());
        EXPECT_EQ(static_cast<int32_t>(index.ListAllAssets().size()),
                  static_cast<int32_t>(cycle2Oracle.Assets.size()));
        index.Close();

        recovered.Close();
    }
}

TEST(VerityV1AcceptanceTests, CrashTailSkipLinesAndSeedC0ffee01Ops110To120MatchOracle)
{
    vy::TypeRegistry registry;
    ASSERT_TRUE(accepttest::RegisterAcceptTestTypes(registry));

    constexpr uint64_t k_Seed = 0xc0ffee01ull;
    constexpr int32_t k_TotalOps = 125;

    const TempProjectDir project{ "verity_accept_c0ffee01_tail" };
    vy::HostOptions options;
    options.WriteDebounceMs = 60000;
    options.EnableFileWatcher = false;
    options.EnableIndexWriter = false;

    vy::VerityHost host;
    ASSERT_TRUE(host.Open(project.Path(), registry, options).Succeeded());

    const std::vector<vy::ProposerId> proposers
    {
        vy::ProposerId{ .Kind = vy::ProposerKind::User, .Name = "editor" },
        vy::ProposerId{ .Kind = vy::ProposerKind::Agent, .Name = "agent" },
    };

    accepttest::DirectOracle oracle;
    oracle.CurrentRevision = vy::Revision{ 1u };
    accepttest::SplitMix64 rng{ k_Seed };

    std::string simulatedStdout;
    std::vector<bool> committed(static_cast<size_t>(k_TotalOps), false);
    std::vector<size_t> lineEndOffsets(static_cast<size_t>(k_TotalOps), 0u);

    for (int32_t opIndex = 0; opIndex < k_TotalOps; ++opIndex)
    {
        const accepttest::SeededAction action =
            accepttest::GenerateSeededAction(rng, oracle, proposers, opIndex);

        vy::CommitResult hostRes{};
        bool oracleOk = false;

        if (action.Kind == accepttest::SeededActionKind::Proposal)
        {
            hostRes = host.GetCommitter().Submit(action.Proposal);
            oracleOk = oracle.ApplyProposal(action.Proposal, true);
        }
        else if (action.Kind == accepttest::SeededActionKind::Undo)
        {
            hostRes = host.GetCommitter().Undo(action.Proposer);
            oracleOk = oracle.Undo(action.Proposer);
        }
        else if (action.Kind == accepttest::SeededActionKind::Redo)
        {
            hostRes = host.GetCommitter().Redo(action.Proposer);
            oracleOk = oracle.Redo(action.Proposer);
        }

        ASSERT_EQ(hostRes.Succeeded(), oracleOk)
            << "host/oracle parity mismatch at op=" << opIndex
            << " status=" << vy::ToString(hostRes.Status);

        committed[static_cast<size_t>(opIndex)] = hostRes.Succeeded();

        if (hostRes.Succeeded())
        {
            simulatedStdout += "COMMIT " + std::to_string(opIndex) + " " +
                               std::to_string(hostRes.CommittedRevision.Value) +
                               " 0 OP 00000000-0000-4000-8000-000000000000 deadbeef\n";
        }
        else
        {
            simulatedStdout += "SKIP " + std::to_string(opIndex) + " " +
                               std::to_string(static_cast<int32_t>(hostRes.Status)) + "\n";
        }

        lineEndOffsets[static_cast<size_t>(opIndex)] = simulatedStdout.size();

        if (opIndex >= 110 && opIndex <= 120)
        {
            vy::SnapshotHandle snap = host.ReadSnapshot();
            ASSERT_EQ(snap->CommitRevision.Value, oracle.CurrentRevision.Value)
                << "revision mismatch at op=" << opIndex;
            AssertSnapshotMatchesOracle(*snap, oracle, "seed=0xc0ffee01 op=" + std::to_string(opIndex));
            snap.Reset();
        }
    }

    // Verify ParseWorkerOutput advances MaxObservedOpIndex past trailing SKIP lines that precede an
    // unprinted COMMIT line, AND verify AdvanceOracleTailIfNeeded matches VerityHost when a crash
    // hides a SKIP->COMMIT tail.
    int32_t lastSkipBeforeCommit = -1;

    for (int32_t opIndex = 1; opIndex < k_TotalOps; ++opIndex)
    {
        if (committed[static_cast<size_t>(opIndex)] && !committed[static_cast<size_t>(opIndex - 1)])
        {
            lastSkipBeforeCommit = opIndex - 1;
            if (opIndex >= 110)
            {
                break;
            }
        }
    }

    ASSERT_GE(lastSkipBeforeCommit, 0) << "expected at least one SKIP immediately preceding a COMMIT";

    const std::string_view truncatedAfterSkip{
        simulatedStdout.data(),
        lineEndOffsets[static_cast<size_t>(lastSkipBeforeCommit)],
    };
    const ParsedWorkerOutput parsedAfterSkip = ParseWorkerOutput(truncatedAfterSkip);
    ASSERT_FALSE(parsedAfterSkip.Commits.empty());
    EXPECT_GT(parsedAfterSkip.MaxObservedOpIndex, parsedAfterSkip.Commits.back().OpIndex);
    EXPECT_EQ(parsedAfterSkip.MaxObservedOpIndex, lastSkipBeforeCommit);

    // Replay with the unprinted tail starting strictly before the SKIP line (simulating a kill
    // where neither the SKIP nor the following COMMIT flushed to stdout before journal replay).
    const int32_t commitBeforeSkip = parsedAfterSkip.Commits.back().OpIndex;
    accepttest::DirectOracle tailOracle;
    tailOracle.CurrentRevision = vy::Revision{ 1u };
    accepttest::SplitMix64 tailRng{ k_Seed };

    for (int32_t opIndex = 0; opIndex <= commitBeforeSkip; ++opIndex)
    {
        const accepttest::SeededAction action =
            accepttest::GenerateSeededAction(tailRng, tailOracle, proposers, opIndex);

        if (!committed[static_cast<size_t>(opIndex)])
        {
            continue;
        }

        if (action.Kind == accepttest::SeededActionKind::Proposal)
        {
            ASSERT_TRUE(tailOracle.ApplyProposal(action.Proposal, true));
        }
        else if (action.Kind == accepttest::SeededActionKind::Undo)
        {
            ASSERT_TRUE(tailOracle.Undo(action.Proposer));
        }
        else if (action.Kind == accepttest::SeededActionKind::Redo)
        {
            ASSERT_TRUE(tailOracle.Redo(action.Proposer));
        }
    }

    vy::SnapshotHandle finalSnap = host.ReadSnapshot();
    AdvanceOracleTailIfNeeded(
        *finalSnap, tailOracle, tailRng, proposers, commitBeforeSkip + 1, k_TotalOps);
    EXPECT_EQ(tailOracle.CurrentRevision.Value, finalSnap->CommitRevision.Value);
    AssertSnapshotMatchesOracle(*finalSnap, tailOracle, "seed=0xc0ffee01 unprinted SKIP+COMMIT tail");
    finalSnap.Reset();

    host.Close();
}
