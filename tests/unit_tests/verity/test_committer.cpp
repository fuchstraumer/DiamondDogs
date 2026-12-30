#include "verity/Committer.hpp"
#include "verity/Proposer.hpp"
#include "verity/TypeRegistry.hpp"
#include "reflect/Describe.hpp"
#include "reflect/SchemaHash.hpp"
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

namespace committertest
{
struct Counter
{
    int32_t Count{ 0 };
};

struct RangeAsset
{
    int32_t Min{ 0 };
    int32_t Max{ 0 };
};

void ValidateRange(const void* value, std::vector<vy::VerityDiagnostic>& diagnostics)
{
    const RangeAsset* range = static_cast<const RangeAsset*>(value);

    if (range->Min > range->Max)
    {
        diagnostics.push_back(vy::VerityDiagnostic
        {
            .Severity = vy::DiagnosticSeverity::Error,
            .Code = vy::VerityCode::FieldOutOfRange,
            .Path = "Min",
            .Message = "Min must be less than or equal to Max.",
        });
    }
}
} // namespace committertest

namespace foundation::reflect
{
template<>
struct Describe<committertest::Counter>
{
    using T = committertest::Counter;

    static constexpr std::string_view Name = "committertest.Counter";
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>{ "Count", &T::Count },
    };
};

template<>
struct Describe<committertest::RangeAsset>
{
    using T = committertest::RangeAsset;

    static constexpr std::string_view Name = "committertest.RangeAsset";
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>{ "Min", &T::Min },
        Field<T, int32_t>{ "Max", &T::Max },
    };
};
} // namespace foundation::reflect

namespace
{
vy::TypeRegistry MakeTestRegistry()
{
    vy::TypeRegistry registry;

    const vy::RegisterResult counterResult =
        registry.Register<committertest::Counter, foundation::reflect::SchemaHash<committertest::Counter>()>(
            vy::TypeRegistrationSpec
            {
                .Name = "committertest.Counter",
                .ShortType = "ctr",
                .SchemaVersion = 1,
                .Storage = vy::StorageKind::Leaf,
            });
    EXPECT_TRUE(counterResult.Succeeded());

    const vy::RegisterResult rangeResult =
        registry.Register<committertest::RangeAsset, foundation::reflect::SchemaHash<committertest::RangeAsset>()>(
            vy::TypeRegistrationSpec
            {
                .Name = "committertest.RangeAsset",
                .ShortType = "rng",
                .SchemaVersion = 1,
                .Storage = vy::StorageKind::Leaf,
                .Validator = &committertest::ValidateRange,
            });
    EXPECT_TRUE(rangeResult.Succeeded());

    const vy::RegisterResult graphResult = registry.RegisterObjectType(vy::TypeRegistrationSpec
    {
        .Name = "committertest.Graph",
        .ShortType = "grp",
        .SchemaVersion = 1,
        .Storage = vy::StorageKind::Leaf,
    });
    EXPECT_TRUE(graphResult.Succeeded());

    registry.Freeze();
    return registry;
}

int32_t ReadCounterValue(const vy::Snapshot& snapshot, const vy::AssetId& asset_id)
{
    const vy::AssetSnapshot* asset = snapshot.Find(asset_id);
    if (asset == nullptr)
    {
        return 0;
    }

    const nlohmann::json parsed = nlohmann::json::parse(asset->Document.DataJson, nullptr, false);
    if (parsed.is_discarded() || !parsed.contains("Count"))
    {
        return 0;
    }

    return parsed["Count"].get<int32_t>();
}
} // namespace

TEST(CommitterTest, ReadSetStaleRejectionReportsExpectedActualAndAuthor)
{
    const vy::TypeRegistry registry = MakeTestRegistry();
    vy::Committer committer{ registry, nullptr };
    committer.Start();

    const vy::AssetId assetId = vy::GenerateAssetId();
    const vy::ProposerId alice{ .Kind = vy::ProposerKind::User, .Name = "Alice" };
    const vy::ProposerId bob{ .Kind = vy::ProposerKind::User, .Name = "Bob" };

    vy::Proposal create{};
    create.Proposer = alice;
    create.Description = "Create counter";
    create.Ops.push_back(vy::OpCreateAsset
    {
        .Asset = assetId,
        .Type = "committertest.Counter",
        .LogicalPath = "counters/main",
        .Name = "Main",
        .InitialDataJson = R"({"Count":0})",
    });
    const vy::CommitResult createResult = committer.Submit(std::move(create));
    ASSERT_TRUE(createResult.Succeeded());
    const vy::Revision rev1 = createResult.CommittedRevision;

    // Bob modifies the counter, moving it to rev2.
    vy::Proposal bobEdit{};
    bobEdit.Proposer = bob;
    bobEdit.Description = "Bob sets count";
    bobEdit.ReadSet.push_back(vy::ReadSetEntry{ .Asset = assetId, .Object = vy::ObjectId{ 0 }, .ReadRevision = rev1 });
    bobEdit.Ops.push_back(vy::OpSetField
    {
        .Asset = assetId,
        .Object = vy::ObjectId{ 0 },
        .FieldPath = "Count",
        .ValueJson = vy::MakeIntJson(42),
    });
    const vy::CommitResult bobResult = committer.Submit(std::move(bobEdit));
    ASSERT_TRUE(bobResult.Succeeded());
    const vy::Revision rev2 = bobResult.CommittedRevision;

    // Alice submits using stale rev1.
    vy::Proposal aliceStale{};
    aliceStale.Proposer = alice;
    aliceStale.Description = "Alice stale edit";
    aliceStale.ReadSet.push_back(vy::ReadSetEntry{ .Asset = assetId, .Object = vy::ObjectId{ 0 }, .ReadRevision = rev1 });
    aliceStale.Ops.push_back(vy::OpSetField
    {
        .Asset = assetId,
        .Object = vy::ObjectId{ 0 },
        .FieldPath = "Count",
        .ValueJson = vy::MakeIntJson(7),
    });
    const vy::CommitResult staleResult = committer.Submit(std::move(aliceStale));
    EXPECT_EQ(staleResult.Status, vy::CommitStatus::Stale);
    ASSERT_EQ(staleResult.StaleObjects.size(), 1u);
    EXPECT_EQ(staleResult.StaleObjects[0].Asset, assetId);
    EXPECT_EQ(staleResult.StaleObjects[0].Object, vy::ObjectId{ 0 });
    EXPECT_EQ(staleResult.StaleObjects[0].Expected, rev1);
    EXPECT_EQ(staleResult.StaleObjects[0].Actual, rev2);
    EXPECT_EQ(staleResult.StaleObjects[0].LastModifiedBy, bob);

    const vy::SnapshotHandle snap = committer.ReadSnapshot();
    EXPECT_EQ(ReadCounterValue(*snap, assetId), 42);

    committer.Stop();
}

TEST(CommitterTest, FourThreadContentionIncrementsExactTotal)
{
    const vy::TypeRegistry registry = MakeTestRegistry();
    vy::Committer committer{ registry, nullptr };
    committer.Start();

    const vy::AssetId assetId = vy::GenerateAssetId();
    vy::Proposer setup{ committer, vy::ProposerId{ .Kind = vy::ProposerKind::System, .Name = "setup" } };
    const vy::CommitResult initResult = setup.Commit([&](const vy::Snapshot&)
    {
        vy::Proposal proposal{};
        proposal.Description = "Create shared counter";
        proposal.Ops.push_back(vy::OpCreateAsset
        {
            .Asset = assetId,
            .Type = "committertest.Counter",
            .LogicalPath = "counters/shared",
            .Name = "Shared",
            .InitialDataJson = R"({"Count":0})",
        });
        return proposal;
    });
    ASSERT_TRUE(initResult.Succeeded());

    constexpr int32_t k_ThreadCount = 4;
    constexpr int32_t k_IncrementsPerThread = 100;
    std::vector<std::thread> workers;
    workers.reserve(k_ThreadCount);

    for (int32_t t = 0; t < k_ThreadCount; ++t)
    {
        workers.emplace_back([&, t]()
        {
            vy::Proposer proposer{ committer, vy::ProposerId{ .Kind = vy::ProposerKind::Agent, .Name = "w" + std::to_string(t) } };

            for (int32_t i = 0; i < k_IncrementsPerThread; ++i)
            {
                const vy::CommitResult res = proposer.Commit([&](const vy::Snapshot& latest)
                {
                    const std::optional<vy::ObjectRevisionInfo> revInfo = latest.RevisionOf(assetId, vy::ObjectId{ 0 });
                    const vy::Revision readRev = revInfo.has_value() ? revInfo->Rev : vy::Revision{ 0 };
                    const int32_t current = ReadCounterValue(latest, assetId);

                    vy::Proposal proposal{};
                    proposal.Description = "Increment";
                    proposal.ReadSet.push_back(vy::ReadSetEntry
                    {
                        .Asset = assetId,
                        .Object = vy::ObjectId{ 0 },
                        .ReadRevision = readRev,
                    });
                    proposal.Ops.push_back(vy::OpSetField
                    {
                        .Asset = assetId,
                        .Object = vy::ObjectId{ 0 },
                        .FieldPath = "Count",
                        .ValueJson = vy::MakeIntJson(current + 1),
                    });
                    return proposal;
                });
                ASSERT_TRUE(res.Succeeded());
            }
        });
    }

    for (std::thread& worker : workers)
    {
        worker.join();
    }

    const vy::SnapshotHandle finalSnap = committer.ReadSnapshot();
    EXPECT_EQ(ReadCounterValue(*finalSnap, assetId), k_ThreadCount * k_IncrementsPerThread);

    committer.Stop();
}

TEST(CommitterTest, PostStateCrossFieldValidatorRejectsCommit)
{
    const vy::TypeRegistry registry = MakeTestRegistry();
    vy::Committer committer{ registry, nullptr };
    committer.Start();

    const vy::AssetId assetId = vy::GenerateAssetId();
    const vy::ProposerId user{ .Kind = vy::ProposerKind::User, .Name = "Designer" };

    vy::Proposal create{};
    create.Proposer = user;
    create.Description = "Create range";
    create.Ops.push_back(vy::OpCreateAsset
    {
        .Asset = assetId,
        .Type = "committertest.RangeAsset",
        .LogicalPath = "ranges/damage",
        .Name = "Damage",
        .InitialDataJson = R"({"Min":1,"Max":10})",
    });
    const vy::CommitResult createResult = committer.Submit(std::move(create));
    ASSERT_TRUE(createResult.Succeeded());

    // Set Min = 20 while Max = 10 -> violates Min <= Max.
    vy::Proposal invalidEdit{};
    invalidEdit.Proposer = user;
    invalidEdit.Description = "Break invariant";
    invalidEdit.Ops.push_back(vy::OpSetField
    {
        .Asset = assetId,
        .Object = vy::ObjectId{ 0 },
        .FieldPath = "Min",
        .ValueJson = vy::MakeIntJson(20),
    });
    const vy::CommitResult invalidResult = committer.Submit(std::move(invalidEdit));
    EXPECT_EQ(invalidResult.Status, vy::CommitStatus::InvalidProposal);
    EXPECT_FALSE(invalidResult.Diagnostics.empty());

    const vy::SnapshotHandle snap = committer.ReadSnapshot();
    const vy::AssetSnapshot* asset = snap->Find(assetId);
    ASSERT_NE(asset, nullptr);
    const nlohmann::json parsed = nlohmann::json::parse(asset->Document.DataJson);
    EXPECT_EQ(parsed["Min"].get<int32_t>(), 1);
    EXPECT_EQ(parsed["Max"].get<int32_t>(), 10);

    committer.Stop();
}

TEST(CommitterTest, PerProposerUndoRedoAndConflictDetection)
{
    const vy::TypeRegistry registry = MakeTestRegistry();
    vy::Committer committer{ registry, nullptr };
    committer.Start();

    const vy::AssetId graphId = vy::GenerateAssetId();
    const vy::ProposerId userA{ .Kind = vy::ProposerKind::User, .Name = "A" };
    const vy::ProposerId userB{ .Kind = vy::ProposerKind::User, .Name = "B" };
    const vy::ProposerId setupUser{ .Kind = vy::ProposerKind::System, .Name = "setup" };

    vy::Proposal create{};
    create.Proposer = setupUser;
    create.Description = "Create graph";
    create.Ops.push_back(vy::OpCreateAsset
    {
        .Asset = graphId,
        .Type = "committertest.Graph",
        .LogicalPath = "graphs/main",
        .Name = "MainGraph",
        .InitialDataJson = R"({"objects":{"1":{"v":0},"2":{"v":0}}})",
    });
    ASSERT_TRUE(committer.Submit(std::move(create)).Succeeded());

    // User A edits object 1: 0 -> 10.
    vy::Proposal editA1{};
    editA1.Proposer = userA;
    editA1.Description = "A edits obj 1";
    editA1.Ops.push_back(vy::OpSetField
    {
        .Asset = graphId,
        .Object = vy::ObjectId{ 1 },
        .FieldPath = "v",
        .ValueJson = vy::MakeIntJson(10),
    });
    ASSERT_TRUE(committer.Submit(std::move(editA1)).Succeeded());

    // User B edits object 2: 0 -> 20 (disjoint from A).
    vy::Proposal editB1{};
    editB1.Proposer = userB;
    editB1.Description = "B edits obj 2";
    editB1.Ops.push_back(vy::OpSetField
    {
        .Asset = graphId,
        .Object = vy::ObjectId{ 2 },
        .FieldPath = "v",
        .ValueJson = vy::MakeIntJson(20),
    });
    ASSERT_TRUE(committer.Submit(std::move(editB1)).Succeeded());

    // User A undoes obj 1 without disturbing B's obj 2.
    const vy::CommitResult undoA1 = committer.Undo(userA);
    ASSERT_TRUE(undoA1.Succeeded());

    {
        const vy::SnapshotHandle snap = committer.ReadSnapshot();
        const nlohmann::json parsed = nlohmann::json::parse(snap->Find(graphId)->Document.DataJson);
        EXPECT_EQ(parsed["objects"]["1"]["v"].get<int32_t>(), 0);
        EXPECT_EQ(parsed["objects"]["2"]["v"].get<int32_t>(), 20);
    }

    // User A redoes obj 1: 0 -> 10.
    const vy::CommitResult redoA1 = committer.Redo(userA);
    ASSERT_TRUE(redoA1.Succeeded());

    {
        const vy::SnapshotHandle snap = committer.ReadSnapshot();
        const nlohmann::json parsed = nlohmann::json::parse(snap->Find(graphId)->Document.DataJson);
        EXPECT_EQ(parsed["objects"]["1"]["v"].get<int32_t>(), 10);
        EXPECT_EQ(parsed["objects"]["2"]["v"].get<int32_t>(), 20);
    }

    // User B now edits object 1: 10 -> 99.
    vy::Proposal editBOnA{};
    editBOnA.Proposer = userB;
    editBOnA.Description = "B overwrites obj 1";
    editBOnA.Ops.push_back(vy::OpSetField
    {
        .Asset = graphId,
        .Object = vy::ObjectId{ 1 },
        .FieldPath = "v",
        .ValueJson = vy::MakeIntJson(99),
    });
    ASSERT_TRUE(committer.Submit(std::move(editBOnA)).Succeeded());

    // User A's next undo must fail with Stale naming User B.
    const vy::CommitResult conflictUndo = committer.Undo(userA);
    EXPECT_EQ(conflictUndo.Status, vy::CommitStatus::Stale);
    ASSERT_FALSE(conflictUndo.StaleObjects.empty());
    EXPECT_EQ(conflictUndo.StaleObjects[0].LastModifiedBy, userB);

    committer.Stop();
}

TEST(CommitterTest, WaitForChangeWakesOnlyOnWatchedObject)
{
    const vy::TypeRegistry registry = MakeTestRegistry();
    vy::Committer committer{ registry, nullptr };
    committer.Start();

    const vy::AssetId graphId = vy::GenerateAssetId();
    const vy::ProposerId user{ .Kind = vy::ProposerKind::User, .Name = "Watcher" };

    vy::Proposal create{};
    create.Proposer = user;
    create.Description = "Create graph";
    create.Ops.push_back(vy::OpCreateAsset
    {
        .Asset = graphId,
        .Type = "committertest.Graph",
        .LogicalPath = "graphs/watch",
        .Name = "WatchGraph",
        .InitialDataJson = R"({"objects":{"1":{"v":0},"2":{"v":0}}})",
    });
    const vy::CommitResult createResult = committer.Submit(std::move(create));
    ASSERT_TRUE(createResult.Succeeded());

    vy::Revision obj1Rev{};
    {
        const vy::SnapshotHandle snap = committer.ReadSnapshot();
        const std::optional<vy::ObjectRevisionInfo> info = snap->RevisionOf(graphId, vy::ObjectId{ 1 });
        obj1Rev = info.has_value() ? info->Rev : vy::Revision{ 0 };
    }

    std::atomic<bool> waiterFinished{ false };
    vy::Revision wokenRev{};

    std::thread waiter([&]()
    {
        const vy::ReadSetEntry watch{ .Asset = graphId, .Object = vy::ObjectId{ 1 }, .ReadRevision = obj1Rev };
        wokenRev = committer.WaitForChange(std::span<const vy::ReadSetEntry>{ &watch, 1 });
        waiterFinished.store(true, std::memory_order_release);
    });

    // Give waiter thread a moment to register.
    std::this_thread::sleep_for(std::chrono::milliseconds(30));

    // Edit object 2: waiter must NOT wake.
    vy::Proposal editObj2{};
    editObj2.Proposer = user;
    editObj2.Description = "Edit unrelated obj 2";
    editObj2.Ops.push_back(vy::OpSetField
    {
        .Asset = graphId,
        .Object = vy::ObjectId{ 2 },
        .FieldPath = "v",
        .ValueJson = vy::MakeIntJson(5),
    });
    ASSERT_TRUE(committer.Submit(std::move(editObj2)).Succeeded());

    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    EXPECT_FALSE(waiterFinished.load(std::memory_order_acquire));

    // Edit object 1: waiter MUST wake immediately with this revision.
    vy::Proposal editObj1{};
    editObj1.Proposer = user;
    editObj1.Description = "Edit watched obj 1";
    editObj1.Ops.push_back(vy::OpSetField
    {
        .Asset = graphId,
        .Object = vy::ObjectId{ 1 },
        .FieldPath = "v",
        .ValueJson = vy::MakeIntJson(9),
    });
    const vy::CommitResult editObj1Result = committer.Submit(std::move(editObj1));
    ASSERT_TRUE(editObj1Result.Succeeded());

    waiter.join();
    EXPECT_TRUE(waiterFinished.load(std::memory_order_acquire));
    EXPECT_EQ(wokenRev, editObj1Result.CommittedRevision);

    committer.Stop();
}
