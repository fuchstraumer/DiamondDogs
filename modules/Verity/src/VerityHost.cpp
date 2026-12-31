#include "verity/VerityHost.hpp"
#include "containers/DenseHashMap.hpp"
#include "io/TextFile.hpp"
#include "verity/AssetFile.hpp"
#include "verity/Proposal.hpp"
#include <algorithm>
#include <cassert>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <variant>
#include <vector>
#include <nlohmann/json.hpp>

namespace vy
{
namespace
{
    using Json = nlohmann::ordered_json;

    [[nodiscard]] bool EndsWithVyJson(std::string_view path) noexcept
    {
        constexpr std::string_view k_Suffix = ".vy.json";
        return path.size() > k_Suffix.size() && path.ends_with(k_Suffix);
    }

    [[nodiscard]] bool IsHexString(std::string_view text) noexcept
    {
        for (const char ch : text)
        {
            const bool isDigit = ch >= '0' && ch <= '9';
            const bool isLower = ch >= 'a' && ch <= 'f';
            const bool isUpper = ch >= 'A' && ch <= 'F';

            if (!isDigit && !isLower && !isUpper)
            {
                return false;
            }
        }

        return !text.empty();
    }

    [[nodiscard]] std::string NormalizeSlashes(const std::filesystem::path& path)
    {
        return path.generic_string();
    }

    [[nodiscard]] std::string ComputeLogicalPath(std::string_view relative_path)
    {
        std::string_view withoutExt = relative_path;

        if (EndsWithVyJson(withoutExt))
        {
            withoutExt.remove_suffix(8);
        }

        const size_t slashPos = withoutExt.rfind('/');
        const std::string_view dirPart = slashPos == std::string_view::npos ? std::string_view{}
                                                                            : withoutExt.substr(0, slashPos + 1);
        const std::string_view fileStem = slashPos == std::string_view::npos
                                              ? withoutExt
                                              : withoutExt.substr(slashPos + 1);

        std::string_view slug = fileStem;
        const size_t lastDot = fileStem.rfind('.');

        if (lastDot != std::string_view::npos && lastDot > 0)
        {
            const std::string_view beforeShortType = fileStem.substr(0, lastDot);
            const size_t secondLastDot = beforeShortType.rfind('.');

            if (secondLastDot != std::string_view::npos && secondLastDot > 0)
            {
                const std::string_view shortIdPart = beforeShortType.substr(secondLastDot + 1);

                if (shortIdPart.size() == 6 && IsHexString(shortIdPart))
                {
                    slug = beforeShortType.substr(0, secondLastDot);
                }
            }
        }

        std::string logicalPath;
        logicalPath.reserve(dirPart.size() + slug.size());
        logicalPath.append(dirPart);
        logicalPath.append(slug);
        return logicalPath;
    }

    [[nodiscard]] std::vector<std::filesystem::path> CollectAssetFiles(const std::filesystem::path& assets_root)
    {
        std::vector<std::filesystem::path> files;
        std::error_code rootEc;

        if (!std::filesystem::is_directory(assets_root, rootEc) || rootEc)
        {
            return files;
        }

        const std::filesystem::recursive_directory_iterator endIter;
        std::error_code iterEc;

        for (std::filesystem::recursive_directory_iterator iter{ assets_root, iterEc };
             !iterEc && iter != endIter;
             iter.increment(iterEc))
        {
            std::error_code entryEc;

            if (!iter->is_regular_file(entryEc) || entryEc)
            {
                continue;
            }

            const std::string fileName = iter->path().filename().string();

            if (EndsWithVyJson(fileName))
            {
                files.push_back(iter->path());
            }
        }

        std::ranges::sort(files,
                          [](const std::filesystem::path& left, const std::filesystem::path& right)
                          {
                              return NormalizeSlashes(left) < NormalizeSlashes(right);
                          });

        return files;
    }

    [[nodiscard]] bool TryParseObjectKey(std::string_view key, uint64_t& out_object_num) noexcept
    {
        if (key.empty())
        {
            return false;
        }

        uint64_t value = 0u;
        const char* begin = key.data();
        const char* end = begin + key.size();
        const std::from_chars_result result = std::from_chars(begin, end, value);

        if (result.ec != std::errc{} || result.ptr != end || value == 0u)
        {
            return false;
        }

        out_object_num = value;
        return true;
    }

    void SeedObjectRevisions(AssetSnapshot& asset, Revision revision, const ProposerId& proposer)
    {
        if (asset.Document.DataJson.empty())
        {
            return;
        }

        Json parsed = Json::parse(asset.Document.DataJson, nullptr, false);

        if (parsed.is_discarded() || !parsed.is_object())
        {
            return;
        }

        const auto objectsIt = parsed.find("objects");

        if (objectsIt == parsed.end() || !objectsIt->is_object())
        {
            return;
        }

        for (auto it = objectsIt->begin(); it != objectsIt->end(); ++it)
        {
            uint64_t objectNum = 0u;

            if (TryParseObjectKey(it.key(), objectNum))
            {
                asset.ObjectRevisions[ObjectId{ objectNum }] = ObjectRevisionInfo{ revision, proposer };
            }
        }
    }

    [[nodiscard]] std::filesystem::path ResolveDiskFilePath(const std::filesystem::path& assets_root,
                                                            std::string_view disk_path)
    {
        const std::filesystem::path candidate{ disk_path };

        if (candidate.is_absolute())
        {
            return candidate;
        }

        return assets_root / candidate;
    }

    [[nodiscard]] std::string MakeRelativeToAssets(const std::filesystem::path& assets_root,
                                                   const std::filesystem::path& full_path)
    {
        std::error_code ec;
        const std::filesystem::path rel = std::filesystem::relative(full_path, assets_root, ec);

        if (ec)
        {
            return NormalizeSlashes(full_path.filename());
        }

        return NormalizeSlashes(rel);
    }

    [[nodiscard]] VerityDiagnostic MakeDiagnostic(DiagnosticSeverity severity,
                                                  VerityCode code,
                                                  std::string path,
                                                  std::string message)
    {
        return VerityDiagnostic
        {
            .Severity = severity,
            .Code = code,
            .Path = std::move(path),
            .Message = std::move(message),
        };
    }

    void PushFileWriteWithRetry(FileWriter& writer, const FileWriteRequest& request)
    {
        for (int32_t attempt = 0; attempt < 64; ++attempt)
        {
            if (writer.Enqueue(request))
            {
                return;
            }

            std::this_thread::yield();
        }

        // Fall back to spinning briefly rather than silently dropping a committed write.
        while (!writer.Enqueue(request))
        {
            std::this_thread::yield();
        }
    }

    void PushIndexWriteWithRetry(IndexWriter& writer, const IndexWriteRequest& request)
    {
        for (int32_t attempt = 0; attempt < 64; ++attempt)
        {
            if (writer.Enqueue(request))
            {
                return;
            }

            std::this_thread::yield();
        }

        while (!writer.Enqueue(request))
        {
            std::this_thread::yield();
        }
    }

    [[nodiscard]] bool QuarantineJournalFiles(const std::filesystem::path& journal_dir,
                                              std::string& out_error)
    {
        std::error_code ec;
        if (!std::filesystem::exists(journal_dir, ec) || !std::filesystem::is_directory(journal_dir, ec))
        {
            return true;
        }

        const std::filesystem::path quarantineDir = journal_dir / "quarantine";
        std::filesystem::create_directories(quarantineDir, ec);
        if (ec)
        {
            out_error = "Failed to create journal quarantine directory: " + ec.message();
            return false;
        }

        for (const std::filesystem::directory_entry& entry :
             std::filesystem::directory_iterator(journal_dir, ec))
        {
            if (ec)
            {
                out_error = "Failed to enumerate journal directory: " + ec.message();
                return false;
            }

            std::error_code entryEc;
            if (!entry.is_regular_file(entryEc) || entryEc || entry.path().extension() != ".vyj")
            {
                continue;
            }

            const std::filesystem::path fileName = entry.path().filename();
            std::filesystem::path dest = quarantineDir / fileName;
            int32_t suffix = 1;

            while (std::filesystem::exists(dest, entryEc))
            {
                const std::string stem = entry.path().stem().string();
                dest = quarantineDir / (stem + "_" + std::to_string(suffix) + ".vyj");
                ++suffix;
            }

            std::error_code renameEc;
            std::filesystem::rename(entry.path(), dest, renameEc);
            if (renameEc)
            {
                std::error_code copyEc;
                std::filesystem::copy_file(entry.path(),
                                           dest,
                                           std::filesystem::copy_options::overwrite_existing,
                                           copyEc);
                if (copyEc)
                {
                    out_error = "Failed to move journal file to quarantine: " + copyEc.message();
                    return false;
                }

                std::error_code removeEc;
                std::filesystem::remove(entry.path(), removeEc);
            }
        }

        return true;
    }
} // namespace

VerityHost::~VerityHost()
{
    Close();
}

HostOpenResult VerityHost::Open(const std::filesystem::path& project_root,
                                const TypeRegistry& _registry,
                                const HostOptions& options)
{
    Close();

    HostOpenResult result;
    projectRoot = project_root;
    assetsRoot = project_root / "assets";
    blobsRoot = project_root / "blobs";
    vyDir = project_root / ".vy";
    journalDir = vyDir / "journal";
    indexPath = vyDir / "index.sqlite";
    registry = &_registry;
    journalWriteFailed.store(false, std::memory_order_release);
    lastHasPendingFileWrites.store(false, std::memory_order_release);

    const HostLockResult lockResult = hostLock.Acquire(project_root);

    if (!lockResult.Succeeded())
    {
        if (lockResult.Code == VerityCode::HostAlreadyLocked && options.AllowReadOnlyFallback)
        {
            readOnlyMode = true;
        }
        else
        {
            result.Code = lockResult.Code;
            result.Diagnostics.push_back(MakeDiagnostic(
                DiagnosticSeverity::Error,
                lockResult.Code,
                project_root.generic_string(),
                lockResult.Message));
            return result;
        }
    }
    else
    {
        readOnlyMode = false;
    }

    blobStore = std::make_unique<BlobStore>(blobsRoot);

    const ProposerId systemProposer{ .Kind = ProposerKind::System, .Name = "host" };
    constexpr Revision k_InitialRevision{ 1u };

    // Keep loaded AssetSnapshot instances alive until transferred into the Snapshot/Committer.
    std::vector<std::unique_ptr<AssetSnapshot>> loadedOwned;
    foundation::DenseHashMap<AssetId, std::string, AssetIdHasher> initialDiskPaths;
    foundation::DenseHashMap<AssetId, BlobDigest, AssetIdHasher> initialDiskHashes;

    std::unique_ptr<Snapshot> workingSnapshot = std::make_unique<Snapshot>();
    workingSnapshot->CommitRevision = k_InitialRevision;

    const std::vector<std::filesystem::path> assetFiles = CollectAssetFiles(assetsRoot);

    for (const std::filesystem::path& filePath : assetFiles)
    {
        const std::string relPath = MakeRelativeToAssets(assetsRoot, filePath);
        const std::optional<std::string> text = foundation::io::ReadTextFile(filePath);

        if (!text.has_value())
        {
            result.Diagnostics.push_back(MakeDiagnostic(
                DiagnosticSeverity::Warning,
                VerityCode::IoError,
                relPath,
                "Failed to read asset file during host open."));
            continue;
        }

        const std::span<const std::byte> rawBytes = std::as_bytes(std::span<const char>{ *text });
        const BlobDigest rawFileHash = ComputeBlobDigest(rawBytes);

        AssetReadResult read = ReadAssetDocument(*text, _registry);

        if (!read.Succeeded())
        {
            for (VerityDiagnostic& diag : read.Diagnostics)
            {
                result.Diagnostics.push_back(std::move(diag));
            }

            continue;
        }

        for (VerityDiagnostic& diag : read.Diagnostics)
        {
            result.Diagnostics.push_back(std::move(diag));
        }

        const AssetId id = read.Document.Header.Id;

        if (workingSnapshot->Assets.contains(id))
        {
            const auto existingPathIt = initialDiskPaths.find(id);
            const std::string existingPath = existingPathIt != initialDiskPaths.end()
                ? existingPathIt->second
                : std::string{};
            result.Diagnostics.push_back(MakeDiagnostic(
                DiagnosticSeverity::Error,
                VerityCode::DuplicateAssetId,
                relPath,
                "Duplicate asset id " + id.ToUuidString() + "; keeping first loaded path '" + existingPath + "'."));
            continue;
        }

        auto snapshotAsset = std::make_unique<AssetSnapshot>();
        snapshotAsset->Document = std::move(read.Document);
        snapshotAsset->LogicalPath = ComputeLogicalPath(relPath);
        snapshotAsset->DiskPath = relPath;

        const AssetWriteResult canonicalResult = WriteAssetDocument(snapshotAsset->Document);

        if (canonicalResult.Succeeded())
        {
            snapshotAsset->CanonicalJson = canonicalResult.JsonText;
            snapshotAsset->ContentHash = HashCanonicalJson(snapshotAsset->CanonicalJson);
        }
        else
        {
            snapshotAsset->CanonicalJson = *text;
            snapshotAsset->ContentHash = rawFileHash;
        }

        snapshotAsset->Refs = std::move(read.Refs);
        snapshotAsset->Blobs = std::move(read.Blobs);
        snapshotAsset->AssetRevision = k_InitialRevision;
        snapshotAsset->LastModifiedBy = systemProposer;
        snapshotAsset->LastWrittenHash = snapshotAsset->ContentHash;
        snapshotAsset->LastWrittenRevision = k_InitialRevision;
        SeedObjectRevisions(*snapshotAsset, k_InitialRevision, systemProposer);

        initialDiskPaths[id] = relPath;
        initialDiskHashes[id] = rawFileHash;
        workingSnapshot->Assets[id] = snapshotAsset.get();
        loadedOwned.push_back(std::move(snapshotAsset));
        ++result.LoadedAssets;
    }

    Revision currentRevision = k_InitialRevision;
    foundation::DenseHashMap<const AssetSnapshot*, uint8_t> knownPointers;
    knownPointers.reserve(loadedOwned.size());

    for (const std::unique_ptr<AssetSnapshot>& owned : loadedOwned)
    {
        knownPointers[owned.get()] = 1u;
    }

    std::vector<std::unique_ptr<const AssetSnapshot>> replayOwned;
    std::vector<AssetId> modifiedByReplay;
    std::vector<AssetId> deletedByReplay;
    std::vector<AssetId> failedReplayWrites;
    std::vector<AssetId> failedReplayDeletes;

    if (!readOnlyMode)
    {
        const JournalReplayResult replay = SessionJournal::ReadAll(journalDir);

        for (const VerityDiagnostic& diag : replay.Diagnostics)
        {
            result.Diagnostics.push_back(diag);
        }

        const bool hasCorruptOrUnknown = (replay.Code != VerityCode::Success) || (replay.CorruptRecordCount > 0);
        bool anyReplayIssue = hasCorruptOrUnknown;
        bool hasCorruptIssue = hasCorruptOrUnknown;

        if (!replay.Records.empty() && replay.Code != VerityCode::IoError)
        {
            foundation::DenseHashMap<AssetId, PreCommitAssetState, AssetIdHasher> diskState;
            diskState.reserve(loadedOwned.size());

            for (const std::unique_ptr<AssetSnapshot>& owned : loadedOwned)
            {
                const AssetId id = owned->Document.Header.Id;
                diskState.insert_or_assign(id, PreCommitAssetState
                {
                    .DiskPath = owned->DiskPath,
                    .FileHash = owned->ContentHash,
                    .Existed = true,
                });
            }

            // FileWriter writes debounced latest state asynchronously, so an on-disk asset may match
            // its pre-state (un-flushed), its final post-state (flushed), or any intermediate post-state
            // committed in this journal segment. Any other on-disk state indicates an external branch switch.
            foundation::DenseHashMap<AssetId, std::vector<PreCommitAssetState>, AssetIdHasher> validStates;
            bool hasPreStateRecords = false;

            auto addValidState = [&validStates](const AssetId& id, const PreCommitAssetState& state)
            {
                std::vector<PreCommitAssetState>& states = validStates[id];
                for (const PreCommitAssetState& existing : states)
                {
                    if (existing.Existed == state.Existed &&
                        existing.FileHash == state.FileHash &&
                        (!state.Existed || existing.DiskPath == state.DiskPath))
                    {
                        return;
                    }
                }
                states.push_back(state);
            };

            auto statesEqual = [](const PreCommitAssetState& a, const PreCommitAssetState& b) noexcept -> bool
            {
                if (a.Existed != b.Existed)
                {
                    return false;
                }
                if (!a.Existed)
                {
                    return true;
                }
                return a.FileHash == b.FileHash && a.DiskPath == b.DiskPath;
            };

            for (const JournalRecord& record : replay.Records)
            {
                if (!record.HasPreState)
                {
                    continue;
                }

                hasPreStateRecords = true;

                for (const JournalPreState& pre : record.PreAssets)
                {
                    addValidState(pre.Id, PreCommitAssetState
                    {
                        .DiskPath = pre.DiskPath,
                        .FileHash = pre.FileHash,
                        .Existed = pre.Existed,
                    });
                }

                for (const JournalAssetImage& post : record.PostAssets)
                {
                    const PreCommitAssetState postState
                    {
                        .DiskPath = post.DiskPath,
                        .FileHash = HashCanonicalJson(post.CanonicalJson),
                        .Existed = true,
                    };
                    addValidState(post.Id, postState);
                }

                for (const AssetId& delId : record.DeletedAssets)
                {
                    const PreCommitAssetState absentState
                    {
                        .DiskPath = {},
                        .FileHash = {},
                        .Existed = false,
                    };
                    addValidState(delId, absentState);
                }
            }

            bool journalMismatch = false;
            std::string mismatchMessage;

            if (hasPreStateRecords)
            {
                for (const auto& [id, allowed] : validStates)
                {
                    const auto diskIt = diskState.find(id);
                    const PreCommitAssetState actual = diskIt != diskState.end()
                        ? diskIt->second
                        : PreCommitAssetState{ .DiskPath = {}, .FileHash = {}, .Existed = false };

                    bool matched = false;
                    for (const PreCommitAssetState& candidate : allowed)
                    {
                        if (statesEqual(actual, candidate))
                        {
                            matched = true;
                            break;
                        }
                    }

                    if (!matched)
                    {
                        journalMismatch = true;
                        mismatchMessage = actual.Existed
                            ? "Journal pre-image/post-image mismatch for asset " + id.ToUuidString() +
                                  " (possible branch switch)."
                            : "Journal expected asset " + id.ToUuidString() +
                                  " on disk, but it is absent (possible branch switch).";
                        break;
                    }
                }
            }

            if (journalMismatch)
            {
                std::string quarantineError;
                if (!QuarantineJournalFiles(journalDir, quarantineError))
                {
                    result.Diagnostics.push_back(MakeDiagnostic(
                        DiagnosticSeverity::Warning,
                        VerityCode::IoError,
                        journalDir.generic_string(),
                        quarantineError));
                }

                result.JournalQuarantined = true;
                result.ReplayedJournalEntries = 0;
                result.Diagnostics.push_back(MakeDiagnostic(
                    DiagnosticSeverity::Warning,
                    VerityCode::JournalCorrupt,
                    (journalDir / "quarantine").generic_string(),
                    "Pre-crash journal did not match on-disk files and was quarantined: " +
                        mismatchMessage));
            }
            else
            {
                foundation::DenseHashMap<AssetId, uint8_t, AssetIdHasher> modifiedSet;
                foundation::DenseHashMap<AssetId, uint8_t, AssetIdHasher> deletedSet;

                for (const JournalRecord& record : replay.Records)
                {
                    if (!record.HasPostState)
                    {
                        anyReplayIssue = true;
                        hasCorruptIssue = true;
                        continue;
                    }

                    const Revision nextRev{ std::max(currentRevision.Value + 1u, record.CommittedRevision.Value) };

                    for (const JournalAssetImage& img : record.PostAssets)
                    {
                        AssetReadResult read = ReadAssetDocument(img.CanonicalJson, _registry);

                        if (!read.Succeeded())
                        {
                            anyReplayIssue = true;
                            hasCorruptIssue = true;
                            for (VerityDiagnostic& diag : read.Diagnostics)
                            {
                                result.Diagnostics.push_back(std::move(diag));
                            }

                            continue;
                        }

                        for (VerityDiagnostic& diag : read.Diagnostics)
                        {
                            result.Diagnostics.push_back(std::move(diag));
                        }

                        auto nextAsset = std::make_unique<AssetSnapshot>();
                        nextAsset->Document = std::move(read.Document);
                        nextAsset->LogicalPath = img.LogicalPath;
                        nextAsset->DiskPath = img.DiskPath;
                        nextAsset->CanonicalJson = img.CanonicalJson;
                        nextAsset->ContentHash = HashCanonicalJson(img.CanonicalJson);
                        nextAsset->Refs = std::move(read.Refs);
                        nextAsset->Blobs = std::move(read.Blobs);
                        nextAsset->AssetRevision = nextRev;
                        nextAsset->LastModifiedBy = record.Proposer;
                        nextAsset->LastWrittenHash = {};
                        nextAsset->LastWrittenRevision = Revision{ 0 };
                        SeedObjectRevisions(*nextAsset, nextRev, record.Proposer);

                        const AssetSnapshot* nextAssetPtr = nextAsset.get();
                        knownPointers[nextAssetPtr] = 1u;
                        replayOwned.push_back(std::move(nextAsset));
                        workingSnapshot->Assets[img.Id] = nextAssetPtr;
                        modifiedSet[img.Id] = 1u;
                        deletedSet.erase(img.Id);
                    }

                    for (const AssetId& delId : record.DeletedAssets)
                    {
                        workingSnapshot->Assets.erase(delId);
                        deletedSet[delId] = 1u;
                        modifiedSet.erase(delId);
                    }

                    workingSnapshot->CommitRevision = nextRev;
                    currentRevision = nextRev;
                    ++result.ReplayedJournalEntries;
                }

                for (const auto& [id, _] : modifiedSet)
                {
                    modifiedByReplay.push_back(id);
                }

                for (const auto& [id, _] : deletedSet)
                {
                    deletedByReplay.push_back(id);
                }

                // Materialize replayed state to disk atomically and update LastWrittenHash/Revision.
                for (const AssetId& id : modifiedByReplay)
                {
                    const AssetSnapshot* asset = workingSnapshot->Find(id);

                    if (asset == nullptr)
                    {
                        continue;
                    }

                    const AssetWriteResult writeResult = WriteAssetDocument(asset->Document);

                    if (!writeResult.Succeeded())
                    {
                        anyReplayIssue = true;
                        result.Diagnostics.push_back(MakeDiagnostic(
                            DiagnosticSeverity::Warning,
                            VerityCode::IoError,
                            asset->DiskPath,
                            "Failed to write replayed asset during host open; queued for retry."));
                        failedReplayWrites.push_back(id);
                        continue;
                    }

                    const std::filesystem::path targetPath = ResolveDiskFilePath(assetsRoot, asset->DiskPath);

                    if (targetPath.has_parent_path())
                    {
                        std::error_code mkdirEc;
                        std::filesystem::create_directories(targetPath.parent_path(), mkdirEc);
                    }

                    if (foundation::io::ReplaceTextFile(targetPath, writeResult.JsonText))
                    {
                        const std::span<const std::byte> bytes =
                            std::as_bytes(std::span<const char>{ writeResult.JsonText });
                        const BlobDigest writtenHash = ComputeBlobDigest(bytes);
                        const std::string relPath = MakeRelativeToAssets(assetsRoot, targetPath);

                        const auto oldPathIt = initialDiskPaths.find(id);
                        if (oldPathIt != initialDiskPaths.end() && oldPathIt->second != relPath)
                        {
                            const std::filesystem::path oldPath = ResolveDiskFilePath(assetsRoot, oldPathIt->second);
                            std::error_code rmEc;
                            std::filesystem::remove(oldPath, rmEc);
                        }

                        initialDiskPaths[id] = relPath;
                        initialDiskHashes[id] = writtenHash;

                        auto* mutableAsset = const_cast<AssetSnapshot*>(asset);
                        mutableAsset->CanonicalJson = writeResult.JsonText;
                        mutableAsset->ContentHash = HashCanonicalJson(mutableAsset->CanonicalJson);
                        mutableAsset->LastWrittenHash = mutableAsset->ContentHash;
                        mutableAsset->LastWrittenRevision = currentRevision;
                    }
                    else
                    {
                        anyReplayIssue = true;
                        result.Diagnostics.push_back(MakeDiagnostic(
                            DiagnosticSeverity::Warning,
                            VerityCode::IoError,
                            asset->DiskPath,
                            "Failed to write replayed asset during host open; queued for retry."));
                        failedReplayWrites.push_back(id);
                    }
                }

                for (const AssetId& id : deletedByReplay)
                {
                    const auto pathIt = initialDiskPaths.find(id);

                    if (pathIt != initialDiskPaths.end())
                    {
                        const std::filesystem::path targetPath = ResolveDiskFilePath(assetsRoot, pathIt->second);
                        std::error_code existsEc;
                        if (std::filesystem::exists(targetPath, existsEc))
                        {
                            std::error_code rmEc;
                            std::filesystem::remove(targetPath, rmEc);
                            if (rmEc)
                            {
                                anyReplayIssue = true;
                                result.Diagnostics.push_back(MakeDiagnostic(
                                    DiagnosticSeverity::Warning,
                                    VerityCode::IoError,
                                    pathIt->second,
                                    "Failed to delete replayed asset during host open; queued for retry."));
                                failedReplayDeletes.push_back(id);
                                continue;
                            }
                        }
                        initialDiskPaths.erase(pathIt);
                    }

                    initialDiskHashes.erase(id);
                }
            }
        }

        // Clear old journal files (if not already moved to quarantine) or quarantine if replay had issues.
        if (!result.JournalQuarantined)
        {
            if (anyReplayIssue)
            {
                std::string quarantineError;
                if (!QuarantineJournalFiles(journalDir, quarantineError))
                {
                    result.Diagnostics.push_back(MakeDiagnostic(
                        DiagnosticSeverity::Warning,
                        VerityCode::IoError,
                        journalDir.generic_string(),
                        quarantineError));
                }

                result.JournalQuarantined = true;
                result.Diagnostics.push_back(MakeDiagnostic(
                    DiagnosticSeverity::Warning,
                    hasCorruptIssue ? VerityCode::JournalCorrupt : VerityCode::IoError,
                    (journalDir / "quarantine").generic_string(),
                    "Journal had corrupt, unknown-type, or un-writable records and was quarantined instead of cleared."));
            }
            else
            {
                (void)SessionJournal::ClearDirectory(journalDir);
            }
        }

        const JournalResult journalResult = journal.Open(journalDir, "session");

        if (!journalResult.Succeeded())
        {
            result.Code = journalResult.Code;
            result.Diagnostics.push_back(MakeDiagnostic(
                DiagnosticSeverity::Error,
                journalResult.Code,
                journalDir.generic_string(),
                journalResult.Message));
            hostLock.Release();
            return result;
        }

        if (!failedReplayWrites.empty() || !failedReplayDeletes.empty())
        {
            std::vector<JournalPreState> recoveryPre;
            recoveryPre.reserve(failedReplayWrites.size() + failedReplayDeletes.size());
            std::vector<JournalAssetImage> recoveryPost;
            recoveryPost.reserve(failedReplayWrites.size());

            for (const AssetId& id : failedReplayWrites)
            {
                const auto pathIt = initialDiskPaths.find(id);
                const auto hashIt = initialDiskHashes.find(id);
                if (pathIt != initialDiskPaths.end())
                {
                    recoveryPre.push_back(JournalPreState
                    {
                        .Id = id,
                        .DiskPath = pathIt->second,
                        .Existed = true,
                        .FileHash = hashIt != initialDiskHashes.end() ? hashIt->second : BlobDigest{},
                    });
                }
                else
                {
                    recoveryPre.push_back(JournalPreState
                    {
                        .Id = id,
                        .DiskPath = {},
                        .Existed = false,
                        .FileHash = {},
                    });
                }

                const AssetSnapshot* asset = workingSnapshot->Find(id);
                if (asset != nullptr)
                {
                    recoveryPost.push_back(JournalAssetImage
                    {
                        .Id = id,
                        .LogicalPath = asset->LogicalPath,
                        .DiskPath = asset->DiskPath,
                        .CanonicalJson = asset->CanonicalJson,
                    });
                }
            }

            for (const AssetId& id : failedReplayDeletes)
            {
                const auto pathIt = initialDiskPaths.find(id);
                const auto hashIt = initialDiskHashes.find(id);
                if (pathIt != initialDiskPaths.end())
                {
                    recoveryPre.push_back(JournalPreState
                    {
                        .Id = id,
                        .DiskPath = pathIt->second,
                        .Existed = true,
                        .FileHash = hashIt != initialDiskHashes.end() ? hashIt->second : BlobDigest{},
                    });
                }
                else
                {
                    recoveryPre.push_back(JournalPreState
                    {
                        .Id = id,
                        .DiskPath = {},
                        .Existed = false,
                        .FileHash = {},
                    });
                }
            }

            const JournalResult recoveryAppend = journal.Append(
                currentRevision,
                systemProposer,
                "Replay recovery pending writes",
                recoveryPre,
                recoveryPost,
                failedReplayDeletes);

            if (!recoveryAppend.Succeeded())
            {
                journalWriteFailed.store(true, std::memory_order_release);
                result.Diagnostics.push_back(MakeDiagnostic(
                    DiagnosticSeverity::Error,
                    recoveryAppend.Code,
                    journal.FilePath().generic_string(),
                    recoveryAppend.Message));
            }
        }
    }

    // Build a clean final snapshot owned by SnapshotStore via AssetSnapshot clones so no raw pointers dangle
    // when loadedOwned / replayedSnapshots are destroyed.
    auto initialCommitSnapshot = std::make_unique<Snapshot>();
    initialCommitSnapshot->CommitRevision = currentRevision;

    preCommitAssets.clear();
    preCommitAssets.reserve(workingSnapshot->Assets.size());

    for (const auto& [id, assetPtr] : workingSnapshot->Assets)
    {
        if (assetPtr == nullptr)
        {
            continue;
        }

        auto* copy = new AssetSnapshot{ *assetPtr };
        initialCommitSnapshot->Assets[id] = copy;
        preCommitAssets.insert_or_assign(id, PreCommitAssetState
        {
            .DiskPath = copy->DiskPath,
            .FileHash = copy->ContentHash,
            .Existed = true,
        });
    }

    // Rebuild index before starting IndexWriter when enabled.
    if (!readOnlyMode && options.EnableIndexWriter)
    {
        AssetIndex rebuildIndex;

        if (rebuildIndex.Open(indexPath).Succeeded())
        {
            (void)rebuildIndex.Rebuild(project_root, _registry);
            rebuildIndex.Close();
        }
    }

    committer = std::make_unique<Committer>(_registry, blobStore.get());
    committer->SeedInitialSnapshot(std::move(initialCommitSnapshot), currentRevision);

    if (!readOnlyMode)
    {
        fileWriter = std::make_unique<FileWriter>(*committer, assetsRoot, options.WriteDebounceMs);

        if (options.EnableIndexWriter)
        {
            indexWriter = std::make_unique<IndexWriter>(*committer, _registry, indexPath);
        }

        if (options.EnableFileWatcher)
        {
            fileWatcher = std::make_unique<FileWatcher>(assetsRoot,
                                                        &VerityHost::onOutsideEditBatchStatic,
                                                        this,
                                                        options.WatcherQuietWindowMs);

            for (const auto& [id, relPath] : initialDiskPaths)
            {
                const auto hashIt = initialDiskHashes.find(id);
                const BlobDigest hash = hashIt != initialDiskHashes.end() ? hashIt->second : BlobDigest{};
                fileWatcher->SeedKnownFile(id, relPath, hash, currentRevision);
            }

            fileWriter->SetAckCallback(&VerityHost::onFileWrittenStatic, this);
        }

        committer->SetCommitListener(&VerityHost::onCommitStatic, this);

        fileWriter->Start();

        for (const AssetId& id : failedReplayWrites)
        {
            const FileWriteRequest req
            {
                .Id = id,
                .RevisionValue = currentRevision.Value,
                .IsDelete = 0u,
            };
            PushFileWriteWithRetry(*fileWriter, req);
        }

        for (const AssetId& id : failedReplayDeletes)
        {
            const FileWriteRequest req
            {
                .Id = id,
                .RevisionValue = currentRevision.Value,
                .IsDelete = 1u,
            };
            PushFileWriteWithRetry(*fileWriter, req);
        }

        if (indexWriter != nullptr)
        {
            indexWriter->Start();
        }

        committer->Start();

        if (fileWatcher != nullptr)
        {
            fileWatcher->Start();
        }
    }

    isOpen = true;
    result.Code = VerityCode::Success;
    result.ReadOnlyMode = readOnlyMode;
    return result;
}

void VerityHost::Close()
{
    if (!isOpen && !hostLock.IsHeld() && committer == nullptr && fileWriter == nullptr &&
        indexWriter == nullptr && fileWatcher == nullptr && !journal.IsOpen())
    {
        return;
    }

    if (fileWatcher != nullptr)
    {
        fileWatcher->Stop();
        fileWatcher.reset();
    }

    if (committer != nullptr)
    {
        committer->Stop();
    }

    bool hasPendingWrites = false;
    if (fileWriter != nullptr)
    {
        fileWriter->FlushNow();
        fileWriter->Stop();
        hasPendingWrites = fileWriter->HasPendingWrites();
        lastHasPendingFileWrites.store(hasPendingWrites, std::memory_order_release);
        fileWriter.reset();
    }

    if (indexWriter != nullptr)
    {
        indexWriter->FlushNow();
        indexWriter->Stop();
        indexWriter.reset();
    }

    committer.reset();

    if (journal.IsOpen())
    {
        if (!hasPendingWrites && !journalWriteFailed.load(std::memory_order_acquire))
        {
            (void)journal.Truncate();
        }
        journal.Close();
    }

    blobStore.reset();
    hostLock.Release();
    preCommitAssets.clear();

    registry = nullptr;
    isOpen = false;
    readOnlyMode = false;
}

Committer& VerityHost::GetCommitter()
{
    assert(committer != nullptr);
    return *committer;
}

SnapshotHandle VerityHost::ReadSnapshot() const noexcept
{
    if (committer == nullptr)
    {
        return SnapshotHandle{};
    }

    return committer->ReadSnapshot();
}

const BlobStore& VerityHost::Blobs() const noexcept
{
    assert(blobStore != nullptr);
    return *blobStore;
}

IndexResult VerityHost::OpenReadOnlyIndex(AssetIndex& out_index) const
{
    return out_index.Open(indexPath);
}

void VerityHost::FlushAll()
{
    if (fileWriter != nullptr)
    {
        fileWriter->FlushNow();
    }

    if (indexWriter != nullptr)
    {
        indexWriter->FlushNow();
    }
}

void VerityHost::ScanOutsideEditsNow()
{
    if (fileWatcher != nullptr)
    {
        fileWatcher->ScanNow();
    }
}

void VerityHost::SetConflictCallback(OutsideEditConflictFn cb, void* user_data) noexcept
{
    conflictUserData.store(user_data, std::memory_order_release);
    conflictCallback.store(cb, std::memory_order_release);
}

bool VerityHost::IsOpen() const noexcept
{
    return isOpen;
}

bool VerityHost::IsReadOnly() const noexcept
{
    return readOnlyMode;
}

bool VerityHost::HasPendingFileWrites() const noexcept
{
    if (fileWriter != nullptr)
    {
        return fileWriter->HasPendingWrites();
    }

    return lastHasPendingFileWrites.load(std::memory_order_acquire);
}

bool VerityHost::HasJournalWriteError() const noexcept
{
    return journalWriteFailed.load(std::memory_order_acquire);
}

int64_t VerityHost::IndexCompletedBatchCount() const noexcept
{
    return indexWriter != nullptr ? indexWriter->CompletedBatchCount() : 0;
}

int64_t VerityHost::IndexTotalItemsApplied() const noexcept
{
    return indexWriter != nullptr ? indexWriter->TotalItemsApplied() : 0;
}

void VerityHost::onCommitStatic(void* user_data, const CommitNotification& notification)
{
    auto* host = static_cast<VerityHost*>(user_data);

    if (host != nullptr)
    {
        host->handleCommit(notification);
    }
}

void VerityHost::onFileWrittenStatic(void* user_data, const FileWrittenAck& ack)
{
    auto* host = static_cast<VerityHost*>(user_data);

    if (host != nullptr)
    {
        host->handleFileWritten(ack);
    }
}

void VerityHost::onOutsideEditBatchStatic(void* user_data,
                                          std::span<const OutsideFileChange> changes,
                                          std::span<uint64_t> out_accepted_revisions)
{
    auto* host = static_cast<VerityHost*>(user_data);

    if (host != nullptr)
    {
        host->handleOutsideEditBatch(changes, out_accepted_revisions);
    }
}

void VerityHost::handleCommit(const CommitNotification& notification)
{
    // (a) Append synchronously to the session journal before returning to the caller.
    if (journal.IsOpen())
    {
        std::vector<JournalPreState> preAssets;
        preAssets.reserve(notification.ModifiedAssets.size() + notification.DeletedAssets.size());

        std::vector<JournalAssetImage> postAssets;
        postAssets.reserve(notification.ModifiedAssets.size());

        SnapshotHandle snap = committer->ReadSnapshot();
        if (snap.IsValid())
        {
            for (const AssetId& id : notification.ModifiedAssets)
            {
                const auto preIt = preCommitAssets.find(id);
                if (preIt != preCommitAssets.end() && preIt->second.Existed)
                {
                    preAssets.push_back(JournalPreState
                    {
                        .Id = id,
                        .DiskPath = preIt->second.DiskPath,
                        .Existed = true,
                        .FileHash = preIt->second.FileHash,
                    });
                }
                else
                {
                    preAssets.push_back(JournalPreState
                    {
                        .Id = id,
                        .DiskPath = {},
                        .Existed = false,
                        .FileHash = {},
                    });
                }

                const AssetSnapshot* asset = snap->Find(id);
                if (asset != nullptr)
                {
                    postAssets.push_back(JournalAssetImage
                    {
                        .Id = id,
                        .LogicalPath = asset->LogicalPath,
                        .DiskPath = asset->DiskPath,
                        .CanonicalJson = asset->CanonicalJson,
                    });
                    preCommitAssets.insert_or_assign(id, PreCommitAssetState
                    {
                        .DiskPath = asset->DiskPath,
                        .FileHash = asset->ContentHash,
                        .Existed = true,
                    });
                }
            }

            for (const AssetId& id : notification.DeletedAssets)
            {
                const auto preIt = preCommitAssets.find(id);
                if (preIt != preCommitAssets.end() && preIt->second.Existed)
                {
                    preAssets.push_back(JournalPreState
                    {
                        .Id = id,
                        .DiskPath = preIt->second.DiskPath,
                        .Existed = true,
                        .FileHash = preIt->second.FileHash,
                    });
                }
                else
                {
                    preAssets.push_back(JournalPreState
                    {
                        .Id = id,
                        .DiskPath = {},
                        .Existed = false,
                        .FileHash = {},
                    });
                }

                preCommitAssets.erase(id);
            }
        }
        snap.Reset();

        const JournalResult jr = journal.Append(
            notification.CommittedRevision,
            notification.Proposer,
            notification.Description,
            preAssets,
            postAssets,
            notification.DeletedAssets);

        if (!jr.Succeeded())
        {
            journalWriteFailed.store(true, std::memory_order_release);

            if (notification.OutDurable != nullptr)
            {
                *notification.OutDurable = false;
            }

            if (notification.OutDiagnostics != nullptr)
            {
                notification.OutDiagnostics->push_back(MakeDiagnostic(
                    DiagnosticSeverity::Error,
                    jr.Code,
                    journal.FilePath().generic_string(),
                    jr.Message));
            }
        }
    }

    // (b) Enqueue POD FileWriteRequests for debounced atomic disk write-through.
    if (fileWriter != nullptr)
    {
        for (const AssetId& id : notification.ModifiedAssets)
        {
            const FileWriteRequest req
            {
                .Id = id,
                .RevisionValue = notification.CommittedRevision.Value,
                .IsDelete = 0u,
            };
            PushFileWriteWithRetry(*fileWriter, req);
        }

        for (const AssetId& id : notification.DeletedAssets)
        {
            const FileWriteRequest req
            {
                .Id = id,
                .RevisionValue = notification.CommittedRevision.Value,
                .IsDelete = 1u,
            };
            PushFileWriteWithRetry(*fileWriter, req);
        }
    }

    // (c) Enqueue POD IndexWriteRequests for batched SQLite WAL updates.
    if (indexWriter != nullptr)
    {
        for (const AssetId& id : notification.ModifiedAssets)
        {
            const IndexWriteRequest req
            {
                .Id = id,
                .RevisionValue = notification.CommittedRevision.Value,
                .IsDelete = 0u,
            };
            PushIndexWriteWithRetry(*indexWriter, req);
        }

        for (const AssetId& id : notification.DeletedAssets)
        {
            const IndexWriteRequest req
            {
                .Id = id,
                .RevisionValue = notification.CommittedRevision.Value,
                .IsDelete = 1u,
            };
            PushIndexWriteWithRetry(*indexWriter, req);
        }
    }
}

void VerityHost::handleFileWritten(const FileWrittenAck& ack)
{
    if (fileWatcher != nullptr)
    {
        fileWatcher->NotifyHostWrite(ack);
    }
}

void VerityHost::handleOutsideEditBatch(std::span<const OutsideFileChange> changes,
                                        std::span<uint64_t> out_accepted_revisions)
{
    if (registry == nullptr || committer == nullptr || changes.empty())
    {
        return;
    }

    const bool hasOut = out_accepted_revisions.size() == changes.size();

    struct PreparedChange
    {
        size_t OrigIndex{ 0 };
        std::vector<ReadSetEntry> ReadSet;
        std::vector<ProposalOp> Ops;
        std::string DiskPath;
        AssetId TargetId{};
    };

    std::vector<PreparedChange> prepared;
    prepared.reserve(changes.size());

    {
        SnapshotHandle snap = committer->ReadSnapshot();

        for (size_t i = 0; i < changes.size(); ++i)
        {
            const OutsideFileChange& change = changes[i];

            if (change.IsDuplicateConflict)
            {
                OutsideEditConflict conflict;
                conflict.DiskPath = change.RelativeDiskPath;
                conflict.Asset = change.KnownId.has_value() ? *change.KnownId : AssetId{};
                conflict.Diagnostics.push_back(MakeDiagnostic(
                    DiagnosticSeverity::Error,
                    VerityCode::DuplicateAssetId,
                    change.RelativeDiskPath,
                    "Duplicate asset id found at '" + change.RelativeDiskPath +
                        "'; conflicts with existing '" + change.ExistingDiskPath + "'."));
                notifyConflict(conflict);
                continue;
            }

            if (change.Deleted)
            {
                if (!change.KnownId.has_value())
                {
                    continue;
                }

                const AssetSnapshot* existing = snap->Find(*change.KnownId);
                if (existing == nullptr)
                {
                    continue;
                }

                PreparedChange item;
                item.OrigIndex = i;
                item.DiskPath = change.RelativeDiskPath;
                item.TargetId = *change.KnownId;
                item.ReadSet.push_back(ReadSetEntry
                {
                    .Asset = *change.KnownId,
                    .Object = ObjectId{ 0 },
                    .ReadRevision = change.LastWrittenRevision,
                });
                item.Ops.push_back(OpDeleteAsset{ .Asset = *change.KnownId });
                prepared.push_back(std::move(item));
                continue;
            }

            if (change.IsMove && !change.ContentChanged && change.KnownId.has_value())
            {
                const AssetSnapshot* existing = snap->Find(*change.KnownId);
                if (existing != nullptr)
                {
                    PreparedChange item;
                    item.OrigIndex = i;
                    item.DiskPath = change.RelativeDiskPath;
                    item.TargetId = *change.KnownId;
                    item.ReadSet.push_back(ReadSetEntry
                    {
                        .Asset = *change.KnownId,
                        .Object = ObjectId{ 0 },
                        .ReadRevision = change.LastWrittenRevision,
                    });
                    item.Ops.push_back(OpMoveAsset
                    {
                        .Asset = *change.KnownId,
                        .NewLogicalPath = ComputeLogicalPath(change.RelativeDiskPath),
                    });
                    prepared.push_back(std::move(item));
                    continue;
                }
            }

            AssetReadResult read = ReadAssetDocument(change.FileText, *registry);
            if (!read.Succeeded())
            {
                OutsideEditConflict conflict;
                conflict.DiskPath = change.RelativeDiskPath;
                conflict.Asset = change.KnownId.has_value() ? *change.KnownId : AssetId{};
                conflict.Diagnostics = std::move(read.Diagnostics);
                notifyConflict(conflict);
                continue;
            }

            const AssetHeader& header = read.Document.Header;
            const AssetId targetId =
                header.Id.IsValid() ? header.Id : (change.KnownId.has_value() ? *change.KnownId : AssetId{});

            const AssetSnapshot* existing = nullptr;
            if (change.KnownId.has_value())
            {
                existing = snap->Find(*change.KnownId);
            }
            else if (targetId.IsValid())
            {
                existing = snap->Find(targetId);
            }

            PreparedChange item;
            item.OrigIndex = i;
            item.DiskPath = change.RelativeDiskPath;
            item.TargetId = targetId;

            bool existsInSnapshot = false;
            if (existing != nullptr)
            {
                // Ignore an echo of our own write that ReadDirectoryChangesW observed before FileWrittenAck arrived.
                if (change.LastWrittenRevision.Value == 0u &&
                    existing->ContentHash == change.FileHash &&
                    !change.IsMove)
                {
                    if (hasOut)
                    {
                        out_accepted_revisions[i] = existing->AssetRevision.Value;
                    }
                    continue;
                }

                existsInSnapshot = true;
                const AssetId existingId = change.KnownId.has_value() ? *change.KnownId : targetId;
                item.TargetId = existingId;
                item.ReadSet.push_back(ReadSetEntry
                {
                    .Asset = existingId,
                    .Object = ObjectId{ 0 },
                    .ReadRevision = change.LastWrittenRevision,
                });
                item.Ops.push_back(OpDeleteAsset{ .Asset = existingId });
            }

            OpCreateAsset createOp;
            createOp.Asset = existsInSnapshot && change.KnownId.has_value() ? *change.KnownId : targetId;
            createOp.Type = header.Type;
            createOp.LogicalPath = ComputeLogicalPath(change.RelativeDiskPath);
            createOp.Name = header.Name;
            createOp.InitialDataJson = read.Document.DataJson;
            createOp.Tags = header.Tags;
            createOp.Prototype = header.Prototype;
            createOp.ContainerId = header.ContainerId;
            createOp.SortKey = header.SortKey;
            createOp.Links = std::move(read.Document.Links);
            item.Ops.push_back(std::move(createOp));

            prepared.push_back(std::move(item));
        }

        snap.Reset();
    }

    if (prepared.empty())
    {
        return;
    }

    auto buildCombinedProposal = [&prepared]() -> Proposal
    {
        Proposal proposal;
        proposal.Proposer = ProposerId{ .Kind = ProposerKind::Disk, .Name = "watcher" };
        proposal.Description = "External disk batch";

        for (const PreparedChange& item : prepared)
        {
            for (const ReadSetEntry& entry : item.ReadSet)
            {
                proposal.ReadSet.push_back(entry);
            }
        }

        // Emit deletes/moves before creates so cross-referencing batches and same-ID replacements apply cleanly.
        for (const PreparedChange& item : prepared)
        {
            for (const ProposalOp& op : item.Ops)
            {
                if (!std::holds_alternative<OpCreateAsset>(op))
                {
                    proposal.Ops.push_back(op);
                }
            }
        }

        for (const PreparedChange& item : prepared)
        {
            for (const ProposalOp& op : item.Ops)
            {
                if (std::holds_alternative<OpCreateAsset>(op))
                {
                    proposal.Ops.push_back(op);
                }
            }
        }

        return proposal;
    };

    CommitResult commitResult = committer->Submit(buildCombinedProposal());

    if (commitResult.Succeeded())
    {
        if (hasOut)
        {
            for (const PreparedChange& item : prepared)
            {
                out_accepted_revisions[item.OrigIndex] = commitResult.CommittedRevision.Value;
            }
        }
        return;
    }

    if (prepared.size() == 1u)
    {
        OutsideEditConflict conflict;
        conflict.DiskPath = prepared[0].DiskPath;
        conflict.Asset = prepared[0].TargetId;
        conflict.StaleObjects = std::move(commitResult.StaleObjects);
        conflict.Diagnostics = std::move(commitResult.Diagnostics);
        notifyConflict(conflict);
        return;
    }

    // Batch failed; retry each change individually so valid changes still land and rejected ones retry later.
    for (PreparedChange& item : prepared)
    {
        Proposal single;
        single.Proposer = ProposerId{ .Kind = ProposerKind::Disk, .Name = "watcher" };
        single.Description = "External disk edit";
        single.ReadSet = std::move(item.ReadSet);
        single.Ops = std::move(item.Ops);

        CommitResult singleResult = committer->Submit(std::move(single));
        if (singleResult.Succeeded())
        {
            if (hasOut)
            {
                out_accepted_revisions[item.OrigIndex] = singleResult.CommittedRevision.Value;
            }
        }
        else
        {
            OutsideEditConflict conflict;
            conflict.DiskPath = item.DiskPath;
            conflict.Asset = item.TargetId;
            conflict.StaleObjects = std::move(singleResult.StaleObjects);
            conflict.Diagnostics = std::move(singleResult.Diagnostics);
            notifyConflict(conflict);
        }
    }
}

void VerityHost::notifyConflict(const OutsideEditConflict& conflict) const
{
    const OutsideEditConflictFn cb = conflictCallback.load(std::memory_order_acquire);

    if (cb != nullptr)
    {
        cb(conflictUserData.load(std::memory_order_acquire), conflict);
    }
}
} // namespace vy
