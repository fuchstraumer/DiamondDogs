#pragma once
#ifndef DIAMOND_DOGS_VERITY_SNAPSHOT_HPP
#define DIAMOND_DOGS_VERITY_SNAPSHOT_HPP
#include "containers/DenseHashMap.hpp"
#include "containers/SmallVector.hpp"
#include "verity/AssetFile.hpp"
#include "verity/EpochReclaimer.hpp"
#include "verity/Proposal.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace vy
{
/** @brief Last revision and proposer that modified an asset or internal object. */
struct ObjectRevisionInfo
{
    Revision Rev{};
    ProposerId ModifiedBy;
};

/** @brief Immutable snapshot of a single committed asset. */
struct AssetSnapshot
{
    AssetDocument Document;
    std::string LogicalPath;
    std::string DiskPath;
    std::string CanonicalJson;
    BlobDigest ContentHash{};
    std::vector<AssetRefRecord> Refs;
    std::vector<BlobRef> Blobs;
    Revision AssetRevision{};
    ProposerId LastModifiedBy;
    foundation::DenseHashMap<ObjectId, ObjectRevisionInfo, ObjectIdHasher> ObjectRevisions;
    BlobDigest LastWrittenHash{};
    Revision LastWrittenRevision{};

    /** @brief Returns the revision record for object_id, or std::nullopt when absent. */
    [[nodiscard]] std::optional<ObjectRevisionInfo> FindObjectRevision(ObjectId object_id) const noexcept;
};

/** @brief Immutable whole-project snapshot mapping AssetId to shared immutable AssetSnapshot pointers. */
struct Snapshot
{
    uint64_t Epoch{ 0 };
    Revision CommitRevision{};
    foundation::DenseHashMap<AssetId, const AssetSnapshot*, AssetIdHasher> Assets;
    foundation::DenseHashMap<AssetId, foundation::SmallVector<AssetId, 4>, AssetIdHasher> RefDependents;
    foundation::DenseHashMap<AssetId, foundation::SmallVector<AssetId, 4>, AssetIdHasher> ProtoDependents;

    /** @brief Adds this asset's outgoing ref, container, and prototype edges to the reverse-dependent maps. */
    void AddDependentEdges(const AssetSnapshot& asset);

    /** @brief Removes this asset's outgoing ref, container, and prototype edges from the reverse-dependent maps. */
    void RemoveDependentEdges(const AssetSnapshot& asset);

    /** @brief Rebuilds RefDependents and ProtoDependents from scratch from Assets. */
    void RebuildDependentMaps();

    /** @brief Looks up an asset by ID, returning null when absent. */
    [[nodiscard]] const AssetSnapshot* Find(const AssetId& id) const noexcept;

    /** @brief Looks up an asset by logical path, returning null when absent. */
    [[nodiscard]] const AssetSnapshot* FindByLogicalPath(std::string_view logical_path) const noexcept;

    /** @brief Returns the number of assets in this snapshot. */
    [[nodiscard]] int32_t AssetCount() const noexcept;

    /** @brief Returns all assets sorted by AssetId for deterministic iteration. */
    [[nodiscard]] std::vector<const AssetSnapshot*> ListSortedById() const;

    /** @brief Returns the revision record for (asset_id, object_id). ObjectId 0 selects the asset itself. */
    [[nodiscard]] std::optional<ObjectRevisionInfo> RevisionOf(const AssetId& asset_id,
                                                               ObjectId object_id) const noexcept;
};

/** @brief Move-only RAII guard pinning a Snapshot epoch for the duration of a read. */
class SnapshotHandle
{
public:
    SnapshotHandle() noexcept = default;
    SnapshotHandle(EpochReclaimer* _reclaimer, ReaderSlot* _slot, const Snapshot* _snapshot) noexcept;
    ~SnapshotHandle() noexcept;

    SnapshotHandle(const SnapshotHandle&) = delete;
    SnapshotHandle& operator=(const SnapshotHandle&) = delete;
    SnapshotHandle(SnapshotHandle&& other) noexcept;
    SnapshotHandle& operator=(SnapshotHandle&& other) noexcept;

    /** @brief Unpins the epoch and releases the reader slot. */
    void Reset() noexcept;

    [[nodiscard]] const Snapshot* Get() const noexcept;
    [[nodiscard]] const Snapshot* operator->() const noexcept;
    [[nodiscard]] const Snapshot& operator*() const noexcept;
    [[nodiscard]] bool IsValid() const noexcept;

private:
    EpochReclaimer* reclaimer{ nullptr };
    ReaderSlot* slot{ nullptr };
    const Snapshot* snapshot{ nullptr };
};

/** @brief Single-writer, lock-free multi-reader store for immutable Verity snapshots. */
class SnapshotStore
{
public:
    SnapshotStore();
    ~SnapshotStore();

    SnapshotStore(const SnapshotStore&) = delete;
    SnapshotStore& operator=(const SnapshotStore&) = delete;
    SnapshotStore(SnapshotStore&&) = delete;
    SnapshotStore& operator=(SnapshotStore&&) = delete;

    /** @brief Pins and returns the current snapshot for reading on any thread. */
    [[nodiscard]] SnapshotHandle Read() const noexcept;

    /** @brief Returns the current snapshot directly. Call only from the committer thread. */
    [[nodiscard]] const Snapshot* CurrentForCommitter() const noexcept;

    /** @brief Publishes a new snapshot and retires replaced assets at the previous epoch. Committer-only. */
    void Publish(std::unique_ptr<Snapshot> next_snapshot,
                 std::span<const AssetSnapshot* const> replaced_assets);

    /** @brief Clones the current asset map for the next commit without rehashing. Committer-only. */
    [[nodiscard]] std::unique_ptr<Snapshot> CloneForNextCommit(Revision next_revision) const;

    /** @brief Reclaims retired snapshots and assets that no reader can observe. Committer-only. */
    [[nodiscard]] int32_t Reclaim() noexcept;

    /** @brief Returns the number of retired objects awaiting reclamation. */
    [[nodiscard]] int32_t PendingRetiredCount() const noexcept;

private:
    mutable EpochReclaimer reclaimer;
    std::atomic<const Snapshot*> currentRoot{ nullptr };
    std::atomic<uint64_t> globalEpoch{ 0 };
};

/** @brief Computes the BLAKE3 digest of a canonical JSON string. */
[[nodiscard]] BlobDigest HashCanonicalJson(std::string_view canonical_json) noexcept;
} // namespace vy

#endif // !DIAMOND_DOGS_VERITY_SNAPSHOT_HPP
