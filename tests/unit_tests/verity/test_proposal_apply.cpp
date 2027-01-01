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
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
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

struct AltOne
{
    int32_t Strength{ 1 };
};

struct AltTwo
{
    double Power{ 2.0 };
};

struct Inner
{
    int32_t Score{ 7 };
    std::string Tag{ "def" };
};

struct RichTyped
{
    std::vector<Inner> Parts;
    std::optional<Inner> Extra;
    std::variant<AltOne, AltTwo> Form{ AltOne{} };
};

struct RangeAsset
{
    int32_t Min{ 0 };
    int32_t Max{ 100 };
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

template<>
struct Describe<applytest::AltOne>
{
    using T = applytest::AltOne;

    static constexpr std::string_view Name = "rt.AltOne";
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>{ "Strength", &T::Strength },
    };
};

template<>
struct Describe<applytest::AltTwo>
{
    using T = applytest::AltTwo;

    static constexpr std::string_view Name = "rt.AltTwo";
    static constexpr std::tuple Fields
    {
        Field<T, double>{ "Power", &T::Power },
    };
};

template<>
struct Describe<applytest::Inner>
{
    using T = applytest::Inner;

    static constexpr std::string_view Name = "applytest.Inner";
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>{ "Score", &T::Score },
        Field<T, std::string>{ "Tag", &T::Tag },
    };
};

template<>
struct Describe<applytest::RichTyped>
{
    using T = applytest::RichTyped;

    static constexpr std::string_view Name = "applytest.RichTyped";
    static constexpr std::tuple Fields
    {
        Field<T, std::vector<applytest::Inner>>{ "Parts", &T::Parts },
        Field<T, std::optional<applytest::Inner>>{ "Extra", &T::Extra },
        Field<T, std::variant<applytest::AltOne, applytest::AltTwo>>{ "Form", &T::Form },
    };
};

template<>
struct Describe<applytest::RangeAsset>
{
    using T = applytest::RangeAsset;

    static constexpr std::string_view Name = "applytest.RangeAsset";
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>{ "Min", &T::Min },
        Field<T, int32_t>{ "Max", &T::Max },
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

    vy::TypeRegistrationSpec richSpec;
    richSpec.Name = "applytest.RichTyped";
    richSpec.ShortType = "rt";
    richSpec.SchemaVersion = 1;
    richSpec.Storage = vy::StorageKind::Leaf;
    richSpec.AllowPrototype = true;
    const auto richRes =
        registry.Register<applytest::RichTyped, foundation::reflect::SchemaHash<applytest::RichTyped>()>(
            std::move(richSpec));
    EXPECT_TRUE(richRes.Succeeded()) << richRes.Message;

    vy::TypeRegistrationSpec rangeSpec;
    rangeSpec.Name = "applytest.RangeAsset";
    rangeSpec.ShortType = "rng";
    rangeSpec.SchemaVersion = 1;
    rangeSpec.Storage = vy::StorageKind::Leaf;
    rangeSpec.AllowPrototype = true;
    rangeSpec.Validator = [](const void* value, std::vector<vy::VerityDiagnostic>& diagnostics)
    {
        const auto& range = *static_cast<const applytest::RangeAsset*>(value);

        if (range.Min > range.Max)
        {
            vy::VerityDiagnostic diag;
            diag.Severity = vy::DiagnosticSeverity::Error;
            diag.Code = vy::VerityCode::FieldOutOfRange;
            diag.Path = "Min";
            diag.Message = "Min must not exceed Max.";
            diagnostics.push_back(std::move(diag));
        }
    };
    const auto rangeRes =
        registry.Register<applytest::RangeAsset, foundation::reflect::SchemaHash<applytest::RangeAsset>()>(
            std::move(rangeSpec));
    EXPECT_TRUE(rangeRes.Succeeded()) << rangeRes.Message;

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
    const vy::AssetId protoParentId = MakeId(11);
    const vy::AssetId protoChildId = MakeId(12);

    auto protoParent = std::make_unique<vy::AssetSnapshot>();
    protoParent->Document.Header.SchemaVersion = 1;
    protoParent->Document.Header.Type = "applytest.RangeAsset";
    protoParent->Document.Header.Id = protoParentId;
    protoParent->Document.Header.Name = "ProtoParent";
    protoParent->Document.DataJson = R"({"Max":100,"Min":0})";
    protoParent->LogicalPath = "world/proto_parent";
    protoParent->DiskPath = "world/proto_parent.rng.vy";
    auto parentW = vy::WriteAssetDocument(protoParent->Document);
    ASSERT_TRUE(parentW.Succeeded());
    protoParent->CanonicalJson = parentW.JsonText;

    auto protoChild = std::make_unique<vy::AssetSnapshot>();
    protoChild->Document.Header.SchemaVersion = 1;
    protoChild->Document.Header.Type = "applytest.RangeAsset";
    protoChild->Document.Header.Id = protoChildId;
    protoChild->Document.Header.Name = "ProtoChild";
    protoChild->Document.DataJson = R"({"Max":50,"Min":0})";
    protoChild->LogicalPath = "world/proto_child";
    protoChild->DiskPath = "world/proto_child.rng.vy";
    auto childW = vy::WriteAssetDocument(protoChild->Document);
    ASSERT_TRUE(childW.Succeeded());
    protoChild->CanonicalJson = childW.JsonText;
    const std::string originalChildCanonical = protoChild->CanonicalJson;

    auto baseGraph = MakeGraphAsset(
        graphId,
        "world/graph",
        "Graph",
        R"({"Settings":{"Extent":10},"Layers":[{"Weight":0.25},{"Weight":0.5}],"Seq":[1,2],"Opt":"hi","Var":{"index":0,"value":"a"},"objects":{"1":{"x":1}}})",
        false);
    const std::string originalCanonical = baseGraph->CanonicalJson;

    vy::Snapshot base;
    base.Assets[protoParentId] = protoParent.get();
    base.Assets[protoChildId] = protoChild.get();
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
    prop.Ops.push_back(vy::OpSetPrototype{ protoChildId, protoParentId });

    OwnedApplyResult applied = RunApply(base, prop, vy::Revision{ 2 }, registry);
    ASSERT_TRUE(applied.Output.Succeeded);
    ASSERT_EQ(applied.Output.ReplacedAssets.size(), 2u);

    const vy::AssetSnapshot* updated = applied.Output.NextSnapshot->Find(graphId);
    ASSERT_NE(updated, nullptr);
    EXPECT_EQ(updated->LogicalPath, "world/moved/graph");
    EXPECT_EQ(updated->Document.Header.Name, "Renamed");
    EXPECT_EQ(updated->Document.Header.SortKey, "010");
    EXPECT_EQ(updated->Document.Header.Tags.size(), 2u);

    const vy::AssetSnapshot* updatedChild = applied.Output.NextSnapshot->Find(protoChildId);
    ASSERT_NE(updatedChild, nullptr);
    EXPECT_EQ(updatedChild->Document.Header.Prototype, protoParentId);

    // Tombstone for removed object 1 must remain in ObjectRevisions.
    const auto tomb = updated->FindObjectRevision(vy::ObjectId{ 1 });
    ASSERT_TRUE(tomb.has_value());
    EXPECT_EQ(tomb->Rev, vy::Revision{ 2 });

    // Base snapshot must remain untouched.
    EXPECT_EQ(base.Find(graphId)->CanonicalJson, originalCanonical);
    EXPECT_EQ(base.Find(protoChildId)->CanonicalJson, originalChildCanonical);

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

    const vy::AssetSnapshot* revertedChild = undone.Output.NextSnapshot->Find(protoChildId);
    ASSERT_NE(revertedChild, nullptr);
    EXPECT_EQ(revertedChild->CanonicalJson, originalChildCanonical);
    EXPECT_FALSE(revertedChild->Document.Header.Prototype.has_value());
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

TEST(ProposalApplyTest, TypedDefaultsForVariantSequenceAndOptionalIncludingAbsentFields)
{
    const vy::TypeRegistry registry = MakeRegistry();
    const vy::AssetId richId = MakeId(60);

    auto rich = std::make_unique<vy::AssetSnapshot>();
    rich->Document.Header.FormatVersion = 1;
    rich->Document.Header.Type = "applytest.RichTyped";
    rich->Document.Header.SchemaVersion = 1;
    rich->Document.Header.Id = richId;
    rich->Document.Header.Name = "Rich";
    rich->Document.DataJson = R"({"Form":{"$type":"rt.AltOne","Strength":1},"Parts":[]})";
    rich->LogicalPath = "typed/rich";
    rich->DiskPath = "typed/rich.rt.vy.json";
    ASSERT_TRUE(vy::WriteAssetDocument(rich->Document).Succeeded());

    vy::Snapshot base;
    base.Assets[richId] = rich.get();

    // Present fields: switch variant AltOne -> AltTwo, grow sequence, emplace optional
    vy::Proposal prop;
    prop.Proposer = MakeProposer("grace");
    prop.Ops.push_back(vy::OpSetVariantIndex{ richId, vy::ObjectId{ 0 }, "Form", 1, "" });
    prop.Ops.push_back(vy::OpResizeSequence{ richId, vy::ObjectId{ 0 }, "Parts", 2 });
    prop.Ops.push_back(vy::OpEmplaceOptional{ richId, vy::ObjectId{ 0 }, "Extra", "" });

    OwnedApplyResult applied = RunApply(base, prop, vy::Revision{ 2 }, registry);
    ASSERT_TRUE(applied.Output.Succeeded);

    const vy::AssetSnapshot* updated = applied.Output.NextSnapshot->Find(richId);
    ASSERT_NE(updated, nullptr);
    const nlohmann::json data = nlohmann::json::parse(updated->Document.DataJson);
    EXPECT_EQ(data["Form"]["$type"].get<std::string>(), "rt.AltTwo");
    EXPECT_DOUBLE_EQ(data["Form"]["Power"].get<double>(), 2.0);
    ASSERT_EQ(data["Parts"].size(), 2u);
    EXPECT_EQ(data["Parts"][0]["Score"].get<int32_t>(), 7);
    EXPECT_EQ(data["Parts"][0]["Tag"].get<std::string>(), "def");
    EXPECT_EQ(data["Extra"]["Score"].get<int32_t>(), 7);
    EXPECT_EQ(data["Extra"]["Tag"].get<std::string>(), "def");

    // Absent fields: ResizeSequence on absent Parts and SetVariantIndex on absent Form
    const vy::AssetId sparseId = MakeId(61);
    auto sparse = std::make_unique<vy::AssetSnapshot>();
    sparse->Document.Header.FormatVersion = 1;
    sparse->Document.Header.Type = "applytest.RichTyped";
    sparse->Document.Header.SchemaVersion = 1;
    sparse->Document.Header.Id = sparseId;
    sparse->Document.Header.Name = "Sparse";
    sparse->Document.DataJson = R"({})";
    sparse->LogicalPath = "typed/sparse";
    sparse->DiskPath = "typed/sparse.rt.vy.json";
    ASSERT_TRUE(vy::WriteAssetDocument(sparse->Document).Succeeded());

    vy::Snapshot sparseBase;
    sparseBase.Assets[sparseId] = sparse.get();

    vy::Proposal sparseProp;
    sparseProp.Proposer = MakeProposer("grace");
    sparseProp.Ops.push_back(vy::OpResizeSequence{ sparseId, vy::ObjectId{ 0 }, "Parts", 1 });
    sparseProp.Ops.push_back(vy::OpSetVariantIndex{ sparseId, vy::ObjectId{ 0 }, "Form", 1, "" });

    OwnedApplyResult sparseApplied = RunApply(sparseBase, sparseProp, vy::Revision{ 2 }, registry);
    ASSERT_TRUE(sparseApplied.Output.Succeeded);

    const nlohmann::json sparseData =
        nlohmann::json::parse(sparseApplied.Output.NextSnapshot->Find(sparseId)->Document.DataJson);
    ASSERT_EQ(sparseData["Parts"].size(), 1u);
    EXPECT_EQ(sparseData["Parts"][0]["Score"].get<int32_t>(), 7);
    EXPECT_EQ(sparseData["Form"]["$type"].get<std::string>(), "rt.AltTwo");
    EXPECT_DOUBLE_EQ(sparseData["Form"]["Power"].get<double>(), 2.0);
}

TEST(ProposalApplyTest, UndoCleansAutoCreatedParentsAndAbsentOptionalOverrides)
{
    const vy::TypeRegistry registry = MakeRegistry();
    const vy::AssetId graphId = MakeId(70);
    auto graph = MakeGraphAsset(graphId, "world/clean", "Clean", R"({})", false);

    vy::Snapshot base;
    base.Assets[graphId] = graph.get();

    // 1. OpSetField creating missing parent Extra.B -> undo removes Extra completely
    vy::Proposal setNested;
    setNested.Proposer = MakeProposer("heidi");
    setNested.Ops.push_back(vy::OpSetField{ graphId, vy::ObjectId{ 0 }, "Extra.B", "42" });

    OwnedApplyResult nestedApplied = RunApply(base, setNested, vy::Revision{ 2 }, registry);
    ASSERT_TRUE(nestedApplied.Output.Succeeded);

    vy::Proposal undoNested;
    undoNested.Proposer = MakeProposer("heidi");
    undoNested.Ops.push_back(nestedApplied.Output.Mutations.back().InverseOp);

    OwnedApplyResult nestedUndone =
        RunApply(*nestedApplied.Output.NextSnapshot, undoNested, vy::Revision{ 3 }, registry);
    ASSERT_TRUE(nestedUndone.Output.Succeeded);
    EXPECT_EQ(nestedUndone.Output.NextSnapshot->Find(graphId)->Document.DataJson, "{}");

    // 2. OpEmplaceOptional on absent Extra in prototype child -> undo removes key instead of leaving null
    const vy::AssetId protoId = MakeId(71);
    const vy::AssetId childId = MakeId(72);

    auto proto = std::make_unique<vy::AssetSnapshot>();
    proto->Document.Header.FormatVersion = 1;
    proto->Document.Header.Type = "applytest.RichTyped";
    proto->Document.Header.SchemaVersion = 1;
    proto->Document.Header.Id = protoId;
    proto->Document.Header.Name = "Proto";
    proto->Document.DataJson = R"({"Extra":{"Score":99,"Tag":"base"}})";
    proto->LogicalPath = "typed/proto";
    proto->DiskPath = "typed/proto.rt.vy.json";
    ASSERT_TRUE(vy::WriteAssetDocument(proto->Document).Succeeded());

    auto child = std::make_unique<vy::AssetSnapshot>();
    child->Document.Header.FormatVersion = 1;
    child->Document.Header.Type = "applytest.RichTyped";
    child->Document.Header.SchemaVersion = 1;
    child->Document.Header.Id = childId;
    child->Document.Header.Name = "Child";
    child->Document.Header.Prototype = protoId;
    child->Document.DataJson = R"({})";
    child->LogicalPath = "typed/child";
    child->DiskPath = "typed/child.rt.vy.json";
    ASSERT_TRUE(vy::WriteAssetDocument(child->Document).Succeeded());

    vy::Snapshot protoBase;
    protoBase.Assets[protoId] = proto.get();
    protoBase.Assets[childId] = child.get();

    vy::Proposal emplaceProp;
    emplaceProp.Proposer = MakeProposer("heidi");
    emplaceProp.Ops.push_back(vy::OpEmplaceOptional{ childId, vy::ObjectId{ 0 }, "Extra", "" });

    OwnedApplyResult emplaced = RunApply(protoBase, emplaceProp, vy::Revision{ 2 }, registry);
    ASSERT_TRUE(emplaced.Output.Succeeded);

    vy::Proposal undoEmplace;
    undoEmplace.Proposer = MakeProposer("heidi");
    undoEmplace.Ops.push_back(emplaced.Output.Mutations.back().InverseOp);

    OwnedApplyResult undoneEmplace =
        RunApply(*emplaced.Output.NextSnapshot, undoEmplace, vy::Revision{ 3 }, registry);
    ASSERT_TRUE(undoneEmplace.Output.Succeeded);
    EXPECT_EQ(undoneEmplace.Output.NextSnapshot->Find(childId)->Document.DataJson, "{}");
}

TEST(ProposalApplyTest, ObjectsPathOnObjectZeroAdvancesTargetObjectRevision)
{
    const vy::TypeRegistry registry = MakeRegistry();
    const vy::AssetId graphId = MakeId(80);
    auto graph = MakeGraphAsset(graphId, "world/objrev", "ObjRev", R"({"objects":{"5":{"x":1}}})", false);

    vy::Snapshot base;
    base.Assets[graphId] = graph.get();

    vy::Proposal prop;
    prop.Proposer = MakeProposer("ivan");
    prop.Ops.push_back(vy::OpSetField{ graphId, vy::ObjectId{ 0 }, "objects.5.x", "2" });

    OwnedApplyResult applied = RunApply(base, prop, vy::Revision{ 7 }, registry);
    ASSERT_TRUE(applied.Output.Succeeded);

    const vy::AssetSnapshot* updated = applied.Output.NextSnapshot->Find(graphId);
    ASSERT_NE(updated, nullptr);
    const auto obj5Rev = updated->FindObjectRevision(vy::ObjectId{ 5 });
    ASSERT_TRUE(obj5Rev.has_value());
    EXPECT_EQ(obj5Rev->Rev, vy::Revision{ 7 });
    ASSERT_EQ(applied.Output.Mutations.size(), 1u);
    EXPECT_EQ(applied.Output.Mutations[0].Object, vy::ObjectId{ 5 });
}

TEST(ProposalApplyTest, PrototypeFlattenedValidationAndDependentChildRefusal)
{
    const vy::TypeRegistry registry = MakeRegistry();
    const vy::AssetId baseId = MakeId(90);
    const vy::AssetId childId = MakeId(91);

    auto rangeBase = std::make_unique<vy::AssetSnapshot>();
    rangeBase->Document.Header.FormatVersion = 1;
    rangeBase->Document.Header.Type = "applytest.RangeAsset";
    rangeBase->Document.Header.SchemaVersion = 1;
    rangeBase->Document.Header.Id = baseId;
    rangeBase->Document.Header.Name = "Base";
    rangeBase->Document.DataJson = R"({"Max":1000,"Min":0})";
    rangeBase->LogicalPath = "range/base";
    rangeBase->DiskPath = "range/base.rng.vy.json";
    ASSERT_TRUE(vy::WriteAssetDocument(rangeBase->Document).Succeeded());

    auto rangeChild = std::make_unique<vy::AssetSnapshot>();
    rangeChild->Document.Header.FormatVersion = 1;
    rangeChild->Document.Header.Type = "applytest.RangeAsset";
    rangeChild->Document.Header.SchemaVersion = 1;
    rangeChild->Document.Header.Id = childId;
    rangeChild->Document.Header.Name = "Child";
    rangeChild->Document.Header.Prototype = baseId;
    rangeChild->Document.DataJson = R"({"Min":50})";
    rangeChild->LogicalPath = "range/child";
    rangeChild->DiskPath = "range/child.rng.vy.json";
    ASSERT_TRUE(vy::WriteAssetDocument(rangeChild->Document).Succeeded());

    vy::Snapshot base;
    base.Assets[baseId] = rangeBase.get();
    base.Assets[childId] = rangeChild.get();
    base.RebuildDependentMaps();

    // Child sets Min=500, inheriting base Max=1000 -> valid flattened state (500 <= 1000).
    {
        vy::Proposal prop;
        prop.Proposer = MakeProposer("judy");
        prop.Ops.push_back(vy::OpSetField{ childId, vy::ObjectId{ 0 }, "Min", "500" });

        OwnedApplyResult res = RunApply(base, prop, vy::Revision{ 2 }, registry);
        EXPECT_TRUE(res.Output.Succeeded);
    }

    // Base lowers Max=10 while child has Min=50 -> base itself is valid, but child breaks -> refused.
    {
        vy::Proposal prop;
        prop.Proposer = MakeProposer("judy");
        prop.Ops.push_back(vy::OpSetField{ baseId, vy::ObjectId{ 0 }, "Max", "10" });

        OwnedApplyResult res = RunApply(base, prop, vy::Revision{ 2 }, registry);
        EXPECT_FALSE(res.Output.Succeeded);
        EXPECT_TRUE(HasDiagnosticCode(res.Output.Diagnostics, vy::VerityCode::FieldOutOfRange));
    }
}

TEST(ProposalApplyTest, RegisterObjectTypeForcesAllowPrototypeFalse)
{
    vy::TypeRegistry registry;
    vy::TypeRegistrationSpec spec;
    spec.Name = "applytest.NoProtoGraph";
    spec.ShortType = "npg";
    spec.SchemaVersion = 1;
    spec.Storage = vy::StorageKind::Leaf;
    spec.AllowPrototype = true;

    ASSERT_TRUE(registry.RegisterObjectType(std::move(spec)).Succeeded());
    const vy::RegisteredType* entry = registry.FindByName("applytest.NoProtoGraph");
    ASSERT_NE(entry, nullptr);
    EXPECT_FALSE(entry->AllowPrototype);
}
