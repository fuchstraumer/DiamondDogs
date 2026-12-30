#pragma once
#ifndef DIAMOND_DOGS_NOISE_LAB_LAB_APP_HPP
#define DIAMOND_DOGS_NOISE_LAB_LAB_APP_HPP
#include "DocumentCanvas.hpp"
#include "Executor.hpp"
#include "FileCommands.hpp"
#include "GpuGraphBinder.hpp"
#include "GraphDocument.hpp"
#include "ImGuiLoomRenderer.hpp"
#include "InputFrame.hpp"
#include "InspectorPanel.hpp"
#include "LiveGraph.hpp"
#include "ParameterEdits.hpp"
#include "PreviewAtlas.hpp"
#include "RandomEdits.hpp"
#include "RecipeTable.hpp"
#include "UiFrame.hpp"
#include "UiTheme.hpp"
#include "UiTickPolicy.hpp"
#include "async/Scheduler.hpp"
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>

class ImGuiModule;
class PlatformWindowSystem;
class ResourceContext;
struct ImGuiViewport;

namespace cc
{
    class GpuBatch;
    class KindRegistry;
}

namespace loom
{
    class Graph;
}

namespace noise_lab
{

struct LabBoot;
class ScreenCapture;

struct LabOptions
{
    // 0 runs until the window closes.
    int32_t FrameLimit{ 0 };
    std::string CaptureName;
    std::optional<float> PaperWhiteNits;
    int32_t EditCount{ 0 };
    std::optional<float> Extent;
    std::string SelectedTitle;
    std::string AddedKind;
    bool OpensMenu{ false };
    std::filesystem::path FilePath;
    // Saves here when the app ends.
    std::filesystem::path SavePath;
    // Where changed work is kept for a crash. Empty keeps nothing.
    std::filesystem::path RecoveryPath;
};

/** The dialogs of the system. */
class SystemFilePicker final : public FilePicker
{
public:
    explicit SystemFilePicker(PlatformWindowSystem& _window) noexcept;

    [[nodiscard]] std::expected<std::filesystem::path, PickResult> PickOpen(const std::filesystem::path& folder) override;
    [[nodiscard]] std::expected<std::filesystem::path, PickResult> PickSave(const std::filesystem::path& folder,
                                                                            const std::filesystem::path& name) override;

private:
    PlatformWindowSystem* window{ nullptr };
};

/** Interactive NoiseLab frame loop owning the editing session, UI panels, preview atlas, and input ingress. */
class LabApp
{
public:
    LabApp(LabBoot& boot, const LabOptions& run_options, const cc::KindRegistry& registry, cc::GpuBatch& gpu_batch,
           loom::Graph& loom_graph, ImGuiModule& imgui_module, ScreenCapture& screen_capture);
    ~LabApp();

    LabApp(const LabApp&) = delete;
    LabApp& operator=(const LabApp&) = delete;

    // Runs until the author quits or FrameLimit is reached; returns false on a failure.
    [[nodiscard]] bool Run();
    // Drains all active content runs and unregisters the reader graph. Call after WaitDeviceIdle(), while batch and
    // graph still exist.
    void Stop();
    // Transfers PreviewAtlas ownership so it can be destroyed after the Loom graph is released.
    [[nodiscard]] PreviewAtlas TakePreviews();

private:
    // Runtime session for the document; must be destroyed before GpuBatch.
    struct Session
    {
        Session(cc::GpuBatch& batch, const cc::KindRegistry& registry);

        foundation::Scheduler Scheduler;
        cc::RecipeTable Recipes;
        cc::Executor Executor;
        graphdoc::GpuGraphBinder Binder;
        std::optional<graphdoc::LiveGraph> Live;
    };

    [[nodiscard]] bool openStartFile();
    [[nodiscard]] bool runFrames();
    // Returns true when the loop must end. Asks about unsaved work first.
    [[nodiscard]] bool handleClose();
    // Runs a file command when the panel has committed the value that the author was typing.
    void runPendingCommand();
    void followDocument();
    void drawFileBar(const ImGuiViewport& viewport, float width, float height);
    void drawQuestion();
    void applyExtent();
    void editAtRandom();
    void tickResources(uint64_t reader_value);
    void tickContent(std::chrono::duration<double> delta);
    void tickUi();
    void drawUi();
    void drawPanel(const ImGuiViewport& viewport, float width);
    void applyInitialInsert();
    void applyInitialSelectionAndMenu();
    void drawStatus(const ImGuiViewport& viewport);
    void handleShortcuts();
    [[nodiscard]] bool isSettled();

    PlatformWindowSystem* platform{ nullptr };
    ResourceContext* resources{ nullptr };
    const LabOptions* options{ nullptr };
    cc::GpuBatch* batch{ nullptr };
    loom::Graph* graph{ nullptr };
    ImGuiModule* imgui{ nullptr };
    ScreenCapture* capture{ nullptr };
    input::FrameAssembler inputAssembler;
    imgui_loom::Renderer renderer;
    PreviewAtlas previews;
    Session session;
    graphdoc::GraphDocument document;
    ParameterEdits parameterEdits;
    SystemFilePicker filePicker;
    FileCommands files;
    InspectorPanel inspectorPanel;
    DocumentCanvas documentCanvas;
    dd::ui::UiTheme theme;
    dd::ui::DataColorRegistry dataColors;
    UiTickPolicy policy{ UiTickPolicy::k_DefaultIntervals };
    cc::MemoryReport memory;
    int64_t lastMemoryCheck{ 0 };
    uint64_t drawnPreviews{ 0 };
    uint64_t drawnDocument{ 0 };
    bool isDropped{ false };
    bool isReaderRegistered{ false };
    int32_t quietFrames{ 0 };
    RandomEdits randomEdits{ 1u };
    int32_t editsMade{ 0 };
    int32_t framesSinceEdit{ 0 };
    bool hasUndoneEdits{ false };
    bool hasAppliedViewOptions{ false };
    std::optional<FileCommand> pendingCommand;
    // UI frames since the command was given. The panel needs one to commit its value.
    int32_t pendingFrames{ 0 };
    std::optional<int32_t> pendingAnswer;
    uint64_t shownGeneration{ 0 };
    std::string shownTitle;
    bool hasDrawnQuestion{ false };
};

}

#endif // !DIAMOND_DOGS_NOISE_LAB_LAB_APP_HPP
