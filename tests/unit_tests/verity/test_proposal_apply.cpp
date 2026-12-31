#include "verity/ProposalApply.hpp"
#include "reflect/Describe.hpp"
#include "reflect/SchemaHash.hpp"
#include "verity/AssetFile.hpp"
#include "verity/AssetHeader.hpp"
#include "verity/Proposal.hpp"
#include "verity/Snapshot.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include "verity/VerityResult.hpp"
#include <gtest/gtest.h>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace applytest
{
struct Target
{
    int32_t Value{ 0 };
};

struct Settings
{
    float Extent{ 1.0f };
};

struct Layer
{
    double Weight{ 0.5 };
};

struct Doc
{
    std::string Label;
    int32_t Count{ 1 };
    applytest::Settings Settings;
    std::vector<applytest::Layer> Layers;
    std::optional<std::string> Note;
    vy::Ref<Target> TargetRef;
};
} // namespace applytest

namespace foundation::reflect
{
template<>
struct Describe<applytest::Target>
{
    using T = applytest::Target;

    static constexpr std::string_view Name = "applytest.Target";
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>{ "Value", &T::Value },
    };
};

template<>
struct Describe<applytest::Settings>
{
    using T = applytest::Settings;

    static constexpr std::string_view Name = "applytest.Settings";
    static constexpr std::tuple Fields
    {
        Field<T, float>{ "Extent", &T::Extent, FieldMetadata{ .Range = FieldRange{ 0.0, 100.0 } } },
    };
};

template<>
struct Describe<applytest::Layer>
{
    using T = applytest::Layer;

    static constexpr std::string_view Name = "applytest.Layer";
    static constexpr std::tuple Fields
    {
        Field<T, double>{ "Weight", &T::Weight, FieldMetadata{ .Range = FieldRange{ 0.0, 1.0 } } },
    };
};

template<>
struct Describe<applytest::Doc>
{
    using T = applytest::Doc;

    static constexpr std::string_view Name = "applytest.Doc";
    static constexpr std::tuple Fields
    {
        Field<T, std::string>{ "Label", &T::Label },
        Field<T, int32_t>{ "Count", &T::Count, FieldMetadata{ .Range = FieldRange{ 1.0, 10.0 } } },
        Field<T, applytest::Settings>{ "Settings", &T::Settings },
        Field<T, std::vector<applytest::Layer>>{ "Layers", &T::Layers },
        Field<T, std::optional<std::string>>{ "Note", &T::Note },
        Field<T, vy::Ref<applytest::Target>>{ "TargetRef", &T::TargetRef },
    };
};
} // namespace foundation::reflect

namespace
{
vy::AssetId MakeId(uint64_t low)
{
    vy::AssetId id;
    id.High = 0x1000;
    id.Low = low;
    return id;
}

vy::ProposerId MakeProposer(std::string name)
{
    return vy::ProposerId{ vy::ProposerKind::User, std::move(name) };
}

vy::TypeRegistry MakeRegistry()
{
    vy::TypeRegistry registry;

    vy::TypeRegistrationSpec targetSpec;
    targetSpec.Name = "applytest.Target";
    targetSpec.ShortType = "tgt";
    targetSpec.SchemaVersion = 1;
    targetSpec.Storage = vy::StorageKind::Leaf;
    const auto targetRes =
        registry.Register<applytest::Target, foundation::reflect::SchemaHash<applytest::Target>()>(
            std::move(targetSpec));
    EXPECT_TRUE(targetRes.Succeeded()) << targetRes.Message;

    vy::TypeRegistrationSpec docSpec;
    docSpec.Name = "applytest.Doc";
    docSpec.ShortType = "doc";
    docSpec.SchemaVersion = 1;
    docSpec.Storage = vy::StorageKind::Leaf;
    const auto docRes =
        registry.Register<applytest::Doc, foundation::reflect::SchemaHash<applytest::Doc>()>(
            std::move(docSpec));
    EXPECT_TRUE(docRes.Succeeded()) << docRes.Message;

    vy::TypeRegistrationSpec graphSpec;
    graphSpec.Name = "applytest.Graph";
    graphSpec.ShortType = "graph";
    graphSpec.SchemaVersion = 1;
    graphSpec.Storage = vy::StorageKind::Leaf;
    const auto graphRes = registry.RegisterObjectType(std::move(graphSpec));
    EXPECT_TRUE(graphRes.Succeeded()) << graphRes.Message;

    vy::TypeRegistrationSpec folderSpec;
    folderSpec.Name = "applytest.Folder";
    folderSpec.ShortType = "fld";
    folderSpec.SchemaVersion = 1;
    folderSpec.Storage = vy::StorageKind::Container;
    const auto folderRes = registry.RegisterObjectType(std::move(folderSpec));
    EXPECT_TRUE(folderRes.Succeeded()) << folderRes.Message;

    registry.Freeze();
    return registry;
}

// Frees AssetSnapshot pointers owned by NextSnapshot that were not in base.
struct OwnedApplyResult
{
    vy::ApplyProposalOutput Output;
    std::vector<const vy::AssetSnapshot*> ToDelete;

    OwnedApplyResult(const vy::Snapshot& base, vy::ApplyProposalOutput out)
        : Output(std::move(out))
    {
        if (Output.Succeeded && Output.NextSnapshot != nullptr)
        {
            for (const auto& [id, ptr] : Output.NextSnapshot->Assets)
            {
                if (base.Find(id) != ptr)
                {
                    ToDelete.push_back(ptr);
                }
            }
        }
    }

    ~OwnedApplyResult()
    {
        for (const vy::AssetSnapshot* ptr : ToDelete)
        {
            delete ptr;
        }
    }

    OwnedApplyResult(const OwnedApplyResult&) = delete;
    OwnedApplyResult& operator=(const OwnedApplyResult&) = delete;
    OwnedApplyResult(OwnedApplyResult&&) noexcept = default;
    OwnedApplyResult& operator=(OwnedApplyResult&&) noexcept = default;
};

OwnedApplyResult RunApply(const vy::Snapshot& base,
                          const vy::Proposal& proposal,
                          vy::Revision rev,
                          const vy::TypeRegistry& registry)
{
    return OwnedApplyResult{
        base,
        vy::ApplyAndValidateProposal(base, proposal, rev, registry, nullptr),
    };
}

bool HasDiagnosticCode(const std::vector<vy::VerityDiagnostic>& diagnostics, vy::VerityCode code)
{
    for (const vy::VerityDiagnostic& d : diagnostics)
    {
        if (d.Code == code)
        {
            return true;
        }
    }

    return false;
}

std::unique_ptr<vy::AssetSnapshot> MakeGraphAsset(vy::AssetId id,
                                                  std::string logical_path,
                                                  std::string name,
                                                  std::string data_json,
                                                  bool read_only)
{
    auto snap = std::make_unique<vy::AssetSnapshot>();
    snap->Document.Header.FormatVersion = 1;
    snap->Document.Header.Type = "applytest.Graph";
    snap->Document.Header.SchemaVersion = 1;
    snap->Document.Header.Id = id;
    snap->Document.Header.Name = std::move(name);
    snap->Document.DataJson = std::move(data_json);
    snap->Document.ReadOnly = read_only;
    snap->LogicalPath = std::move(logical_path);
    snap->DiskPath = snap->LogicalPath;
    const vy::AssetWriteResult written = vy::WriteAssetDocument(snap->Document);
    EXPECT_TRUE(written.Succeeded());
    snap->CanonicalJson = written.JsonText;
    snap->ContentHash = vy::HashCanonicalJson(snap->CanonicalJson);
    snap->AssetRevision = vy::Revision{ 1 };
    snap->LastModifiedBy = MakeProposer("seed");
    return snap;
}
} // namespace

TEST(ProposalApplyTest, CreateAndDeleteAssetWithObjectRevisionsAndInverse)
{
    const vy::TypeRegistry registry = MakeRegistry();
    vy::Snapshot emptyBase;
    const vy::AssetId graphId = MakeId(1);

    vy::Proposal createProp;
    createProp.Proposer = MakeProposer("alice");
    createProp.Ops.push_back(vy::OpCreateAsset{
        graphId,
        "applytest.Graph",
        "world/graphs/main",
        "Main Graph",
        R"({"objects":{"10":{"kind":"add"},"20":{"kind":"mul"}}})",
        { "world", "core" },
        std::nullopt,
    });

    OwnedApplyResult created = RunApply(emptyBase, createProp, vy::Revision{ 1 }, registry);
    ASSERT_TRUE(created.Output.Succeeded);
    ASSERT_NE(created.Output.NextSnapshot, nullptr);
    EXPECT_TRUE(created.Output.ReplacedAssets.empty());
    ASSERT_EQ(created.Output.ModifiedAssets.size(), 1u);
    EXPECT_EQ(created.Output.ModifiedAssets[0], graphId);
    EXPECT_EQ(emptyBase.AssetCount(), 0);

    const vy::AssetSnapshot* asset = created.Output.NextSnapshot->Find(graphId);
    ASSERT_NE(asset, nullptr);
    EXPECT_EQ(asset->LogicalPath, "world/graphs/main");
    EXPECT_NE(asset->DiskPath.find("main-graph"), std::string::npos);
    EXPECT_NE(asset->DiskPath.find(".graph.vy.json"), std::string::npos);
    ASSERT_TRUE(asset->FindObjectRevision(vy::ObjectId{ 10 }).has_value());
    ASSERT_TRUE(asset->FindObjectRevision(vy::ObjectId{ 20 }).has_value());
    EXPECT_EQ(asset->FindObjectRevision(vy::ObjectId{ 10 })->Rev, vy::Revision{ 1 });

    // Undo create via InverseOp (OpDeleteAsset).
    vy::Proposal undoCreate;
    undoCreate.Proposer = MakeProposer("alice");
    undoCreate.Ops.push_back(created.Output.Mutations.back().InverseOp);

    OwnedApplyResult undone = RunApply(*created.Output.NextSnapshot, undoCreate, vy::Revision{ 2 }, registry);
    ASSERT_TRUE(undone.Output.Succeeded);
    EXPECT_EQ(undone.Output.NextSnapshot->AssetCount(), 0);
    ASSERT_EQ(undone.Output.ReplacedAssets.size(), 1u);
    EXPECT_EQ(undone.Output.ReplacedAssets[0], asset);
    ASSERT_EQ(undone.Output.DeletedAssets.size(), 1u);
    EXPECT_EQ(undone.Output.DeletedAssets[0], graphId);

    // Redo create via delete's InverseOp (OpCreateAsset).
    vy::Proposal redoCreate;
    redoCreate.Proposer = MakeProposer("alice");
    redoCreate.Ops.push_back(undone.Output.Mutations.back().InverseOp);

    OwnedApplyResult redone = RunApply(*undone.Output.NextSnapshot, redoCreate, vy::Revision{ 3 }, registry);
    ASSERT_TRUE(redone.Output.Succeeded);
    const vy::AssetSnapshot* restored = redone.Output.NextSnapshot->Find(graphId);
    ASSERT_NE(restored, nullptr);
    EXPECT_EQ(restored->CanonicalJson, asset->CanonicalJson);
}

TEST(ProposalApplyTest, AllMutationOpsAndInverseRestoreCanonicalJson)
{
    const vy::TypeRegistry registry = MakeRegistry();
    const vy::AssetId graphId = MakeId(10);
    const vy::AssetId protoId = MakeId(11);

    auto baseProto = MakeGraphAsset(protoId, "world/proto", "Proto", R"({})", false);
    auto baseGraph = MakeGraphAsset(
        graphId,
        "world/graph",
        "Graph",
        R"({"Settings":{"Extent":10},"Layers":[{"Weight":0.25},{"Weight":0.5}],"Seq":[1,2],"Opt":"hi","Var":{"index":0,"value":"a"},"objects":{"1":{"x":1}}})",
        false);
    const std::string originalCanonical = baseGraph->CanonicalJson;

    vy::Snapshot base;
    base.Assets[protoId] = baseProto.get();
    base.Assets[graphId] = baseGraph.get();

    vy::Proposal prop;
    prop.Proposer = MakeProposer("bob");
    prop.Ops.push_back(vy::OpSetField{ graphId, vy::ObjectId{ 0 }, "Settings.Extent", "42" });
    prop.Ops.push_back(vy::OpSetField{ graphId, vy::ObjectId{ 0 }, "Layers[1].Weight", "0.75" });
    prop.Ops.push_back(vy::OpSetField{ graphId, vy::ObjectId{ 0 }, "Extra", "true" });
    prop.Ops.push_back(vy::OpSetField{ graphId, vy::ObjectId{ 0 }, "$name", vy::MakeStringJson("Renamed") });
    prop.Ops.push_back(vy::OpSetField{ graphId, vy::ObjectId{ 0 }, "$tags", R"(["alpha","beta"])" });
    prop.Ops.push_back(vy::OpSetField{ graphId, vy::ObjectId{ 0 }, "$sortKey", vy::MakeStringJson("010") });
    prop.Ops.push_back(vy::OpAddObject{ graphId, vy::ObjectId{ 2 }, R"({"x":99})" });
    prop.Ops.push_back(vy::OpRemoveObject{ graphId, vy::ObjectId{ 1 } });
    prop.Ops.push_back(vy::OpResizeSequence{ graphId, vy::ObjectId{ 0 }, "Seq", 4 });
    prop.Ops.push_back(vy::OpResetOptional{ graphId, vy::ObjectId{ 0 }, "Opt" });
    prop.Ops.push_back(vy::OpEmplaceOptional{ graphId, vy::ObjectId{ 0 }, "Opt", vy::MakeStringJson("bye") });
    prop.Ops.push_back(vy::OpSetVariantIndex{ graphId, vy::ObjectId{ 0 }, "Var", 2, vy::MakeStringJson("z") });
    prop.Ops.push_back(vy::OpMoveAsset{ graphId, "world/moved/graph" });
    prop.Ops.push_back(vy::OpSetPrototype{ graphId, protoId });

    OwnedApplyResult applied = RunApply(base, prop, vy::Revision{ 2 }, registry);
    ASSERT_TRUE(applied.Output.Succeeded);
    ASSERT_EQ(applied.Output.ReplacedAssets.size(), 1u);
    EXPECT_EQ(applied.Output.ReplacedAssets[0], baseGraph.get());

    const vy::AssetSnapshot* updated = applied.Output.NextSnapshot->Find(graphId);
    ASSERT_NE(updated, nullptr);
    EXPECT_EQ(updated->LogicalPath, "world/moved/graph");
    EXPECT_EQ(updated->Document.Header.Name, "Renamed");
    EXPECT_EQ(updated->Document.Header.SortKey, "010");
    EXPECT_EQ(updated->Document.Header.Prototype, protoId);
    EXPECT_EQ(updated->Document.Header.Tags.size(), 2u);

    // Tombstone for removed object 1 must remain in ObjectRevisions.
    const auto tomb = updated->FindObjectRevision(vy::ObjectId{ 1 });
    ASSERT_TRUE(tomb.has_value());
    EXPECT_EQ(tomb->Rev, vy::Revision{ 2 });

    // Base snapshot must remain untouched.
    EXPECT_EQ(base.Find(graphId)->CanonicalJson, originalCanonical);

    // Apply all InverseOps in reverse order and confirm byte-identical CanonicalJson.
    vy::Proposal undoProp;
    undoProp.Proposer = MakeProposer("bob");

    for (auto it = applied.Output.Mutations.rbegin(); it != applied.Output.Mutations.rend(); ++it)
    {
        undoProp.Ops.push_back(it->InverseOp);
    }

    OwnedApplyResult undone = RunApply(*applied.Output.NextSnapshot, undoProp, vy::Revision{ 3 }, registry);
    ASSERT_TRUE(undone.Output.Succeeded);

    const vy::AssetSnapshot* reverted = undone.Output.NextSnapshot->Find(graphId);
    ASSERT_NE(reverted, nullptr);
    EXPECT_EQ(reverted->CanonicalJson, originalCanonical);
    EXPECT_EQ(reverted->LogicalPath, "world/graph");
}

TEST(ProposalApplyTest, PostStateValidationRejectsInvalidRangeAndMissingRefAndPrototypeCycle)
{
    const vy::TypeRegistry registry = MakeRegistry();
    const vy::AssetId docId = MakeId(20);
    const vy::AssetId docId2 = MakeId(21);

    auto baseDoc = std::make_unique<vy::AssetSnapshot>();
    baseDoc->Document.Header.FormatVersion = 1;
    baseDoc->Document.Header.Type = "applytest.Doc";
    baseDoc->Document.Header.SchemaVersion = 1;
    baseDoc->Document.Header.Id = docId;
    baseDoc->Document.Header.Name = "Doc";
    baseDoc->Document.DataJson = R"({"Count":2,"Label":"ok","Layers":[],"Settings":{"Extent":5.0}})";
    baseDoc->LogicalPath = "docs/a";
    baseDoc->DiskPath = "docs/a.doc.vy.json";
    ASSERT_TRUE(vy::WriteAssetDocument(baseDoc->Document).Succeeded());

    auto baseDoc2 = std::make_unique<vy::AssetSnapshot>();
    baseDoc2->Document.Header.FormatVersion = 1;
    baseDoc2->Document.Header.Type = "applytest.Doc";
    baseDoc2->Document.Header.SchemaVersion = 1;
    baseDoc2->Document.Header.Id = docId2;
    baseDoc2->Document.Header.Name = "Doc2";
    baseDoc2->Document.Header.Prototype = docId;
    baseDoc2->Document.DataJson = R"({"Count":2,"Label":"ok","Layers":[],"Settings":{"Extent":5.0}})";
    baseDoc2->LogicalPath = "docs/b";
    baseDoc2->DiskPath = "docs/b.doc.vy.json";
    ASSERT_TRUE(vy::WriteAssetDocument(baseDoc2->Document).Succeeded());

    vy::Snapshot base;
    base.Assets[docId] = baseDoc.get();
    base.Assets[docId2] = baseDoc2.get();

    // 1. Out-of-range typed field
    {
        vy::Proposal prop;
        prop.Proposer = MakeProposer("carol");
        prop.Ops.push_back(vy::OpSetField{ docId, vy::ObjectId{ 0 }, "Settings.Extent", "999.0" });

        OwnedApplyResult res = RunApply(base, prop, vy::Revision{ 2 }, registry);
        EXPECT_FALSE(res.Output.Succeeded);
        EXPECT_EQ(res.Output.NextSnapshot, nullptr);
        EXPECT_TRUE(HasDiagnosticCode(res.Output.Diagnostics, vy::VerityCode::FieldOutOfRange));
    }

    // 2. Missing ref target
    {
        vy::Proposal prop;
        prop.Proposer = MakeProposer("carol");
        prop.Ops.push_back(vy::OpSetField{
            docId,
            vy::ObjectId{ 0 },
            "TargetRef",
            R"({"ref":{"id":")" + MakeId(999).ToUuidString() + R"("}})",
        });

        OwnedApplyResult res = RunApply(base, prop, vy::Revision{ 2 }, registry);
        EXPECT_FALSE(res.Output.Succeeded);
        EXPECT_TRUE(HasDiagnosticCode(res.Output.Diagnostics, vy::VerityCode::MissingRefTarget));
    }

    // 3. Prototype cycle (docId -> docId2 -> docId)
    {
        vy::Proposal prop;
        prop.Proposer = MakeProposer("carol");
        prop.Ops.push_back(vy::OpSetPrototype{ docId, docId2 });

        OwnedApplyResult res = RunApply(base, prop, vy::Revision{ 2 }, registry);
        EXPECT_FALSE(res.Output.Succeeded);
        EXPECT_TRUE(HasDiagnosticCode(res.Output.Diagnostics, vy::VerityCode::PrototypeCycle));
    }
}

TEST(ProposalApplyTest, ReadOnlyAssetRefusesEditsMovesAndDeletes)
{
    const vy::TypeRegistry registry = MakeRegistry();
    const vy::AssetId roId = MakeId(30);
    auto roAsset = MakeGraphAsset(roId, "ro/asset", "RO", R"({"x":1})", true);

    vy::Snapshot base;
    base.Assets[roId] = roAsset.get();

    {
        vy::Proposal prop;
        prop.Proposer = MakeProposer("dave");
        prop.Ops.push_back(vy::OpSetField{ roId, vy::ObjectId{ 0 }, "x", "2" });

        OwnedApplyResult res = RunApply(base, prop, vy::Revision{ 2 }, registry);
        EXPECT_FALSE(res.Output.Succeeded);
        EXPECT_TRUE(HasDiagnosticCode(res.Output.Diagnostics, vy::VerityCode::AssetReadOnly));
    }

    {
        vy::Proposal prop;
        prop.Proposer = MakeProposer("dave");
        prop.Ops.push_back(vy::OpMoveAsset{ roId, "ro/moved" });

        OwnedApplyResult res = RunApply(base, prop, vy::Revision{ 2 }, registry);
        EXPECT_FALSE(res.Output.Succeeded);
        EXPECT_TRUE(HasDiagnosticCode(res.Output.Diagnostics, vy::VerityCode::AssetReadOnly));
    }

    {
        vy::Proposal prop;
        prop.Proposer = MakeProposer("dave");
        prop.Ops.push_back(vy::OpDeleteAsset{ roId });

        OwnedApplyResult res = RunApply(base, prop, vy::Revision{ 2 }, registry);
        EXPECT_FALSE(res.Output.Succeeded);
        EXPECT_TRUE(HasDiagnosticCode(res.Output.Diagnostics, vy::VerityCode::AssetReadOnly));
    }
}

TEST(ProposalApplyTest, PathOnlyRefIsRepairedInCommittedJsonWithWarning)
{
    const vy::TypeRegistry registry = MakeRegistry();
    const vy::AssetId targetId = MakeId(40);
    const vy::AssetId docId = MakeId(41);

    auto targetAsset = std::make_unique<vy::AssetSnapshot>();
    targetAsset->Document.Header.FormatVersion = 1;
    targetAsset->Document.Header.Type = "applytest.Target";
    targetAsset->Document.Header.SchemaVersion = 1;
    targetAsset->Document.Header.Id = targetId;
    targetAsset->Document.Header.Name = "Target";
    targetAsset->Document.DataJson = R"({"Value":7})";
    targetAsset->LogicalPath = "targets/main";
    targetAsset->DiskPath = "targets/main.tgt.vy.json";

    auto docAsset = std::make_unique<vy::AssetSnapshot>();
    docAsset->Document.Header.FormatVersion = 1;
    docAsset->Document.Header.Type = "applytest.Doc";
    docAsset->Document.Header.SchemaVersion = 1;
    docAsset->Document.Header.Id = docId;
    docAsset->Document.Header.Name = "Doc";
    docAsset->Document.DataJson = R"({"Count":1,"Label":"x","Layers":[],"Settings":{"Extent":1.0}})";
    docAsset->LogicalPath = "docs/main";
    docAsset->DiskPath = "docs/main.doc.vy.json";

    vy::Snapshot base;
    base.Assets[targetId] = targetAsset.get();
    base.Assets[docId] = docAsset.get();

    vy::Proposal prop;
    prop.Proposer = MakeProposer("eve");
    prop.Ops.push_back(vy::OpSetField{
        docId,
        vy::ObjectId{ 0 },
        "TargetRef",
        R"({"ref":{"path":"targets/main"}})",
    });

    OwnedApplyResult res = RunApply(base, prop, vy::Revision{ 2 }, registry);
    ASSERT_TRUE(res.Output.Succeeded);
    EXPECT_TRUE(HasDiagnosticCode(res.Output.Diagnostics, vy::VerityCode::PathOnlyRefRepaired));

    const vy::AssetSnapshot* committedDoc = res.Output.NextSnapshot->Find(docId);
    ASSERT_NE(committedDoc, nullptr);
    EXPECT_NE(committedDoc->CanonicalJson.find(targetId.ToUuidString()), std::string::npos);
    EXPECT_NE(committedDoc->Document.DataJson.find(R"("ref":{"id":")" + targetId.ToUuidString() + R"(")"),
              std::string::npos);
}

TEST(ProposalApplyTest, DeleteThenUndoPreservesContainerIdSortKeyAndLinks)
{
    const vy::TypeRegistry registry = MakeRegistry();
    vy::Snapshot emptyBase;
    const vy::AssetId containerId = MakeId(50);
    const vy::AssetId assetId = MakeId(51);
    const vy::AssetId linkTargetId = MakeId(52);

    vy::Proposal createProp;
    createProp.Proposer = MakeProposer("frank");
    createProp.Ops.push_back(vy::OpCreateAsset{
        .Asset = containerId,
        .Type = "applytest.Folder",
        .LogicalPath = "world/graphs",
        .Name = "Graphs Folder",
        .InitialDataJson = R"({})",
        .Tags = {},
        .Prototype = std::nullopt,
    });
    createProp.Ops.push_back(vy::OpCreateAsset{
        .Asset = linkTargetId,
        .Type = "applytest.Target",
        .LogicalPath = "world/targets/a",
        .Name = "Target A",
        .InitialDataJson = R"({"Value":1})",
        .Tags = {},
        .Prototype = std::nullopt,
    });
    createProp.Ops.push_back(vy::OpCreateAsset{
        .Asset = assetId,
        .Type = "applytest.Graph",
        .LogicalPath = "world/graphs/linked",
        .Name = "Linked Graph",
        .InitialDataJson = R"({"objects":{"1":{"k":"v"}}})",
        .Tags = { "scene", "linked" },
        .Prototype = std::nullopt,
        .ContainerId = containerId,
        .SortKey = "0042",
        .Links = {
            vy::AssetLinkEntry{
                .Key = "ref_a",
                .Id = linkTargetId,
                .PathHint = "world/targets/a",
            },
        },
    });

    OwnedApplyResult created = RunApply(emptyBase, createProp, vy::Revision{ 1 }, registry);
    ASSERT_TRUE(created.Output.Succeeded);
    const vy::AssetSnapshot* original = created.Output.NextSnapshot->Find(assetId);
    ASSERT_NE(original, nullptr);
    ASSERT_EQ(original->Document.Header.ContainerId, containerId);
    ASSERT_EQ(original->Document.Header.SortKey, "0042");
    ASSERT_EQ(original->Document.Links.size(), 1u);
    const std::string canonicalBeforeDelete = original->CanonicalJson;

    vy::Proposal deleteProp;
    deleteProp.Proposer = MakeProposer("frank");
    deleteProp.Ops.push_back(vy::OpDeleteAsset{ assetId });

    OwnedApplyResult deleted = RunApply(*created.Output.NextSnapshot, deleteProp, vy::Revision{ 2 }, registry);
    ASSERT_TRUE(deleted.Output.Succeeded);
    ASSERT_EQ(deleted.Output.NextSnapshot->Find(assetId), nullptr);
    ASSERT_EQ(deleted.Output.Mutations.size(), 1u);

    vy::Proposal undoDeleteProp;
    undoDeleteProp.Proposer = MakeProposer("frank");
    undoDeleteProp.Ops.push_back(deleted.Output.Mutations.back().InverseOp);

    OwnedApplyResult restored = RunApply(*deleted.Output.NextSnapshot, undoDeleteProp, vy::Revision{ 3 }, registry);
    ASSERT_TRUE(restored.Output.Succeeded);
    const vy::AssetSnapshot* afterUndo = restored.Output.NextSnapshot->Find(assetId);
    ASSERT_NE(afterUndo, nullptr);
    EXPECT_EQ(afterUndo->Document.Header.ContainerId, containerId);
    EXPECT_EQ(afterUndo->Document.Header.SortKey, "0042");
    ASSERT_EQ(afterUndo->Document.Links.size(), 1u);
    EXPECT_EQ(afterUndo->Document.Links[0].Key, "ref_a");
    EXPECT_EQ(afterUndo->Document.Links[0].Id, linkTargetId);
    EXPECT_EQ(afterUndo->Document.Links[0].PathHint, "world/targets/a");
    EXPECT_EQ(afterUndo->CanonicalJson, canonicalBeforeDelete);
}
