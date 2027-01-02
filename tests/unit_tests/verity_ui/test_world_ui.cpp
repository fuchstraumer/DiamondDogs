#include "EditProposal.hpp"
#include "Executor.hpp"
#include "Inspector.hpp"
#include "KindRegistry.hpp"
#include "RecipeTable.hpp"
#include "UiFrame.hpp"
#include "UiTheme.hpp"
#include "imgui.h"
#include "math/MathDouble.hpp"
#include "reflect/TypeInfo.hpp"
#include "async/Scheduler.hpp"
#include "verity/AssetFile.hpp"
#include "verity/AssetIndex.hpp"
#include "verity/Proposal.hpp"
#include "verity/Snapshot.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityAssets.hpp"
#include "verity/VerityHost.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include "verity/ui/AssetBrowserPanel.hpp"
#include "verity/ui/AssetInspectorPanel.hpp"
#include "verity/ui/CookHealthPanel.hpp"
#include "verity/ui/LevelOutlinerPanel.hpp"
#include "verity/ui/WorldEditSession.hpp"
#include "world/WorldTypes.hpp"
#include "world/runtime/WorldLowering.hpp"
#include <gtest/gtest.h>
#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace
{
struct ScopedTempDir
{
    std::filesystem::path Root;

    explicit ScopedTempDir(std::string_view label)
    {
        Root = std::filesystem::temp_directory_path() /
               ("dd_world_ui_" + std::string{ label } + "_" + vy::GenerateAssetId().ToUuidString());
        std::filesystem::create_directories(Root / "assets");
        std::filesystem::create_directories(Root / "blobs");
        std::filesystem::create_directories(Root / ".vy");
    }

    ~ScopedTempDir()
    {
        std::error_code ec;
        std::filesystem::remove_all(Root, ec);
    }
};

struct ScopedImGuiContext
{
    ImGuiContext* Context{ nullptr };

    ScopedImGuiContext()
    {
        Context = ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(1280.0f, 720.0f);
        io.DeltaTime = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    }

    ~ScopedImGuiContext()
    {
        if (Context != nullptr)
        {
            ImGui::DestroyContext(Context);
        }
    }
};

template<typename T>
std::string EncodeData(const T& value)
{
    const vy::EncodeDataResult encoded = vy::EncodeTypedDataErased(foundation::reflect::GetTypeInfo<T>(), &value);
    EXPECT_TRUE(encoded.Succeeded());
    return encoded.DataJson;
}

struct SeededLevel
{
    vy::AssetId FrameId{};
    vy::AssetId LevelId{};
};

SeededLevel SeedEmptyLevel(vy::VerityHost& host, const vy::ProposerId& proposer)
{
    SeededLevel seeded{};
    seeded.FrameId = vy::GenerateAssetId();
    seeded.LevelId = vy::GenerateAssetId();

    world::Frame frame{};
    world::Level level{};
    level.Frame = vy::Ref<world::Frame>{ .Id = seeded.FrameId, .PathHint = {}, .Object = {} };

    vy::Proposal proposal{};
    proposal.Proposer = proposer;
    proposal.Description = "Seed frame and level";
    proposal.Ops.push_back(vy::OpCreateAsset{
        .Asset = seeded.FrameId,
        .Type = std::string{ vy::k_WorldFrameTypeName },
        .LogicalPath = "levels/frame",
        .Name = "Frame",
        .InitialDataJson = EncodeData(frame),
        .Tags = {},
        .Prototype = std::nullopt,
        .ContainerId = {},
        .SortKey = {},
        .Links = {},
    });
    proposal.Ops.push_back(vy::OpCreateAsset{
        .Asset = seeded.LevelId,
        .Type = std::string{ vy::k_WorldLevelTypeName },
        .LogicalPath = "levels/main",
        .Name = "Main",
        .InitialDataJson = EncodeData(level),
        .Tags = {},
        .Prototype = std::nullopt,
        .ContainerId = {},
        .SortKey = {},
        .Links = {},
    });
    EXPECT_TRUE(host.GetCommitter().Submit(std::move(proposal)).Succeeded());
    return seeded;
}

// the inspector changes a rotation or a color as one field, so that it is one commit and one undo step
TEST(WorldUiTest, InspectorCommitsAWholeRotationAndColorInOneStep)
{
    ScopedTempDir temp{ "json" };
    vy::TypeRegistry registry;
    ASSERT_TRUE(vy::RegisterBuiltinAssetTypes(registry).Succeeded());
    registry.Freeze();

    vy::VerityHost host;
    vy::HostOptions options{};
    options.EnableFileWatcher = false;
    options.EnableIndexWriter = false;
    ASSERT_TRUE(host.Open(temp.Root, registry, options).Succeeded());

    const vy::ProposerId editor{ .Kind = vy::ProposerKind::User, .Name = "editor" };
    const SeededLevel seeded = SeedEmptyLevel(host, editor);
    vy::ui::WorldEditSession session{ host, editor };
    world::PlacedItem initial{};
    initial.Payload = world::PlaceholderBoxPayload{};
    const vy::ui::SpawnItemResult spawned = session.SpawnItem(seeded.LevelId, "Cube", initial, "0001");
    ASSERT_TRUE(spawned.Succeeded());

    vy::ui::AssetInspectorPanel panel;
    const std::array<std::pair<std::string_view, std::string_view>, 2> edits
    {
        std::pair{ std::string_view{ "Rotation" }, std::string_view{ "[0,0.70710677,0,0.70710677]" } },
        std::pair{ std::string_view{ "Payload.Color" }, std::string_view{ "{\"x\":0.25,\"y\":0.5,\"z\":0.75}" } },
    };

    for (const auto& [path, json] : edits)
    {
        const vy::Revision before = host.GetCommitter().CurrentRevision();
        const dd::ui::EditProposal proposal
        {
            .TargetId = 0u,
            .Path = std::string{ path },
            .Op = dd::ui::ProposalOp::SetValueJson,
            .Commit = dd::ui::CommitKind::Commit,
            .Value = std::string{ json },
            .IntArgument = 0,
        };
        EXPECT_TRUE(panel.SubmitProposal(host, registry, spawned.ItemId, &session, proposal)) << path;
        EXPECT_EQ(host.GetCommitter().CurrentRevision().Value, before.Value + 1u) << path;
    }

    const vy::SnapshotHandle snapshot = host.ReadSnapshot();
    const world::runtime::LoweredLevelResult lowered =
        world::runtime::LowerLevelFromSnapshot(*snapshot, seeded.LevelId, nullptr, registry);
    ASSERT_TRUE(lowered.Succeeded());
    ASSERT_EQ(lowered.Tables.PlaceholderBoxes.size(), 1u);
    EXPECT_NEAR(lowered.Tables.PlaceholderBoxes[0].Rotation[1], 0.70710677f, 1e-6f);
    EXPECT_FLOAT_EQ(lowered.Tables.PlaceholderBoxes[0].Color.y, 0.5f);
}

TEST(WorldUiTest, EditSessionPreviewCoalescesAndUndoesInOneStep)
{
    ScopedTempDir temp{ "session" };
    vy::TypeRegistry registry;
    ASSERT_TRUE(vy::RegisterBuiltinAssetTypes(registry).Succeeded());
    registry.Freeze();

    vy::VerityHost host;
    vy::HostOptions options{};
    options.EnableFileWatcher = false;
    options.EnableIndexWriter = false;
    ASSERT_TRUE(host.Open(temp.Root, registry, options).Succeeded());

    const vy::ProposerId editor{ .Kind = vy::ProposerKind::User, .Name = "editor" };
    const SeededLevel seeded = SeedEmptyLevel(host, editor);
    vy::ui::WorldEditSession session{ host, editor };

    world::PlacedItem initial{};
    initial.Position = { 1.0, 2.0, 3.0 };
    initial.Rotation = { 0.0f, 0.0f, 0.0f, 1.0f };
    const vy::ui::SpawnItemResult spawned = session.SpawnItem(seeded.LevelId, "Cube", initial, "0001");
    ASSERT_TRUE(spawned.Succeeded());

    const vy::Revision revAfterSpawn = host.GetCommitter().CurrentRevision();

    // Multi-frame transform drag writes only into PreviewOverlay (0 commits).
    session.UpdateTransformPreview(spawned.ItemId, { 5.0, 2.0, 3.0 }, { 0.0f, -0.70710678f, 0.0f, -0.70710678f });
    session.UpdateTransformPreview(spawned.ItemId, { 9.0, 4.0, -1.0 }, { 0.0f, -0.70710678f, 0.0f, -0.70710678f });
    EXPECT_EQ(host.GetCommitter().CurrentRevision(), revAfterSpawn);
    EXPECT_FALSE(session.Overlay().Empty());

    {
        const vy::SnapshotHandle snap = host.ReadSnapshot();
        const world::runtime::LoweredLevelResult previewLowered =
            world::runtime::LowerLevelFromSnapshot(*snap, seeded.LevelId, &session.Overlay(), registry);
        ASSERT_TRUE(previewLowered.Succeeded());
        ASSERT_EQ(previewLowered.Tables.PlaceholderBoxes.size(), 1u);
        EXPECT_DOUBLE_EQ(previewLowered.Tables.PlaceholderBoxes[0].FrameLocalPosition[0], 9.0);
        EXPECT_GE(previewLowered.Tables.PlaceholderBoxes[0].Rotation[3], 0.0f);
    }

    // Cancel clears the overlay cleanly with zero commits.
    session.CancelPreview(spawned.ItemId);
    EXPECT_TRUE(session.Overlay().Empty());
    EXPECT_EQ(host.GetCommitter().CurrentRevision(), revAfterSpawn);

    // Commit transform drag submits 1 atomic proposal containing both Position and Rotation.
    const math::Double3 dragPos{ 15.0, 6.0, -8.0 };
    const std::array<float, 4> dragRot{ 0.0f, 0.70710678f, 0.0f, 0.70710678f };
    ASSERT_TRUE(session.CommitTransformDrag(spawned.ItemId, dragPos, dragRot).Succeeded());
    EXPECT_EQ(host.GetCommitter().CurrentRevision().Value, revAfterSpawn.Value + 1u);
    EXPECT_TRUE(session.Overlay().Empty());

    // A single Undo restores BOTH Position and Rotation.
    ASSERT_TRUE(session.Undo().Succeeded());
    {
        const vy::SnapshotHandle snap = host.ReadSnapshot();
        const world::runtime::LoweredLevelResult undoneLowered =
            world::runtime::LowerLevelFromSnapshot(*snap, seeded.LevelId, nullptr, registry);
        ASSERT_TRUE(undoneLowered.Succeeded());
        ASSERT_EQ(undoneLowered.Tables.PlaceholderBoxes.size(), 1u);
        EXPECT_EQ(undoneLowered.Tables.PlaceholderBoxes[0].FrameLocalPosition, initial.Position);
        EXPECT_EQ(undoneLowered.Tables.PlaceholderBoxes[0].Rotation, initial.Rotation);
    }

    // Redo reapplies both Position and Rotation.
    ASSERT_TRUE(session.Redo().Succeeded());
    {
        const vy::SnapshotHandle snap = host.ReadSnapshot();
        const world::runtime::LoweredLevelResult redoneLowered =
            world::runtime::LowerLevelFromSnapshot(*snap, seeded.LevelId, nullptr, registry);
        ASSERT_TRUE(redoneLowered.Succeeded());
        ASSERT_EQ(redoneLowered.Tables.PlaceholderBoxes.size(), 1u);
        EXPECT_EQ(redoneLowered.Tables.PlaceholderBoxes[0].FrameLocalPosition, dragPos);
        EXPECT_NEAR(redoneLowered.Tables.PlaceholderBoxes[0].Rotation[1], dragRot[1], 1.0e-5f);
        EXPECT_NEAR(redoneLowered.Tables.PlaceholderBoxes[0].Rotation[3], dragRot[3], 1.0e-5f);
    }

    host.Close();
}

TEST(WorldUiTest, AllWorldPanelsRenderHeadlessOverLiveVerityHost)
{
    ScopedTempDir temp{ "panels" };
    ScopedImGuiContext imgui;

    vy::TypeRegistry registry;
    ASSERT_TRUE(vy::RegisterBuiltinAssetTypes(registry).Succeeded());
    registry.Freeze();

    vy::VerityHost host;
    vy::HostOptions options{};
    options.EnableFileWatcher = false;
    options.EnableIndexWriter = true;
    options.WriteDebounceMs = 50;
    ASSERT_TRUE(host.Open(temp.Root, registry, options).Succeeded());

    const vy::ProposerId editor{ .Kind = vy::ProposerKind::User, .Name = "editor" };
    const SeededLevel seeded = SeedEmptyLevel(host, editor);
    vy::ui::WorldEditSession session{ host, editor };

    vy::ui::LevelOutlinerPanel outliner;
    outliner.RefreshFromHost(host, seeded.LevelId);
    const vy::ui::SpawnItemResult cube = outliner.SpawnDefaultCube(session);
    ASSERT_TRUE(cube.Succeeded());
    ASSERT_EQ(outliner.Items().size(), 1u);
    EXPECT_EQ(outliner.SelectedItemId(), cube.ItemId);

    host.FlushAll();

    vy::AssetIndex index;
    ASSERT_TRUE(host.OpenReadOnlyIndex(index).Succeeded());

    vy::ui::AssetBrowserPanel browser;
    EXPECT_TRUE(browser.SyncHost(host, index));

    cc::KindRegistry kindRegistry;
    kindRegistry.Freeze();
    cc::RecipeTable recipes;
    foundation::Scheduler scheduler;
    cc::Executor executor{ scheduler, kindRegistry, recipes };
    vy::ui::CookHealthPanel cookHealth;

    dd::ui::WidgetRegistry widgets;
    widgets.RegisterBuiltins();
    dd::ui::Inspector inspector{ widgets };
    vy::ui::AssetInspectorPanel assetInspector;

    // Preview edit via AssetInspectorPanel does not commit.
    const vy::Revision revBeforePreview = host.GetCommitter().CurrentRevision();
    dd::ui::EditProposal previewEdit{};
    previewEdit.Op = dd::ui::ProposalOp::SetScalar;
    previewEdit.Path = "Position.x";
    previewEdit.Value = 7.5;
    previewEdit.Commit = dd::ui::CommitKind::Preview;
    EXPECT_TRUE(assetInspector.SubmitProposal(host, registry, cube.ItemId, &session, previewEdit));
    EXPECT_EQ(host.GetCommitter().CurrentRevision(), revBeforePreview);
    EXPECT_FALSE(session.Overlay().Empty());

    // Commit edit via AssetInspectorPanel clears overlay and advances revision.
    dd::ui::EditProposal commitEdit{};
    commitEdit.Op = dd::ui::ProposalOp::SetScalar;
    commitEdit.Path = "Visible";
    commitEdit.Value = false;
    commitEdit.Commit = dd::ui::CommitKind::Commit;
    EXPECT_TRUE(assetInspector.SubmitProposal(host, registry, cube.ItemId, &session, commitEdit));
    EXPECT_EQ(host.GetCommitter().CurrentRevision().Value, revBeforePreview.Value + 1u);
    EXPECT_TRUE(session.Overlay().Empty());

    const dd::ui::UiTheme theme{};
    dd::ui::Frame uiFrame{};
    uiFrame.Theme = &theme;
    for (int32_t frame = 0; frame < 2; ++frame)
    {
        ImGui::NewFrame();
        dd::ui::FrameScope frameScope{ uiFrame };
        outliner.Draw(host, seeded.LevelId, &session);
        assetInspector.Draw(host, registry, outliner.SelectedItemId(), &session, inspector);
        browser.Draw(index, theme);
        cookHealth.Draw(executor, kindRegistry);
        ImGui::Render();
    }

    EXPECT_EQ(assetInspector.LastDecodedType(), std::string{ vy::k_WorldPlacedItemTypeName });
    EXPECT_TRUE(assetInspector.LastError().empty());

    // PreviewOverlay::Generation() advances only on real mutations so viewport/inspector caches stay live.
    const uint64_t genStart = session.Overlay().Generation();
    session.UpdateTransformPreview(cube.ItemId, { 2.0, 1.0, 0.0 }, { 0.0f, 0.0f, 0.0f, 1.0f });
    const uint64_t genAfterFirst = session.Overlay().Generation();
    EXPECT_GT(genAfterFirst, genStart);
    session.UpdateTransformPreview(cube.ItemId, { 2.0, 1.0, 0.0 }, { 0.0f, 0.0f, 0.0f, 1.0f });
    EXPECT_EQ(session.Overlay().Generation(), genAfterFirst);
    session.CancelPreview(cube.ItemId);
    const uint64_t genAfterCancel = session.Overlay().Generation();
    EXPECT_GT(genAfterCancel, genAfterFirst);
    session.CancelPreview(cube.ItemId);
    EXPECT_EQ(session.Overlay().Generation(), genAfterCancel);

    // LevelOutlinerPanel caches across identical revisions and still clears non-placed selections.
    outliner.SelectItem(seeded.LevelId);
    outliner.RefreshFromHost(host, seeded.LevelId);
    EXPECT_FALSE(outliner.SelectedItemId().IsValid());
    outliner.SelectItem(cube.ItemId);

    EXPECT_TRUE(outliner.DeleteSelected(session).Succeeded());
    EXPECT_TRUE(outliner.Items().empty());
    EXPECT_FALSE(outliner.SelectedItemId().IsValid());

    host.Close();
}
} // namespace
