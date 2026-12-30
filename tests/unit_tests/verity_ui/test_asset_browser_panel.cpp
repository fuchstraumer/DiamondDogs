#include "UiFrame.hpp"
#include "UiTheme.hpp"
#include "imgui.h"
#include "io/TextFile.hpp"
#include "reflect/Describe.hpp"
#include "reflect/SchemaHash.hpp"
#include "verity/AssetFile.hpp"
#include "verity/AssetHeader.hpp"
#include "verity/AssetIndex.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include "verity/ui/AssetBrowserPanel.hpp"
#include <gtest/gtest.h>
#include <cstdint>
#include <filesystem>
#include <string>
#include <tuple>

namespace
{
struct UiTarget
{
    int32_t Seed{ 0 };
};

struct UiNode
{
    vy::Ref<UiTarget> Source;
    vy::Link<UiTarget> Preview;
};
} // namespace

namespace foundation::reflect
{
template<>
struct Describe<UiTarget>
{
    static constexpr std::string_view Name = "test.UiTarget";
    static constexpr std::tuple Fields
    {
        Field<UiTarget, int32_t>{ "Seed", &UiTarget::Seed, {} },
    };
};

template<>
struct Describe<UiNode>
{
    static constexpr std::string_view Name = "test.UiNode";
    static constexpr std::tuple Fields
    {
        Field<UiNode, vy::Ref<UiTarget>>{ "Source", &UiNode::Source, {} },
        Field<UiNode, vy::Link<UiTarget>>{ "Preview", &UiNode::Preview, {} },
    };
};
} // namespace foundation::reflect

namespace
{
class AssetBrowserPanelTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        imguiContext = ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2{ 1024.0f, 768.0f };
        io.DeltaTime = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

        const vy::AssetId unique = vy::GenerateAssetId();
        projectRoot = std::filesystem::temp_directory_path() / ("vy_ui_test_" + unique.ShortHex());
        std::filesystem::remove_all(projectRoot);
        std::filesystem::create_directories(projectRoot / "assets");

        constexpr uint64_t k_TargetHash = foundation::reflect::SchemaHash<UiTarget>();
        constexpr uint64_t k_NodeHash = foundation::reflect::SchemaHash<UiNode>();

        const vy::RegisterResult regTarget = registry.Register<UiTarget, k_TargetHash>(
            vy::TypeRegistrationSpec
            {
                .Name = "test.UiTarget",
                .ShortType = "target",
                .SchemaVersion = 1,
                .Storage = vy::StorageKind::Leaf,
                .Migrations = {},
                .Validator = nullptr,
            });
        ASSERT_TRUE(regTarget.Succeeded()) << regTarget.Message;

        const vy::RegisterResult regNode = registry.Register<UiNode, k_NodeHash>(
            vy::TypeRegistrationSpec
            {
                .Name = "test.UiNode",
                .ShortType = "node",
                .SchemaVersion = 1,
                .Storage = vy::StorageKind::Leaf,
                .Migrations = {},
                .Validator = nullptr,
            });
        ASSERT_TRUE(regNode.Succeeded()) << regNode.Message;

        registry.Freeze();

        baseId = vy::GenerateAssetId();
        refUserId = vy::GenerateAssetId();
        linkUserId = vy::GenerateAssetId();

        vy::AssetHeader baseHeader{};
        baseHeader.Type = "test.UiTarget";
        baseHeader.Id = baseId;
        baseHeader.Name = "Ocean Base Noise";
        baseHeader.Tags = { "ocean", "base" };

        vy::AssetHeader refHeader{};
        refHeader.Type = "test.UiNode";
        refHeader.Id = refUserId;
        refHeader.Name = "Foam Generator Graph";
        refHeader.Tags = { "ocean", "foam" };

        vy::AssetHeader linkHeader{};
        linkHeader.Type = "test.UiNode";
        linkHeader.Id = linkUserId;
        linkHeader.Name = "Preview Bookmark";
        linkHeader.Tags = { "preview" };

        UiNode refNode{};
        refNode.Source = vy::Ref<UiTarget>{ .Id = baseId, .PathHint = "ocean/base-noise", .Object = {} };

        UiNode linkNode{};
        linkNode.Preview = vy::Link<UiTarget>{ .Id = baseId, .PathHint = "ocean/base-noise" };

        writeAsset("ocean", "base-noise", "target", baseHeader, UiTarget{ .Seed = 1 });
        writeAsset("ocean", "foam-graph", "node", refHeader, refNode);
        writeAsset("ui", "preview-bookmark", "node", linkHeader, linkNode);

        // Add one broken file so VisibleProblems is non-empty.
        const std::filesystem::path broken = projectRoot / "assets" / "broken.aaaaaa.target.vy.json";
        ASSERT_TRUE(foundation::io::ReplaceTextFile(broken, "{ invalid json"));

        ASSERT_TRUE(index.Open(projectRoot / ".vy" / "index.sqlite").Succeeded());
        ASSERT_TRUE(index.Rebuild(projectRoot, registry).Succeeded());
    }

    void TearDown() override
    {
        index.Close();
        std::error_code ec;
        std::filesystem::remove_all(projectRoot, ec);

        if (imguiContext != nullptr)
        {
            ImGui::DestroyContext(imguiContext);
            imguiContext = nullptr;
        }
    }

    template<typename T>
    void writeAsset(std::string_view rel_dir,
                    std::string_view slug,
                    std::string_view short_type,
                    const vy::AssetHeader& header,
                    const T& value)
    {
        const vy::AssetWriteResult written = vy::WriteTypedAsset(header, value, {});
        ASSERT_TRUE(written.Succeeded());

        const std::filesystem::path dir = projectRoot / "assets" / rel_dir;
        std::filesystem::create_directories(dir);
        const std::filesystem::path path = dir / vy::MakeAssetFileName(slug, header.Id, short_type);
        ASSERT_TRUE(foundation::io::ReplaceTextFile(path, written.JsonText));
    }

    ImGuiContext* imguiContext{ nullptr };
    std::filesystem::path projectRoot;
    vy::TypeRegistry registry;
    vy::AssetIndex index;
    vy::AssetId baseId{};
    vy::AssetId refUserId{};
    vy::AssetId linkUserId{};
};
} // namespace

TEST_F(AssetBrowserPanelTest, FiltersBySearchTypeAndTagsAndPopulatesProblems)
{
    vy::ui::AssetBrowserPanel panel;
    panel.Refresh(index);

    EXPECT_EQ(panel.VisibleAssets().size(), 3u);
    EXPECT_EQ(panel.AvailableTypes().size(), 2u);
    EXPECT_FALSE(panel.VisibleProblems().empty());

    // FTS5 trigram search.
    panel.SetSearchText("oam", index);
    ASSERT_EQ(panel.VisibleAssets().size(), 1u);
    EXPECT_EQ(panel.VisibleAssets()[0].Id, refUserId);

    // Type filter.
    panel.SetSearchText("", index);
    panel.SetTypeFilter("test.UiTarget", index);
    ASSERT_EQ(panel.VisibleAssets().size(), 1u);
    EXPECT_EQ(panel.VisibleAssets()[0].Id, baseId);

    // Tag filter.
    panel.SetTypeFilter("", index);
    panel.SetTagFilter("ocean, foam", index);
    ASSERT_EQ(panel.VisibleAssets().size(), 1u);
    EXPECT_EQ(panel.VisibleAssets()[0].Id, refUserId);

    panel.SetTagFilter("", index);
    EXPECT_EQ(panel.VisibleAssets().size(), 3u);
}

TEST_F(AssetBrowserPanelTest, SelectAssetUpdatesDependenciesAndTogglesLinks)
{
    vy::ui::AssetBrowserPanel panel;
    panel.Refresh(index);

    panel.SelectAsset(baseId, index);
    EXPECT_EQ(panel.SelectedAssetId(), baseId);
    EXPECT_FALSE(panel.IncludeLinks());
    ASSERT_EQ(panel.SelectedUses().size(), 1u);
    EXPECT_EQ(panel.SelectedUses()[0].Id, refUserId);
    EXPECT_TRUE(panel.SelectedNeeds().empty());

    panel.SetIncludeLinks(true, index);
    EXPECT_TRUE(panel.IncludeLinks());
    EXPECT_EQ(panel.SelectedUses().size(), 2u);

    panel.SelectAsset(refUserId, index);
    ASSERT_EQ(panel.SelectedNeeds().size(), 1u);
    EXPECT_EQ(panel.SelectedNeeds()[0].Id, baseId);
}

TEST_F(AssetBrowserPanelTest, DrawsMultipleFramesInHeadlessImGuiContext)
{
    vy::ui::AssetBrowserPanel panel;
    panel.Refresh(index);
    panel.SelectAsset(baseId, index);
    panel.SetShowProblems(true);

    const dd::ui::UiTheme theme = dd::ui::MakeEditorTheme();
    dd::ui::Frame frame{};
    frame.Theme = &theme;

    for (int32_t frameIndex = 0; frameIndex < 3; ++frameIndex)
    {
        ImGui::NewFrame();
        dd::ui::FrameScope frameScope{ frame };

        if (ImGui::Begin("Asset Browser Test"))
        {
            panel.Draw(index, theme);
        }

        ImGui::End();
        ImGui::Render();
    }

    EXPECT_EQ(panel.SelectedAssetId(), baseId);
    EXPECT_TRUE(panel.ShowProblems());
}
