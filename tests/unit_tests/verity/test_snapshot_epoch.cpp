#include "verity/EpochReclaimer.hpp"
#include "verity/Snapshot.hpp"
#include "verity/VerityIds.hpp"
#include <gtest/gtest.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace
{
vy::AssetSnapshot* MakeAsset(const vy::AssetId& id,
                             std::string logical_path,
                             std::string name,
                             uint64_t revision_value,
                             vy::ProposerId author)
{
    vy::AssetSnapshot* asset = new vy::AssetSnapshot{};
    asset->Document.Header.Id = id;
    asset->Document.Header.Type = "test.Asset";
    asset->Document.Header.Name = std::move(name);
    asset->Document.DataJson = "{\"v\":" + std::to_string(revision_value) + "}";
    asset->LogicalPath = std::move(logical_path);
    asset->CanonicalJson = asset->Document.DataJson;
    asset->ContentHash = vy::HashCanonicalJson(asset->CanonicalJson);
    asset->AssetRevision = vy::Revision{ revision_value };
    asset->LastModifiedBy = std::move(author);
    asset->ObjectRevisions.emplace(
        vy::ObjectId{ 1 },
        vy::ObjectRevisionInfo{ .Rev = vy::Revision{ revision_value }, .ModifiedBy = asset->LastModifiedBy });
    return asset;
}
} // namespace

TEST(SnapshotEpochTest, CopyOnWriteSharesUnchangedAssetsAndReclaimsReplaced)
{
    vy::SnapshotStore store;
    const vy::AssetId idA = vy::GenerateAssetId();
    const vy::AssetId idB = vy::GenerateAssetId();
    const vy::ProposerId user{ .Kind = vy::ProposerKind::User, .Name = "tester" };

    // Publish initial snapshot with A and B.
    std::unique_ptr<vy::Snapshot> snap1 = store.CloneForNextCommit(vy::Revision{ 1 });
    vy::AssetSnapshot* assetA1 = MakeAsset(idA, "a/first", "A1", 1, user);
    vy::AssetSnapshot* assetB1 = MakeAsset(idB, "b/second", "B1", 1, user);
    snap1->Assets.insert_or_assign(idA, assetA1);
    snap1->Assets.insert_or_assign(idB, assetB1);
    store.Publish(std::move(snap1), {});

    EXPECT_EQ(store.PendingRetiredCount(), 0);

    const vy::SnapshotHandle handle1 = store.Read();
    ASSERT_TRUE(handle1.IsValid());
    const vy::AssetSnapshot* ptrBBefore = handle1->Find(idB);
    ASSERT_NE(ptrBBefore, nullptr);

    // Update only A; B must keep the exact same pointer.
    std::unique_ptr<vy::Snapshot> snap2 = store.CloneForNextCommit(vy::Revision{ 2 });
    const vy::AssetSnapshot* oldA = snap2->Find(idA);
    vy::AssetSnapshot* assetA2 = MakeAsset(idA, "a/first", "A2", 2, user);
    snap2->Assets.insert_or_assign(idA, assetA2);
    const std::array<const vy::AssetSnapshot*, 1> replaced{ oldA };
    store.Publish(std::move(snap2), replaced);

    const vy::SnapshotHandle handle2 = store.Read();
    ASSERT_TRUE(handle2.IsValid());
    EXPECT_EQ(handle2->Find(idB), ptrBBefore);
    EXPECT_NE(handle2->Find(idA), oldA);
    EXPECT_EQ(handle2->Find(idA)->Document.Header.Name, "A2");
    EXPECT_EQ(handle1->Find(idA)->Document.Header.Name, "A1");
    EXPECT_EQ(handle2->FindByLogicalPath("b/second"), ptrBBefore);
    EXPECT_EQ(handle2->AssetCount(), 2);

    const std::optional<vy::ObjectRevisionInfo> assetRev = handle2->RevisionOf(idA, vy::ObjectId{ 0 });
    ASSERT_TRUE(assetRev.has_value());
    EXPECT_EQ(assetRev->Rev.Value, 2u);

    const std::optional<vy::ObjectRevisionInfo> objRev = handle2->RevisionOf(idA, vy::ObjectId{ 1 });
    ASSERT_TRUE(objRev.has_value());
    EXPECT_EQ(objRev->Rev.Value, 2u);

    const std::vector<const vy::AssetSnapshot*> sorted = handle2->ListSortedById();
    ASSERT_EQ(sorted.size(), 2u);
    EXPECT_LT(sorted[0]->Document.Header.Id, sorted[1]->Document.Header.Id);
}

TEST(SnapshotEpochTest, SlowReaderPreventsReclamationUntilUnpinned)
{
    vy::SnapshotStore store;
    const vy::AssetId id = vy::GenerateAssetId();
    const vy::ProposerId agent{ .Kind = vy::ProposerKind::Agent, .Name = "bot" };

    std::unique_ptr<vy::Snapshot> snap1 = store.CloneForNextCommit(vy::Revision{ 1 });
    snap1->Assets.insert_or_assign(id, MakeAsset(id, "item", "v1", 1, agent));
    store.Publish(std::move(snap1), {});

    vy::SnapshotHandle pinnedHandle = store.Read();
    ASSERT_TRUE(pinnedHandle.IsValid());
    EXPECT_EQ(pinnedHandle->CommitRevision.Value, 1u);

    // Publish epochs 2..5 while pinnedHandle holds epoch 1.
    for (uint64_t rev = 2; rev <= 5; ++rev)
    {
        std::unique_ptr<vy::Snapshot> next = store.CloneForNextCommit(vy::Revision{ rev });
        const vy::AssetSnapshot* oldAsset = next->Find(id);
        next->Assets.insert_or_assign(id, MakeAsset(id, "item", "v" + std::to_string(rev), rev, agent));
        const std::array<const vy::AssetSnapshot*, 1> replaced{ oldAsset };
        store.Publish(std::move(next), replaced);
    }

    EXPECT_GT(store.PendingRetiredCount(), 0);
    EXPECT_EQ(pinnedHandle->Find(id)->Document.Header.Name, "v1");
    EXPECT_EQ(pinnedHandle->Find(id)->AssetRevision.Value, 1u);

    pinnedHandle.Reset();
    const int32_t reclaimed = store.Reclaim();
    EXPECT_GT(reclaimed, 0);
    EXPECT_EQ(store.PendingRetiredCount(), 0);
}

TEST(SnapshotEpochTest, MultiThreadReadersObserveMonotonicRevisionsAndReclaimCleanly)
{
    vy::SnapshotStore store;
    std::atomic<bool> stopReaders{ false };
    std::atomic<bool> sawRegression{ false };
    std::atomic<bool> sawCorruptAsset{ false };
    std::atomic<int64_t> totalReads{ 0 };

    constexpr int32_t k_ReaderCount = 4;
    constexpr int32_t k_CommitCount = 1000;
    const vy::ProposerId committer{ .Kind = vy::ProposerKind::System, .Name = "committer" };

    std::vector<std::thread> readers;
    readers.reserve(k_ReaderCount);

    for (int32_t readerIndex = 0; readerIndex < k_ReaderCount; ++readerIndex)
    {
        readers.emplace_back([&]()
        {
            uint64_t lastRevision = 0;
            int64_t localReads = 0;

            while (!stopReaders.load(std::memory_order_acquire))
            {
                const vy::SnapshotHandle handle = store.Read();
                const uint64_t rev = handle->CommitRevision.Value;

                if (rev < lastRevision)
                {
                    sawRegression.store(true, std::memory_order_release);
                }

                lastRevision = rev;

                for (const auto& entry : handle->Assets)
                {
                    if (entry.second == nullptr || entry.second->Document.Header.Id != entry.first)
                    {
                        sawCorruptAsset.store(true, std::memory_order_release);
                    }
                }

                ++localReads;
            }

            totalReads.fetch_add(localReads, std::memory_order_relaxed);
        });
    }

    std::vector<vy::AssetId> ids;
    ids.reserve(16);

    for (int32_t i = 0; i < 16; ++i)
    {
        ids.push_back(vy::GenerateAssetId());
    }

    for (int32_t step = 1; step <= k_CommitCount; ++step)
    {
        const vy::AssetId& targetId = ids[static_cast<size_t>(step % 16)];
        std::unique_ptr<vy::Snapshot> next = store.CloneForNextCommit(vy::Revision{ static_cast<uint64_t>(step) });
        std::vector<const vy::AssetSnapshot*> replaced;

        const vy::AssetSnapshot* existing = next->Find(targetId);

        if (existing != nullptr)
        {
            replaced.push_back(existing);
        }

        if ((step % 5) == 0 && existing != nullptr)
        {
            next->Assets.erase(targetId);
        }
        else
        {
            vy::AssetSnapshot* updated = MakeAsset(
                targetId,
                "stress/" + std::to_string(step % 16),
                "step-" + std::to_string(step),
                static_cast<uint64_t>(step),
                committer);
            next->Assets.insert_or_assign(targetId, updated);
        }

        store.Publish(std::move(next), replaced);
    }

    stopReaders.store(true, std::memory_order_release);

    for (std::thread& reader : readers)
    {
        reader.join();
    }

    (void)store.Reclaim();

    EXPECT_FALSE(sawRegression.load());
    EXPECT_FALSE(sawCorruptAsset.load());
    EXPECT_GT(totalReads.load(), 0);
    EXPECT_EQ(store.PendingRetiredCount(), 0);
    EXPECT_EQ(store.CurrentForCommitter()->CommitRevision.Value, static_cast<uint64_t>(k_CommitCount));
}
