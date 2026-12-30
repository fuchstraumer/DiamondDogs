#include "verity/VerityHost.hpp"
#include "containers/DenseHashMap.hpp"
#include "io/TextFile.hpp"
#include "verity/AssetFile.hpp"
#include "verity/ProposalApply.hpp"
#include <algorithm>
#include <cassert>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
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

        const AssetId id = snapshotAsset->Document.Header.Id;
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
    std::vector<std::unique_ptr<Snapshot>> replayedSnapshots;
    std::vector<AssetId> modifiedByReplay;
    std::vector<AssetId> deletedByReplay;

    if (!readOnlyMode)
    {
        const JournalReplayResult replay = SessionJournal::ReadAll(journalDir);

        for (const VerityDiagnostic& diag : replay.Diagnostics)
        {
            result.Diagnostics.push_back(diag);
        }

        if (replay.Succeeded() && !replay.Records.empty())
        {
            foundation::DenseHashMap<AssetId, uint8_t, AssetIdHasher> modifiedSet;
            foundation::DenseHashMap<AssetId, uint8_t, AssetIdHasher> deletedSet;

            for (const JournalRecord& record : replay.Records)
            {
                const Revision nextRev{ std::max(currentRevision.Value + 1u, record.CommittedRevision.Value) };

                if (record.HasPostState)
                {
                    for (const JournalAssetImage& img : record.PostAssets)
                    {
                        AssetReadResult read = ReadAssetDocument(img.CanonicalJson, _registry);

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
                    continue;
                }

                Proposal proposal;
                proposal.Proposer = record.Proposer;
                proposal.Description = record.Description;
                proposal.Ops = record.Ops;

                ApplyProposalOutput applied = ApplyAndValidateProposal(
                    *workingSnapshot,
                    proposal,
                    nextRev,
                    _registry,
                    blobStore.get());

                if (!applied.Succeeded || applied.NextSnapshot == nullptr)
                {
                    for (VerityDiagnostic& diag : applied.Diagnostics)
                    {
                        result.Diagnostics.push_back(std::move(diag));
                    }

                    continue;
                }

                for (const auto& [_, assetPtr] : applied.NextSnapshot->Assets)
                {
                    if (assetPtr != nullptr && !knownPointers.contains(assetPtr))
                    {
                        knownPointers[assetPtr] = 1u;
                        replayOwned.push_back(std::unique_ptr<const AssetSnapshot>{ assetPtr });
                    }
                }

                for (const AssetId& id : applied.ModifiedAssets)
                {
                    modifiedSet[id] = 1u;
                    deletedSet.erase(id);
                }

                for (const AssetId& id : applied.DeletedAssets)
                {
                    deletedSet[id] = 1u;
                    modifiedSet.erase(id);
                }

                replayedSnapshots.push_back(std::move(workingSnapshot));
                workingSnapshot = std::move(applied.NextSnapshot);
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
            }

            for (const AssetId& id : deletedByReplay)
            {
                const auto pathIt = initialDiskPaths.find(id);

                if (pathIt != initialDiskPaths.end())
                {
                    const std::filesystem::path targetPath = ResolveDiskFilePath(assetsRoot, pathIt->second);
                    std::error_code rmEc;
                    std::filesystem::remove(targetPath, rmEc);
                    initialDiskPaths.erase(pathIt);
                }

                initialDiskHashes.erase(id);
            }
        }

        // Clear old journal files and open a fresh session journal.
        (void)SessionJournal::ClearDirectory(journalDir);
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
    }

    // Build a clean final snapshot owned by SnapshotStore via AssetSnapshot clones so no raw pointers dangle
    // when loadedOwned / replayedSnapshots are destroyed.
    auto initialCommitSnapshot = std::make_unique<Snapshot>();
    initialCommitSnapshot->CommitRevision = currentRevision;

    for (const auto& [id, assetPtr] : workingSnapshot->Assets)
    {
        if (assetPtr == nullptr)
        {
            continue;
        }

        auto* copy = new AssetSnapshot{ *assetPtr };
        initialCommitSnapshot->Assets[id] = copy;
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
            fileWatcher = std::make_unique<FileWatcher>(assetsRoot, &VerityHost::onOutsideEditStatic, this);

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

    if (fileWriter != nullptr)
    {
        fileWriter->FlushNow();
        fileWriter->Stop();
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
        (void)journal.Truncate();
        journal.Close();
    }

    blobStore.reset();
    hostLock.Release();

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

void VerityHost::onOutsideEditStatic(void* user_data,
                                     std::string_view relative_disk_path,
                                     std::string_view file_text,
                                     const BlobDigest& file_hash,
                                     std::optional<AssetId> known_id,
                                     Revision last_written_revision)
{
    auto* host = static_cast<VerityHost*>(user_data);

    if (host != nullptr)
    {
        host->handleOutsideEdit(relative_disk_path, file_text, file_hash, known_id, last_written_revision);
    }
}

void VerityHost::handleCommit(const CommitNotification& notification)
{
    // (a) Append synchronously to the session journal before returning to the caller.
    if (journal.IsOpen())
    {
        std::vector<JournalAssetImage> postAssets;
        postAssets.reserve(notification.ModifiedAssets.size());

        SnapshotHandle snap = committer->ReadSnapshot();
        if (snap.IsValid())
        {
            for (const AssetId& id : notification.ModifiedAssets)
            {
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
                }
            }
        }
        snap.Reset();

        (void)journal.Append(
            notification.CommittedRevision,
            notification.Proposer,
            notification.Description,
            notification.Ops,
            postAssets,
            notification.DeletedAssets);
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

void VerityHost::handleOutsideEdit(std::string_view relative_disk_path,
                                   std::string_view file_text,
                                   const BlobDigest& file_hash,
                                   std::optional<AssetId> known_id,
                                   Revision last_written_revision)
{
    if (registry == nullptr || committer == nullptr)
    {
        return;
    }

    AssetReadResult read = ReadAssetDocument(file_text, *registry);

    if (!read.Succeeded())
    {
        OutsideEditConflict conflict;
        conflict.DiskPath = std::string{ relative_disk_path };
        conflict.Asset = known_id.has_value() ? *known_id : AssetId{};
        conflict.Diagnostics = std::move(read.Diagnostics);
        notifyConflict(conflict);
        return;
    }

    const AssetHeader& header = read.Document.Header;
    const AssetId targetId = header.Id.IsValid() ? header.Id : (known_id.has_value() ? *known_id : AssetId{});

    Proposal proposal;
    proposal.Proposer = ProposerId{ .Kind = ProposerKind::Disk, .Name = "watcher" };
    proposal.Description = "External edit: " + std::string{ relative_disk_path };

    bool existsInSnapshot = false;
    {
        SnapshotHandle snap = committer->ReadSnapshot();
        const AssetSnapshot* existing = nullptr;

        if (known_id.has_value())
        {
            existing = snap->Find(*known_id);
        }
        else if (targetId.IsValid())
        {
            existing = snap->Find(targetId);
        }

        if (existing != nullptr)
        {
            // Ignore an echo of our own write that ReadDirectoryChangesW observed before FileWrittenAck arrived.
            if (last_written_revision.Value == 0u && existing->ContentHash == file_hash)
            {
                return;
            }

            existsInSnapshot = true;
            const AssetId existingId = known_id.has_value() ? *known_id : targetId;
            proposal.ReadSet.push_back(ReadSetEntry
            {
                .Asset = existingId,
                .Object = ObjectId{ 0 },
                .ReadRevision = last_written_revision,
            });
            proposal.Ops.push_back(OpDeleteAsset{ .Asset = existingId });
        }

        snap.Reset();
    }

    OpCreateAsset createOp;
    createOp.Asset = existsInSnapshot && known_id.has_value() ? *known_id : targetId;
    createOp.Type = header.Type;
    createOp.LogicalPath = ComputeLogicalPath(relative_disk_path);
    createOp.Name = header.Name;
    createOp.InitialDataJson = read.Document.DataJson;
    createOp.Tags = header.Tags;
    createOp.Prototype = header.Prototype;
    proposal.Ops.push_back(std::move(createOp));

    CommitResult commitResult = committer->Submit(std::move(proposal));

    if (!commitResult.Succeeded())
    {
        OutsideEditConflict conflict;
        conflict.DiskPath = std::string{ relative_disk_path };
        conflict.Asset = targetId;
        conflict.StaleObjects = std::move(commitResult.StaleObjects);
        conflict.Diagnostics = std::move(commitResult.Diagnostics);
        notifyConflict(conflict);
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
