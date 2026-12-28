#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_START_EDITOR_UI_HPP
#define DIAMOND_DOGS_PLANETGEN_START_EDITOR_UI_HPP

#include "OutputLog.hpp"
#include "SimRunRunner.hpp"
#include "SphereTypes.hpp"
#include "StartPreviewMap.hpp"
#include "UiFrame.hpp"
#include "UiTheme.hpp"
#include "imgui.h"
#include <cstdint>
#include <filesystem>
#include <string_view>
#include <vector>

struct ImGuiFontSet;

namespace planet::start_editor
{

enum class ViewportMode : uint8_t
{
    Invalid = 0,
    StartPreview = 1,
    SimFrames = 2,
};

// Owns the start-state dials, live CPU preview map, background PlanetContinuumSphere runner,
// and EditorUi layout (Start Dials left, Planet Map right, Output Log bottom).
class StartEditorUi
{
public:
    StartEditorUi(const ImGuiFontSet& fonts,
                  std::filesystem::path continuum_exe,
                  std::filesystem::path capture_root);
    ~StartEditorUi();

    StartEditorUi(const StartEditorUi&) = delete;
    StartEditorUi& operator=(const StartEditorUi&) = delete;

    // Draws one ImGui frame inside ImGuiModule::BeginFrame / EndFrame.
    void Draw();
    void Log(dd::ui::LogLevel level, std::string_view text);

private:
    void drawDialsPanel();
    void drawMapPanel();
    void drawLogPanel();
    void drawPresetRow();
    void applyPreset(int32_t preset_index);
    void rebuildPreviewTexture();
    void updateSimPolling();
    void loadSelectedSimFrame();
    void uploadRgbaToTexture(ImTextureData*& io_tex,
                             int32_t width,
                             int32_t height,
                             std::span<const uint8_t> rgba);

    const ImGuiFontSet* fonts{ nullptr };
    std::filesystem::path continuumExe;
    std::filesystem::path captureRoot;
    dd::ui::UiTheme theme{};
    dd::ui::DataColorRegistry dataColors;
    dd::ui::OutputLog log;

    continuum::sphere::RunOptions options{};
    continuum::sphere::RunOptions defaults{};
    StartPreviewMap preview;
    SimRunRunner runner;

    PreviewLayer previewLayer{ PreviewLayer::Combined };
    ViewportMode viewportMode{ ViewportMode::StartPreview };
    bool showMantleOverlay{ false };
    int32_t activePreset{ 0 };
    bool presetEdited{ false };
    int32_t previewOrderChoice{ 0 }; // 0 = order 5 (fast), 1 = order 6 (sharp)
    int32_t simOrderChoice{ 0 };     // 0 = order 5 (~8s), 1 = order 6 (~21s)
    double waterOceans{ 0.80 };
    double simSpanMy{ 425.0 };
    int32_t runCounter{ 0 };

    std::vector<uint8_t> previewRgba;
    ImTextureData* previewTexture{ nullptr };

    std::vector<SimFrameEntry> simFrames;
    int32_t selectedFrame{ -1 };
    int32_t loadedFrame{ -1 };
    bool followLatestFrame{ true };
    bool playingFrames{ false };
    double playbackAccumSec{ 0.0 };
    double lastPollTimeSec{ 0.0 };
    std::vector<uint8_t> simFrameRgba;
    int32_t simFrameWidth{ 0 };
    int32_t simFrameHeight{ 0 };
    ImTextureData* simFrameTexture{ nullptr };

    double timeSeconds{ 0.0 };
    double lastTimeSeconds{ 0.0 };
    bool layoutBuilt{ false };
    bool previewDirty{ true };
    bool mantleDirty{ true };
    bool seaLevelDirty{ false };
};

}

#endif // !DIAMOND_DOGS_PLANETGEN_START_EDITOR_UI_HPP
