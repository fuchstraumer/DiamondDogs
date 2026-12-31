#include "EditProposal.hpp"
#include "reflect/Describe.hpp"
#include "reflect/SchemaHash.hpp"
#include "utility/Delegate.hpp"
#include "verity/AssetIndex.hpp"
#include "verity/Committer.hpp"
#include "verity/Proposal.hpp"
#include "verity/Snapshot.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityHost.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityResult.hpp"
#include "verity/ui/AssetBrowserPanel.hpp"
#include "verity/ui/VerityProposalSink.hpp"
#include <gtest/gtest.h>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace sinktest
{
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

struct TypedWidget
{
    std::vector<Inner> Parts;
    std::optional<Inner> Extra;
    std::variant<AltOne, AltTwo> Form{ AltOne{} };
};
} // namespace sinktest

namespace foundation::reflect
{
template<>
struct Describe<sinktest::AltOne>
{
    using T = sinktest::AltOne;
    static constexpr std::string_view Name = "sinktest.AltOne";
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>{ "Strength", &T::Strength },
    };
};

template<>
struct Describe<sinktest::AltTwo>
{
    using T = sinktest::AltTwo;
    static constexpr std::string_view Name = "sinktest.AltTwo";
    static constexpr std::tuple Fields
    {
        Field<T, double>{ "Power", &T::Power },
    };
};

template<>
struct Describe<sinktest::Inner>
{
    using T = sinktest::Inner;
    static constexpr std::string_view Name = "sinktest.Inner";
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>{ "Score", &T::Score },
        Field<T, std::string>{ "Tag", &T::Tag },
    };
};

template<>
struct Describe<sinktest::TypedWidget>
{
    using T = sinktest::TypedWidget;
    static constexpr std::string_view Name = "sinktest.TypedWidget";
    static constexpr std::tuple Fields
    {
        Field<T, std::vector<sinktest::Inner>>{ "Parts", &T::Parts },
        Field<T, std::optional<sinktest::Inner>>{ "Extra", &T::Extra },
        Field<T, std::variant<sinktest::AltOne, sinktest::AltTwo>>{ "Form", &T::Form },
    };
};
} // namespace foundation::reflect

namespace
{
using Json = nlohmann::json;

vy::TypeRegistry MakeTestRegistry()
{
    vy::TypeRegistry registry;
    const vy::RegisterResult reg = registry.RegisterObjectType(vy::TypeRegistrationSpec{
        .Name = "test.Widget",
        .ShortType = "wid",
        .SchemaVersion = 1,
        .Storage = vy::StorageKind::Leaf,
        .Migrations = {},
        .Validator = nullptr,
    });
    EXPECT_TRUE(reg.Succeeded());
    registry.Freeze();
    return registry;
}

std::unique_ptr<vy::Snapshot> MakeSeedSnapshot(const vy::AssetId& asset_id, std::string data_json)
{
    auto snapshot = std::make_unique<vy::Snapshot>();
    auto* asset = new vy::AssetSnapshot{};
    asset->Document.Header.FormatVersion = 1;
    asset->Document.Header.Type = "test.Widget";
    asset->Document.Header.SchemaVersion = 1;
    asset->Document.Header.Id = asset_id;
    asset->Document.Header.Name = "Widget";
    asset->Document.DataJson = std::move(data_json);
    asset->LogicalPath = "widgets/widget";
    asset->DiskPath = "assets/widgets/widget." + asset_id.ShortHex() + ".wid.vy.json";
    asset->AssetRevision = vy::Revision{ 1 };
    asset->ObjectRevisions.emplace(vy::ObjectId{ 0 },
                                   vy::ObjectRevisionInfo{ .Rev = vy::Revision{ 1 }, .ModifiedBy = {} });
    snapshot->Assets.emplace(asset_id, asset);
    return snapshot;
}
} // namespace

TEST(VerityProposalSinkTest, PreviewInvokesDelegateWithoutCommitting)
{
    const vy::TypeRegistry registry = MakeTestRegistry();
    const vy::AssetId assetId = vy::GenerateAssetId();
    vy::Committer committer{ registry, nullptr };
    committer.SeedInitialSnapshot(MakeSeedSnapshot(assetId, R"({"speed":1.0})"), vy::Revision{ 1 });
    committer.Start();

    vy::ui::VerityProposalSink sink{
        committer,
        assetId,
        vy::ObjectId{ 0 },
        vy::ProposerId{ .Kind = vy::ProposerKind::User, .Name = "editor" },
    };

    struct SinkRecorder
    {
        int32_t PreviewCount{ 0 };
        double PreviewSpeed{ 0.0 };
        int32_t CommitCount{ 0 };

        void OnPreview(const dd::ui::EditProposal& p)
        {
            ++PreviewCount;
            PreviewSpeed = std::get<double>(p.Value);
        }

        void OnCommit(const vy::CommitResult&)
        {
            ++CommitCount;
        }
    };

    SinkRecorder recorder{};
    sink.SetPreviewCallback(Delegate<void(const dd::ui::EditProposal&)>::Create<SinkRecorder, &SinkRecorder::OnPreview>(&recorder));
    sink.SetCommitCallback(Delegate<void(const vy::CommitResult&)>::Create<SinkRecorder, &SinkRecorder::OnCommit>(&recorder));

    sink.Push(dd::ui::EditProposal{
        .Path = "speed",
        .Op = dd::ui::ProposalOp::SetScalar,
        .Commit = dd::ui::CommitKind::Preview,
        .Value = 4.5,
    });

    EXPECT_EQ(recorder.PreviewCount, 1);
    EXPECT_DOUBLE_EQ(recorder.PreviewSpeed, 4.5);
    EXPECT_EQ(recorder.CommitCount, 0);
    EXPECT_EQ(committer.CurrentRevision().Value, 1u);

    committer.Stop();
}

TEST(VerityProposalSinkTest, CommitAllFiveOpsRejectsNaNAndSupportsUndo)
{
    const vy::TypeRegistry registry = MakeTestRegistry();
    const vy::AssetId assetId = vy::GenerateAssetId();
    vy::Committer committer{ registry, nullptr };
    committer.SeedInitialSnapshot(
        MakeSeedSnapshot(assetId, R"({"items":[1,2],"mode":{"$type":"mode.A","value":0},"opt":null,"speed":1.0})"),
        vy::Revision{ 1 });
    committer.Start();

    const vy::ProposerId user{ .Kind = vy::ProposerKind::User, .Name = "editor" };
    vy::ui::VerityProposalSink sink{ committer, assetId, vy::ObjectId{ 0 }, user };

    // 1. SetScalar
    sink.Push(dd::ui::EditProposal{
        .Path = "speed",
        .Op = dd::ui::ProposalOp::SetScalar,
        .Commit = dd::ui::CommitKind::Commit,
        .Value = 2.5,
    });
    ASSERT_TRUE(sink.LastCommitResult().Succeeded());
    const uint64_t afterScalarRev = committer.CurrentRevision().Value;

    // 2. Reject NaN without submitting
    sink.Push(dd::ui::EditProposal{
        .Path = "speed",
        .Op = dd::ui::ProposalOp::SetScalar,
        .Commit = dd::ui::CommitKind::Commit,
        .Value = std::numeric_limits<double>::quiet_NaN(),
    });
    EXPECT_EQ(sink.LastCommitResult().Status, vy::CommitStatus::InvalidProposal);
    EXPECT_EQ(committer.CurrentRevision().Value, afterScalarRev);

    // 3. ResizeSequence
    sink.Push(dd::ui::EditProposal{
        .Path = "items",
        .Op = dd::ui::ProposalOp::ResizeSequence,
        .Commit = dd::ui::CommitKind::Commit,
        .IntArgument = 4,
    });
    ASSERT_TRUE(sink.LastCommitResult().Succeeded());

    // 4. EmplaceOptional
    sink.Push(dd::ui::EditProposal{
        .Path = "opt",
        .Op = dd::ui::ProposalOp::EmplaceOptional,
        .Commit = dd::ui::CommitKind::Commit,
        .Value = int64_t{ 42 },
    });
    ASSERT_TRUE(sink.LastCommitResult().Succeeded());

    // 5. ResetOptional
    sink.Push(dd::ui::EditProposal{
        .Path = "opt",
        .Op = dd::ui::ProposalOp::ResetOptional,
        .Commit = dd::ui::CommitKind::Commit,
    });
    ASSERT_TRUE(sink.LastCommitResult().Succeeded());

    // 6. SetVariantIndex
    sink.Push(dd::ui::EditProposal{
        .Path = "mode",
        .Op = dd::ui::ProposalOp::SetVariantIndex,
        .Commit = dd::ui::CommitKind::Commit,
        .Value = std::string{ "fast" },
        .IntArgument = 1,
    });
    ASSERT_TRUE(sink.LastCommitResult().Succeeded());

    // Verify snapshot JSON reflects the commits
    {
        const vy::SnapshotHandle snap = committer.ReadSnapshot();
        const vy::AssetSnapshot* asset = snap->Find(assetId);
        ASSERT_NE(asset, nullptr);
        const Json data = Json::parse(asset->Document.DataJson);
        EXPECT_DOUBLE_EQ(data["speed"].get<double>(), 2.5);
        EXPECT_EQ(data["items"].size(), 4u);
        EXPECT_TRUE(data["opt"].is_null());
        EXPECT_EQ(data["mode"]["$type"].get<std::string>(), "mode.A");
        EXPECT_EQ(data["mode"]["value"].get<std::string>(), "fast");
    }

    // Undo the last commit (SetVariantIndex)
    const vy::CommitResult undone = committer.Undo(user);
    ASSERT_TRUE(undone.Succeeded());
    {
        const vy::SnapshotHandle snap = committer.ReadSnapshot();
        const vy::AssetSnapshot* asset = snap->Find(assetId);
        ASSERT_NE(asset, nullptr);
        const Json data = Json::parse(asset->Document.DataJson);
        EXPECT_EQ(data["mode"]["$type"].get<std::string>(), "mode.A");
        EXPECT_EQ(data["mode"]["value"].get<int32_t>(), 0);
    }

    committer.Stop();
}

TEST(VerityProposalSinkTest, TypedAssetInspectorOpsProduceExactCppDefaults)
{
    vy::TypeRegistry registry;
    const vy::RegisterResult reg =
        registry.Register<sinktest::TypedWidget, foundation::reflect::SchemaHash<sinktest::TypedWidget>()>(
            vy::TypeRegistrationSpec{
                .Name = "sinktest.TypedWidget",
                .ShortType = "tw",
                .SchemaVersion = 1,
                .Storage = vy::StorageKind::Leaf,
            });
    ASSERT_TRUE(reg.Succeeded()) << reg.Message;
    registry.Freeze();

    const vy::AssetId presentId = vy::GenerateAssetId();
    const vy::AssetId absentId = vy::GenerateAssetId();

    auto seed = std::make_unique<vy::Snapshot>();
    auto makeTypedAsset = [](const vy::AssetId& id, std::string name, std::string data_json)
    {
        auto* asset = new vy::AssetSnapshot{};
        asset->Document.Header.FormatVersion = 1;
        asset->Document.Header.Type = "sinktest.TypedWidget";
        asset->Document.Header.SchemaVersion = 1;
        asset->Document.Header.Id = id;
        asset->Document.Header.Name = std::move(name);
        asset->Document.DataJson = std::move(data_json);
        asset->LogicalPath = "typed/" + id.ShortHex();
        asset->DiskPath = "assets/typed/" + id.ShortHex() + ".tw.vy.json";
        asset->AssetRevision = vy::Revision{ 1 };
        asset->ObjectRevisions.emplace(vy::ObjectId{ 0 },
                                       vy::ObjectRevisionInfo{ .Rev = vy::Revision{ 1 }, .ModifiedBy = {} });
        return asset;
    };
    seed->Assets.emplace(
        presentId,
        makeTypedAsset(presentId, "Present", R"({"Form":{"$type":"sinktest.AltOne","Strength":1},"Parts":[]})"));
    seed->Assets.emplace(absentId, makeTypedAsset(absentId, "Absent", R"({})"));

    vy::Committer committer{ registry, nullptr };
    committer.SeedInitialSnapshot(std::move(seed), vy::Revision{ 1 });
    committer.Start();

    const vy::ProposerId user{ .Kind = vy::ProposerKind::User, .Name = "editor" };
    vy::ui::VerityProposalSink sink{ committer, presentId, vy::ObjectId{ 0 }, user };

    // Present fields with default EditProposal::Value (std::monostate)
    sink.Push(dd::ui::EditProposal{
        .Path = "Parts",
        .Op = dd::ui::ProposalOp::ResizeSequence,
        .Commit = dd::ui::CommitKind::Commit,
        .IntArgument = 2,
    });
    ASSERT_TRUE(sink.LastCommitResult().Succeeded());

    sink.Push(dd::ui::EditProposal{
        .Path = "Extra",
        .Op = dd::ui::ProposalOp::EmplaceOptional,
        .Commit = dd::ui::CommitKind::Commit,
    });
    ASSERT_TRUE(sink.LastCommitResult().Succeeded());

    sink.Push(dd::ui::EditProposal{
        .Path = "Form",
        .Op = dd::ui::ProposalOp::SetVariantIndex,
        .Commit = dd::ui::CommitKind::Commit,
        .IntArgument = 1,
    });
    ASSERT_TRUE(sink.LastCommitResult().Succeeded());

    {
        const vy::SnapshotHandle snap = committer.ReadSnapshot();
        const Json data = Json::parse(snap->Find(presentId)->Document.DataJson);
        ASSERT_EQ(data["Parts"].size(), 2u);
        EXPECT_EQ(data["Parts"][0]["Score"].get<int32_t>(), 7);
        EXPECT_EQ(data["Parts"][0]["Tag"].get<std::string>(), "def");
        EXPECT_EQ(data["Extra"]["Score"].get<int32_t>(), 7);
        EXPECT_EQ(data["Extra"]["Tag"].get<std::string>(), "def");
        EXPECT_EQ(data["Form"]["$type"].get<std::string>(), "sinktest.AltTwo");
        EXPECT_DOUBLE_EQ(data["Form"]["Power"].get<double>(), 2.0);
    }

    // Absent fields with default EditProposal::Value (std::monostate)
    sink.SetTarget(absentId, vy::ObjectId{ 0 });
    sink.Push(dd::ui::EditProposal{
        .Path = "Parts",
        .Op = dd::ui::ProposalOp::ResizeSequence,
        .Commit = dd::ui::CommitKind::Commit,
        .IntArgument = 1,
    });
    ASSERT_TRUE(sink.LastCommitResult().Succeeded());

    sink.Push(dd::ui::EditProposal{
        .Path = "Extra",
        .Op = dd::ui::ProposalOp::EmplaceOptional,
        .Commit = dd::ui::CommitKind::Commit,
    });
    ASSERT_TRUE(sink.LastCommitResult().Succeeded());

    sink.Push(dd::ui::EditProposal{
        .Path = "Form",
        .Op = dd::ui::ProposalOp::SetVariantIndex,
        .Commit = dd::ui::CommitKind::Commit,
        .IntArgument = 1,
    });
    ASSERT_TRUE(sink.LastCommitResult().Succeeded());

    {
        const vy::SnapshotHandle snap = committer.ReadSnapshot();
        const Json data = Json::parse(snap->Find(absentId)->Document.DataJson);
        ASSERT_EQ(data["Parts"].size(), 1u);
        EXPECT_EQ(data["Parts"][0]["Score"].get<int32_t>(), 7);
        EXPECT_EQ(data["Extra"]["Score"].get<int32_t>(), 7);
        EXPECT_EQ(data["Form"]["$type"].get<std::string>(), "sinktest.AltTwo");
        EXPECT_DOUBLE_EQ(data["Form"]["Power"].get<double>(), 2.0);
    }

    committer.Stop();
}

TEST(AssetBrowserPanelSyncHostTest, RefreshesOnlyWhenHostAdvances)
{
    const vy::AssetId unique = vy::GenerateAssetId();
    const std::filesystem::path projectDir = std::filesystem::temp_directory_path() / ("vy_ui_sync_" + unique.ShortHex());
    std::error_code ec;
    std::filesystem::remove_all(projectDir, ec);
    std::filesystem::create_directories(projectDir / "assets", ec);

    const vy::TypeRegistry registry = MakeTestRegistry();
    vy::VerityHost host;
    vy::HostOptions options{};
    options.WriteDebounceMs = 50;
    options.EnableFileWatcher = false;
    options.EnableIndexWriter = true;

    ASSERT_TRUE(host.Open(projectDir, registry, options).Succeeded());

    vy::AssetIndex reader;
    ASSERT_TRUE(host.OpenReadOnlyIndex(reader).Succeeded());

    vy::ui::AssetBrowserPanel panel;
    EXPECT_TRUE(panel.SyncHost(host, reader));
    EXPECT_EQ(panel.VisibleAssets().size(), 0u);
    EXPECT_FALSE(panel.SyncHost(host, reader));

    const vy::AssetId createdId = vy::GenerateAssetId();
    vy::Proposal create{};
    create.Proposer = vy::ProposerId{ .Kind = vy::ProposerKind::User, .Name = "ui" };
    create.Description = "create widget";
    create.Ops.push_back(vy::OpCreateAsset{
        .Asset = createdId,
        .Type = "test.Widget",
        .LogicalPath = "widgets/hero",
        .Name = "Hero Widget",
        .InitialDataJson = "{}",
    });
    ASSERT_TRUE(host.GetCommitter().Submit(std::move(create)).Succeeded());
    host.FlushAll();

    EXPECT_TRUE(panel.SyncHost(host, reader));
    EXPECT_EQ(panel.VisibleAssets().size(), 1u);
    EXPECT_EQ(panel.VisibleAssets()[0].Name, "Hero Widget");
    EXPECT_EQ(panel.LastSyncedBatchCount(), host.IndexCompletedBatchCount());
    EXPECT_FALSE(panel.SyncHost(host, reader));

    reader.Close();
    host.Close();
    std::filesystem::remove_all(projectDir, ec);
}
