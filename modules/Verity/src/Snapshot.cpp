#include "verity/Snapshot.hpp"
#include <blake3.h>
#include <algorithm>
#include <cassert>
#include <utility>

namespace vy
{
namespace
{
    void AddUniqueDependent(
        foundation::DenseHashMap<vy::AssetId, foundation::SmallVector<vy::AssetId, 4>, vy::AssetIdHasher>& map,
        const vy::AssetId& target_id,
        const vy::AssetId& dependent_id)
    {
        if (!target_id.IsValid() || !dependent_id.IsValid())
        {
            return;
        }

        foundation::SmallVector<vy::AssetId, 4>& dependents = map[target_id];

        for (const vy::AssetId& existing : dependents)
        {
            if (existing == dependent_id)
            {
                return;
            }
        }

        dependents.push_back(dependent_id);
    }

    void RemoveUniqueDependent(
        foundation::DenseHashMap<vy::AssetId, foundation::SmallVector<vy::AssetId, 4>, vy::AssetIdHasher>& map,
        const vy::AssetId& target_id,
        const vy::AssetId& dependent_id)
    {
        if (!target_id.IsValid() || !dependent_id.IsValid())
        {
            return;
        }

        const auto found = map.find(target_id);

        if (found == map.end())
        {
            return;
        }

        foundation::SmallVector<vy::AssetId, 4>& dependents = found->second;

        for (size_t index = 0; index < dependents.size(); ++index)
        {
            if (dependents[index] == dependent_id)
            {
                dependents[index] = dependents.back();
                dependents.pop_back();
                break;
            }
        }

        if (dependents.empty())
        {
            map.erase(found);
        }
    }
} // namespace

void Snapshot::AddDependentEdges(const AssetSnapshot& asset)
{
    const AssetId& id = asset.Document.Header.Id;

    for (const AssetRefRecord& ref : asset.Refs)
    {
        AddUniqueDependent(RefDependents, ref.TargetId, id);
    }

    if (asset.Document.Header.ContainerId.IsValid())
    {
        AddUniqueDependent(RefDependents, asset.Document.Header.ContainerId, id);
    }

    if (asset.Document.Header.Prototype.has_value() && asset.Document.Header.Prototype->IsValid())
    {
        AddUniqueDependent(ProtoDependents, *asset.Document.Header.Prototype, id);
    }
}

void Snapshot::RemoveDependentEdges(const AssetSnapshot& asset)
{
    const AssetId& id = asset.Document.Header.Id;

    for (const AssetRefRecord& ref : asset.Refs)
    {
        RemoveUniqueDependent(RefDependents, ref.TargetId, id);
    }

    if (asset.Document.Header.ContainerId.IsValid())
    {
        RemoveUniqueDependent(RefDependents, asset.Document.Header.ContainerId, id);
    }

    if (asset.Document.Header.Prototype.has_value() && asset.Document.Header.Prototype->IsValid())
    {
        RemoveUniqueDependent(ProtoDependents, *asset.Document.Header.Prototype, id);
    }
}

void Snapshot::RebuildDependentMaps()
{
    RefDependents.clear();
    ProtoDependents.clear();

    for (const auto& entry : Assets)
    {
        if (entry.second != nullptr)
        {
            AddDependentEdges(*entry.second);
        }
    }
}

std::optional<ObjectRevisionInfo> AssetSnapshot::FindObjectRevision(ObjectId object_id) const noexcept
{
    auto iter = ObjectRevisions.find(object_id);

    if (iter == ObjectRevisions.end())
    {
        return std::nullopt;
    }

    return iter->second;
}

const AssetSnapshot* Snapshot::Find(const AssetId& id) const noexcept
{
    auto iter = Assets.find(id);

    if (iter == Assets.end())
    {
        return nullptr;
    }

    return iter->second;
}

const AssetSnapshot* Snapshot::FindByLogicalPath(std::string_view logical_path) const noexcept
{
    for (const auto& entry : Assets)
    {
        if (entry.second != nullptr && entry.second->LogicalPath == logical_path)
        {
            return entry.second;
        }
    }

    return nullptr;
}

int32_t Snapshot::AssetCount() const noexcept
{
    return static_cast<int32_t>(Assets.size());
}

std::vector<const AssetSnapshot*> Snapshot::ListSortedById() const
{
    std::vector<const AssetSnapshot*> result;
    result.reserve(Assets.size());

    for (const auto& entry : Assets)
    {
        if (entry.second != nullptr)
        {
            result.push_back(entry.second);
        }
    }

    std::ranges::sort(result,
                      [](const AssetSnapshot* left, const AssetSnapshot* right) noexcept
                      {
                          return left->Document.Header.Id < right->Document.Header.Id;
                      });

    return result;
}

std::optional<ObjectRevisionInfo> Snapshot::RevisionOf(const AssetId& asset_id,
                                                       ObjectId object_id) const noexcept
{
    const AssetSnapshot* asset = Find(asset_id);

    if (asset == nullptr)
    {
        return std::nullopt;
    }

    if (object_id.Value == 0)
    {
        return ObjectRevisionInfo
        {
            .Rev = asset->AssetRevision,
            .ModifiedBy = asset->LastModifiedBy,
        };
    }

    return asset->FindObjectRevision(object_id);
}

SnapshotHandle::SnapshotHandle(EpochReclaimer* _reclaimer,
                               ReaderSlot* _slot,
                               const Snapshot* _snapshot) noexcept :
    reclaimer{ _reclaimer },
    slot{ _slot },
    snapshot{ _snapshot }
{
}

SnapshotHandle::~SnapshotHandle() noexcept
{
    Reset();
}

SnapshotHandle::SnapshotHandle(SnapshotHandle&& other) noexcept :
    reclaimer{ other.reclaimer },
    slot{ other.slot },
    snapshot{ other.snapshot }
{
    other.reclaimer = nullptr;
    other.slot = nullptr;
    other.snapshot = nullptr;
}

SnapshotHandle& SnapshotHandle::operator=(SnapshotHandle&& other) noexcept
{
    if (this != &other)
    {
        Reset();
        reclaimer = other.reclaimer;
        slot = other.slot;
        snapshot = other.snapshot;
        other.reclaimer = nullptr;
        other.slot = nullptr;
        other.snapshot = nullptr;
    }

    return *this;
}

void SnapshotHandle::Reset() noexcept
{
    if (reclaimer != nullptr && slot != nullptr)
    {
        reclaimer->ReleaseSlot(slot);
    }

    reclaimer = nullptr;
    slot = nullptr;
    snapshot = nullptr;
}

const Snapshot* SnapshotHandle::Get() const noexcept
{
    return snapshot;
}

const Snapshot* SnapshotHandle::operator->() const noexcept
{
    return snapshot;
}

const Snapshot& SnapshotHandle::operator*() const noexcept
{
    assert(snapshot != nullptr);
    return *snapshot;
}

bool SnapshotHandle::IsValid() const noexcept
{
    return snapshot != nullptr;
}

SnapshotStore::SnapshotStore()
{
    Snapshot* initial = new Snapshot{};
    initial->Epoch = 0;
    initial->CommitRevision = Revision{ 0 };
    currentRoot.store(initial, std::memory_order_release);
}

SnapshotStore::~SnapshotStore()
{
    (void)reclaimer.Reclaim();

    const Snapshot* root = currentRoot.exchange(nullptr, std::memory_order_acq_rel);

    if (root != nullptr)
    {
        for (const auto& entry : root->Assets)
        {
            delete entry.second;
        }

        delete root;
    }
}

SnapshotHandle SnapshotStore::Read() const noexcept
{
    ReaderSlot* slot = reclaimer.AcquireSlot();
    // Pin an atomic epoch integer before reading currentRoot so no pointer is dereferenced unpinned.
    const uint64_t epoch = globalEpoch.load(std::memory_order_acquire);
    reclaimer.PinEpoch(slot, epoch);
    const Snapshot* root = currentRoot.load(std::memory_order_seq_cst);
    return SnapshotHandle{ &reclaimer, slot, root };
}

const Snapshot* SnapshotStore::CurrentForCommitter() const noexcept
{
    return currentRoot.load(std::memory_order_relaxed);
}

void SnapshotStore::Publish(std::unique_ptr<Snapshot> next_snapshot,
                            std::span<const AssetSnapshot* const> replaced_assets)
{
    assert(next_snapshot != nullptr);

    const uint64_t oldEpoch = globalEpoch.load(std::memory_order_relaxed);
    const uint64_t newEpoch = oldEpoch + 1u;
    next_snapshot->Epoch = newEpoch;
    const Snapshot* oldRoot = currentRoot.load(std::memory_order_relaxed);

    currentRoot.store(next_snapshot.release(), std::memory_order_seq_cst);
    globalEpoch.store(newEpoch, std::memory_order_seq_cst);

    if (oldRoot != nullptr)
    {
        reclaimer.RetireObject(oldEpoch, oldRoot);

        for (const AssetSnapshot* replaced : replaced_assets)
        {
            reclaimer.RetireObject(oldEpoch, replaced);
        }
    }

    (void)reclaimer.Reclaim();
}

std::unique_ptr<Snapshot> SnapshotStore::CloneForNextCommit(Revision next_revision) const
{
    const Snapshot* current = CurrentForCommitter();
    std::unique_ptr<Snapshot> next = std::make_unique<Snapshot>();
    next->CommitRevision = next_revision;

    if (current != nullptr)
    {
        next->Assets = current->Assets;
        next->RefDependents = current->RefDependents;
        next->ProtoDependents = current->ProtoDependents;
    }

    return next;
}

int32_t SnapshotStore::Reclaim() noexcept
{
    return reclaimer.Reclaim();
}

int32_t SnapshotStore::PendingRetiredCount() const noexcept
{
    return reclaimer.PendingRetiredCount();
}

BlobDigest HashCanonicalJson(std::string_view canonical_json) noexcept
{
    blake3_hasher hasher;
    blake3_hasher_init(&hasher);

    if (!canonical_json.empty())
    {
        blake3_hasher_update(&hasher, canonical_json.data(), canonical_json.size());
    }

    BlobDigest digest{};
    blake3_hasher_finalize(&hasher, digest.Bytes.data(), digest.Bytes.size());
    return digest;
}
} // namespace vy
