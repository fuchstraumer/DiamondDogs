#pragma once
#ifndef DIAMOND_DOGS_SVAROG_SVAROG_APP_HPP
#define DIAMOND_DOGS_SVAROG_SVAROG_APP_HPP
#include "EditorShell.hpp"
#include "Inspector.hpp"
#include "SvarogGizmo.hpp"
#include "SvarogViewport.hpp"
#include "UiControls.hpp"
#include "ToolRegistry.hpp"
#include "ToolServer.hpp"
#include "verity/AssetIndex.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityHost.hpp"
#include "verity/VerityIds.hpp"
#include "verity/tools/VerityTools.hpp"
#include "verity/ui/AssetBrowserPanel.hpp"
#include "verity/ui/AssetInspectorPanel.hpp"
#include "verity/ui/LevelOutlinerPanel.hpp"
#include "verity/ui/WorldEditSession.hpp"
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string_view>

struct ImGuiFontSet;

namespace input
{
class InputFrame;
}

namespace svarog
{
struct SvarogOptions
{
    std::filesystem::path ProjectDir;
    std::optional<int32_t> ToolPort;
    std::optional<float> PaperWhiteNits;
    int32_t FrameLimit{ 0 };
    dd::ui::ThemeName Theme{ dd::ui::ThemeName::GildedInk };
};

/** @brief Owns the Verity project host, editor panels, 3D viewport, gizmo, and optional tool server. */
class SvarogApp
{
public:
    SvarogApp(const SvarogOptions& _options, const ImGuiFontSet& fonts, const SceneGeometry& geometry);
    ~SvarogApp();

    SvarogApp(const SvarogApp&) = delete;
    SvarogApp& operator=(const SvarogApp&) = delete;

    /** @brief Opens or seeds the Verity project, initializes tools, and prepares the workspace. */
    [[nodiscard]] bool Initialize();

    /** @brief Shuts down the tool server, closes VerityHost, and cleans up any temp project folder. */
    void Shutdown();

    /** @brief Processes one frame of input, tool server requests, and ImGui rendering. */
    void Tick(const input::InputFrame& input_frame, float delta_seconds);

    [[nodiscard]] const std::filesystem::path& ProjectRoot() const noexcept;
    [[nodiscard]] int32_t ActiveToolPort() const noexcept;
    [[nodiscard]] const SceneFrameData& Scene() const noexcept;

private:
    bool openOrSeedProject();
    bool findOrSeedStarterLevel();
    /** @brief Applies the level's start pose and time of day. */
    void applyLevelSettings();
    void handleShortcuts();
    void handleCommandLine(std::string_view line);
    void handleAssetOpened(const vy::IndexedAsset& asset);
    void drawPanels();
    void drawMainMenu();
    void drawViewportToolbar();
    [[nodiscard]] dd::ui::IconKind iconOfItem(const vy::AssetId& item_id);
    void drawPrimitivesPanel();
    void saveWorldStateToDisk();
    void loadWorldStateFromDisk();

    SvarogOptions options;
    std::filesystem::path projectRoot;
    std::filesystem::path stateFilePath;
    bool ownsTempProject{ false };
    bool initialized{ false };

    vy::TypeRegistry typeRegistry;
    vy::VerityHost host;
    vy::AssetIndex readIndex;
    bool hasReadIndex{ false };
    vy::AssetId activeLevelId{};
    vy::AssetId selectedItemId{};

    std::unique_ptr<vy::ui::WorldEditSession> editSession;
    vy::ui::LevelOutlinerPanel outlinerPanel;
    vy::ui::AssetBrowserPanel browserPanel;
    vy::ui::AssetInspectorPanel inspectorPanel;

    dd::ui::WidgetRegistry widgetRegistry;
    dd::ui::Inspector inspector;
    dd::ui::EditorShell shell;

    std::unique_ptr<vy::tools::VerityToolSet> verityTools;
    agent::ToolRegistry toolRegistry;
    agent::ToolServer toolServer;

    SvarogViewport viewport;
    SvarogGizmo gizmo;
    float timeOfDayHours{ 10.0f };
    int32_t contentFocusFrames{ 2 };
    int32_t lastStatusBoxCount{ -1 };
};
} // namespace svarog

#endif // !DIAMOND_DOGS_SVAROG_SVAROG_APP_HPP
