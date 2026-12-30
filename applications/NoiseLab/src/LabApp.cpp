#include "LabApp.hpp"
#include "ContentTypes.hpp"
#include "Device.hpp"
#include "Executor.hpp"
#include "FileBar.hpp"
#include "FileCommands.hpp"
#include "FramePlan.hpp"
#include "GpuBatch.hpp"
#include "GraphDocumentTypes.hpp"
#include "ImGuiModule.hpp"
#include "KindRegistry.hpp"
#include "LabBoot.hpp"
#include "LabGraph.hpp"
#include "LoomGraph.hpp"
#include "MemoryPressure.hpp"
#include "NodeInsert.hpp"
#include "NoiseKinds.hpp"
#include "PlatformSystem.hpp"
#include "PointLists.hpp"
#include "PreviewAtlas.hpp"
#include "RecoveryFolder.hpp"
#include "ResourceContext.hpp"
#include "RhiSystem.hpp"
#include "ScreenCapture.hpp"
#include "StarterGraph.hpp"
#include "UiFrame.hpp"
#include "UiTheme.hpp"
#include "UiTickPolicy.hpp"
#include "timing/FrameLimiter.hpp"
#include "timing/MonotonicClock.hpp"
#include <cstdint>
#include <imgui.h>
#include <algorithm>
#include <array>
#include <format>
#include <iostream>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace noise_lab
{

namespace
{
    constexpr int64_t k_TimeoutNs = 5'000'000'000;
    constexpr double k_MaxFramesPerSecond = 120.0;
    constexpr int64_t k_MemoryCheckNs = 1'000'000'000;
    // If a capture has not settled by this frame, arm it anyway so the image shows what stalled.
    constexpr int32_t k_LastCaptureFrame = 600;
    // Leave two frames between --edits mutations so some runs finish while others are superseded.
    constexpr int32_t k_FramesPerEdit = 3;
    // Inspector width in logical pixels at DPI scale 1.
    constexpr float k_PanelWidth = 340.0f;
    constexpr float k_FileBarHeight = 42.0f;

    [[nodiscard]] graphdoc::GraphSettings NoiseSettings();
    [[nodiscard]] std::expected<std::filesystem::path, PickResult> PickedFile(const FileDialogResult& result);
}

SystemFilePicker::SystemFilePicker(PlatformWindowSystem& _window) noexcept :
    window{ &_window }
{
}

std::expected<std::filesystem::path, PickResult> SystemFilePicker::PickOpen(const std::filesystem::path& folder)
{
    return PickedFile(window->AskOpenFile(FileDialogParams
    {
        .Title = "Open a noise graph",
        .FilterName = "Noise graphs",
        // every JSON file, because someone can have renamed one
        .FilterPattern = "*.json",
        .DefaultExtension = k_FileExtension,
        .Folder = folder,
        .FileName = {},
    }));
}

std::expected<std::filesystem::path, PickResult> SystemFilePicker::PickSave(const std::filesystem::path& folder,
                                                                            const std::filesystem::path& name)
{
    return PickedFile(window->AskSaveFile(FileDialogParams
    {
        .Title = "Save the noise graph",
        .FilterName = "Noise graphs",
        // Windows adds the ending of the pattern to a name without one
        .FilterPattern = "*.noise.json",
        .DefaultExtension = k_FileExtension,
        .Folder = folder,
        .FileName = name,
    }));
}

LabApp::Session::Session(cc::GpuBatch& batch, const cc::KindRegistry& registry) :
    Executor{ Scheduler, registry, Recipes, cc::GpuSeam{ .Batch = &batch, .Owner = &batch } },
    Binder{ batch, registry },
    Live{ std::in_place, Executor, Recipes, &Binder }
{
}

LabApp::LabApp(LabBoot& boot, const LabOptions& run_options, const cc::KindRegistry& registry, cc::GpuBatch& gpu_batch,
               loom::Graph& loom_graph, ImGuiModule& imgui_module, ScreenCapture& screen_capture) :
    platform{ &boot.Window.Platform() },
    resources{ &boot.Gpu.Resources() },
    options{ &run_options },
    batch{ &gpu_batch },
    graph{ &loom_graph },
    imgui{ &imgui_module },
    capture{ &screen_capture },
    inputAssembler{ 1024, 256 },
    renderer{ boot.Gpu.Resources(), *boot.Device.Rhi().GetDevice(), k_UiPass, k_LabAppImageCount },
    previews{ boot.Gpu.Resources(), loom_graph },
    session{ gpu_batch, registry },
    document{ registry, NoiseSettings() },
    parameterEdits{ document, &PlaceNewPoint },
    filePicker{ boot.Window.Platform() },
    files{ document, parameterEdits, filePicker, NoiseSettings(), graphdoc::RecoveryFolder{ run_options.RecoveryPath } },
    inspectorPanel{ document, parameterEdits },
    documentCanvas{ document, parameterEdits, *session.Live, session.Executor, previews,
                    static_cast<uint64_t>(imgui_loom::ToImTextureID(imgui_loom::AppTexture(0))) },
    theme{ dd::ui::MakeEditorTheme() }
{
    platform->SetInputAssembler(&inputAssembler);
    gpu_batch.AddReader(loom_graph);
    isReaderRegistered = true;
    dataColors.Set("Field2D", IM_COL32(104, 198, 168, 255));
    renderer.Attach(loom_graph);
    AddStarterGraph(document);

    if (options->EditCount > 0)
    {
        // Release images as soon as no node references them during stress runs.
        session.Executor.SetTransientBudget(0u);
    }
    else
    {
        applyExtent();
    }

    // Mark the initial starter graph (including any --extent override) clean so closing without edits does not prompt.
    files.MarkUnchanged();
}

LabApp::~LabApp()
{
    if (isReaderRegistered)
    {
        batch->RemoveReader(*graph);
        isReaderRegistered = false;
    }

    if (platform != nullptr)
    {
        platform->SetInputAssembler(nullptr);
    }
}

bool LabApp::Run()
{
    if (!previews.IsValid() || !openStartFile())
    {
        return false;
    }

    if (!runFrames())
    {
        files.KeepNow();

        return false;
    }

    if (!options->SavePath.empty() && !files.SaveTo(options->SavePath))
    {
        std::cerr << "NoiseLab: --save= could not write its file\n";

        return false;
    }

    return true;
}

bool LabApp::openStartFile()
{
    if (options->FilePath.empty())
    {
        files.OfferLeftWork();

        return true;
    }

    const bool isOpen = files.OpenPath(options->FilePath);

    if (const Question* const problems = files.Asked(); problems != nullptr)
    {
        std::cerr << "NoiseLab: " << problems->Title << "\n";

        for (const std::string& line : problems->Lines)
        {
            std::cerr << "    " << line << "\n";
        }
    }

    return isOpen;
}

bool LabApp::runFrames()
{
    foundation::FrameLimiter limiter{ k_MaxFramesPerSecond };
    auto last = std::chrono::steady_clock::now();
    int32_t submitted = 0;

    while (!handleClose() && (options->FrameLimit == 0 || submitted < options->FrameLimit))
    {
        const auto now = std::chrono::steady_clock::now();
        const std::chrono::duration<double> delta = now - last;
        last = now;
        inputAssembler.StartFrame();
        platform->Update();
        const input::InputFrame& inputFrame = inputAssembler.FinishFrame();
        imgui->FeedInput(inputFrame);
        editAtRandom();
        runPendingCommand();
        followDocument();
        tickContent(delta);
        tickUi();

        if (capture->IsWanted() && (isSettled() || submitted == k_LastCaptureFrame + options->EditCount * k_FramesPerEdit))
        {
            capture->Arm();
        }

        renderer.BeforeTick(*graph);
        const loom::TickResult result = graph->Tick(delta);
        renderer.AfterTick(*graph);
        previews.AfterTick();

        switch (result.Status)
        {
        case loom::TickStatus::Submitted:
            ++submitted;
            break;
        case loom::TickStatus::NoFrameSlot:
            if (!graph->WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs)))
            {
                std::cerr << "NoiseLab: no frame slot\n" << graph->ExplainLastTick();

                return false;
            }

            break;
        case loom::TickStatus::Failed:
        case loom::TickStatus::Invalid:
            std::cerr << "NoiseLab: Tick failed\n" << graph->ExplainLastTick();

            return false;
        default:
            break;
        }

        limiter.WaitNextFrame();
    }

    const UiTickCounts& ticks = policy.Counts();
    std::cout << std::format("NoiseLab: {} frames, {} of them drew the UI; {} nodes, {} runs\n", submitted,
                             ticks.Forced + ticks.Input + ticks.Animating + ticks.Idle, document.Nodes().size(),
                             session.Executor.RunsStarted());

    return true;
}

void LabApp::Stop()
{
    parameterEdits.Finish();

    if (isReaderRegistered)
    {
        batch->RemoveReader(*graph);
        isReaderRegistered = false;
    }

    session.Live.reset();
    session.Executor.Shutdown();

    while (!session.Executor.Idle())
    {
        session.Scheduler.Tick();
        batch->Tick(std::chrono::duration<double>{ 0.0 });
        // No more graph ticks will signal PendingValue() during shutdown drain.
        tickResources(graph->LastSubmit().Value);
        std::this_thread::yield();
    }

    session.Scheduler.Tick();
}

PreviewAtlas LabApp::TakePreviews()
{
    return std::move(previews);
}

bool LabApp::handleClose()
{
    if (!platform->ShouldWindowClose())
    {
        return false;
    }

    // Unattended --frames runs have no interactive user to answer a prompt.
    if (options->FrameLimit > 0 || files.MayQuit())
    {
        return true;
    }

    int32_t width = 0;
    int32_t height = 0;
    platform->GetFramebufferSize(width, height);

    if (width == 0 || height == 0)
    {
        // Minimized windows draw no UI frames, so allow clean closes immediately and flush recovery if dirty.
        if (!files.IsChanged())
        {
            return true;
        }

        files.KeepNow();
    }

    platform->SetWindowShouldClose(false);

    if (!pendingCommand.has_value() && files.Asked() == nullptr)
    {
        pendingCommand = FileCommand::Quit;
        pendingFrames = 0;
    }

    return false;
}

void LabApp::runPendingCommand()
{
    // A minimized window draws no UI, so the author would not see a question or an open value.
    if (pendingAnswer.has_value())
    {
        files.Answer(*std::exchange(pendingAnswer, std::nullopt));
    }
    else if (pendingCommand.has_value() && pendingFrames >= 2)
    {
        files.Run(*std::exchange(pendingCommand, std::nullopt));
    }

    if (files.MayQuit())
    {
        platform->SetWindowShouldClose(true);
    }

    files.Tick(foundation::MonotonicNanoseconds());
}

void LabApp::followDocument()
{
    if (shownGeneration != document.Generation())
    {
        shownGeneration = document.Generation();
        documentCanvas.Canvas().Select({});

        if (document.Nodes().empty())
        {
            // a fit would wait for the first node, and then move the canvas under the mouse
            documentCanvas.Canvas().SetView(dd::ui::CanvasView{});
        }
        else
        {
            documentCanvas.Canvas().FitNextFrame();
        }
    }

    std::string title = std::format("{}{} - NoiseLab", files.Name(), files.IsChanged() ? "*" : "");

    if (title != shownTitle)
    {
        shownTitle = std::move(title);
        platform->SetWindowTitle(shownTitle);
    }
}

void LabApp::applyExtent()
{
    if (options->Extent.has_value())
    {
        noise::GridArea area = *document.Settings().As<noise::GridArea>();
        area.Extent = *options->Extent;
        [[maybe_unused]] const graphdoc::EditResult result = document.SetSettings(cc::ParamsBox::Make(area));
    }
}

void LabApp::editAtRandom()
{
    if (editsMade < options->EditCount)
    {
        if (++framesSinceEdit >= k_FramesPerEdit)
        {
            parameterEdits.Finish();
            randomEdits.EditOnce(document);
            ++editsMade;
            framesSinceEdit = 0;
        }
    }
    else if (options->EditCount > 0 && !hasUndoneEdits)
    {
        parameterEdits.Finish();

        while (document.CanUndo())
        {
            document.Undo();
        }

        // Re-apply the starter graph step.
        document.Redo();
        applyExtent();
        documentCanvas.Canvas().FitNextFrame();
        hasUndoneEdits = true;
    }
}

void LabApp::tickResources(uint64_t reader_value)
{
    // Our graph must be first: ResourceContext::Tick reads only k_MaxConsumerTimelines (4) entries and drops the rest.
    std::vector<ConsumerTimelineValue> pending{ ConsumerTimelineValue{ graph->Timeline(), reader_value } };
    batch->AppendPendingValues(pending);
    resources->Tick(pending);
}

void LabApp::tickContent(std::chrono::duration<double> delta)
{
    const cc::Transience transience =
        document.IsStepOpen() ? cc::Transience::Transient : cc::Transience::Committed;

    for (const cc::Diagnostic& refusal : session.Live->Update(document, transience))
    {
        std::cerr << "NoiseLab: " << refusal.Message << "\n";
    }

    session.Scheduler.Tick();
    batch->Tick(delta);
    tickResources(graph->PendingValue());
    previews.Update(document, *session.Live, session.Executor, *batch);

    const int64_t now = foundation::MonotonicNanoseconds();

    if (now - lastMemoryCheck >= k_MemoryCheckNs)
    {
        lastMemoryCheck = now;
        memory = session.Executor.CheckMemory();

        if (memory.Pressure != cc::MemoryPressure::Normal)
        {
            files.KeepNow();
        }
    }
}

void LabApp::tickUi()
{
    const int64_t now = foundation::MonotonicNanoseconds();
    UiTickReason reason = UiTickReason::None;
    const bool hasNews = previews.Revision() != drawnPreviews || document.Revision() != drawnDocument;

    if (renderer.ReadyForFrame(*graph))
    {
        const UiTickSignals signals
        {
            .Forced = isDropped || hasNews || pendingCommand.has_value() || hasDrawnQuestion != (files.Asked() != nullptr),
            .Input = imgui->HasPendingInput(),
            .Animating = imgui->IsInteracting() || documentCanvas.Canvas().IsDragging() || documentCanvas.IsWorking(),
        };
        reason = policy.Decide(signals, now);
    }

    if (reason != UiTickReason::None)
    {
        drawnPreviews = previews.Revision();
        drawnDocument = document.Revision();
        imgui->BeginFrame();
        drawUi();
        isDropped = !renderer.Update(*graph, imgui->EndFrame());
    }

    policy.MarkFrame(reason, now);
}

void LabApp::drawUi()
{
    const ImGuiStyle& style = ImGui::GetStyle();
    const dd::ui::Frame frame
    {
        .Theme = &theme,
        .Fonts = &imgui->Fonts(),
        .DataColors = &dataColors,
        .Proposals = nullptr,
        .DpiScale = style.FontScaleMain * style.FontScaleDpi,
        .TimeSeconds = ImGui::GetTime(),
    };
    const dd::ui::FrameScope scope{ frame };
    dd::ui::ApplyImGuiTheme(theme);
    handleShortcuts();
    ++pendingFrames;

    const bool applyViewOpts = !std::exchange(hasAppliedViewOptions, true);

    if (applyViewOpts)
    {
        applyInitialInsert();
    }

    // Sync canvas node descriptions before drawPanel() so newly inserted nodes and updated diagnostics appear immediately.
    documentCanvas.Sync();

    if (applyViewOpts)
    {
        applyInitialSelectionAndMenu();
    }

    const ImGuiViewport& viewport = *ImGui::GetMainViewport();
    const float panelWidth = std::min(dd::ui::Px(k_PanelWidth), viewport.WorkSize.x * 0.5f);
    // Draw the panel before the canvas so clicking the canvas commits any active text edit in the panel.
    drawPanel(viewport, panelWidth);

    const float barHeight = dd::ui::Px(k_FileBarHeight);
    drawFileBar(viewport, viewport.WorkSize.x - panelWidth, barHeight);

    ImGui::SetNextWindowPos(ImVec2{ viewport.WorkPos.x, viewport.WorkPos.y + barHeight });
    ImGui::SetNextWindowSize(ImVec2{ viewport.WorkSize.x - panelWidth, viewport.WorkSize.y - barHeight });
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{ 0.0f, 0.0f });
    ImGui::Begin("Graph", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::PopStyleVar();
    documentCanvas.Draw();
    drawStatus(viewport);
    ImGui::End();
    drawQuestion();
}

void LabApp::drawFileBar(const ImGuiViewport& viewport, float width, float height)
{
    ImGui::SetNextWindowPos(viewport.WorkPos);
    ImGui::SetNextWindowSize(ImVec2{ width, height });
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{ dd::ui::Px(theme.Spacing.Space2), 0.0f });
    ImGui::Begin("File", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoNav);
    ImGui::PopStyleVar();

    if (const std::optional<FileCommand> pressed = DrawFileBar(files.Name(), files.IsChanged());
        pressed.has_value() && !pendingCommand.has_value())
    {
        pendingCommand = pressed;
        pendingFrames = 0;
    }

    ImGui::End();
}

void LabApp::drawQuestion()
{
    const Question* const question = files.Asked();
    hasDrawnQuestion = question != nullptr;

    if (question != nullptr)
    {
        // the answer can open a dialog of the system, which blocks, so it waits for the end of the ImGui frame
        pendingAnswer = DrawQuestion(*question);
    }
}

void LabApp::drawPanel(const ImGuiViewport& viewport, float width)
{
    const float margin = dd::ui::Px(theme.Spacing.PanelMargin);
    ImGui::SetNextWindowPos(ImVec2{ viewport.WorkPos.x + viewport.WorkSize.x - width, viewport.WorkPos.y });
    ImGui::SetNextWindowSize(ImVec2{ width, viewport.WorkSize.y });
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{ margin, margin });
    ImGui::Begin("Values", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar();
    const std::span<const uint64_t> selection = documentCanvas.Canvas().Selection();
    inspectorPanel.Draw(selection, selection.size() == 1 ? documentCanvas.Shown(selection.front()) : nullptr);
    const ImVec2 panelPos = ImGui::GetWindowPos();
    const ImVec2 panelSize = ImGui::GetWindowSize();
    ImGui::GetWindowDrawList()->AddLine(panelPos, ImVec2{ panelPos.x, panelPos.y + panelSize.y }, theme.Colors.LineWeak,
                                        1.0f);
    ImGui::End();
}

void LabApp::applyInitialInsert()
{
    if (const std::optional<cc::KindId> kind = document.Kinds().Find(options->AddedKind); kind.has_value())
    {
        parameterEdits.Finish();
        const graphdoc::NodeId added = InsertNode(document, *kind, { 760.0f, 40.0f }, std::nullopt);
        const std::array<uint64_t, 1> selection{ added.Value };
        documentCanvas.Canvas().Select(selection);
    }
}

void LabApp::applyInitialSelectionAndMenu()
{
    if (!options->SelectedTitle.empty())
    {
        for (const graphdoc::DocumentNode& node : document.Nodes())
        {
            const dd::ui::CanvasNode* const shown = documentCanvas.Shown(node.Id.Value);

            if (shown != nullptr && shown->Title == options->SelectedTitle)
            {
                const std::array<uint64_t, 1> selection{ node.Id.Value };
                documentCanvas.Canvas().Select(selection);

                break;
            }
        }
    }

    if (options->OpensMenu)
    {
        documentCanvas.OpenMenu();
    }
}

void LabApp::drawStatus(const ImGuiViewport& viewport)
{
    const noise::GridArea& area = *document.Settings().As<noise::GridArea>();
    std::string text = std::format("{} nodes   {} x {}   extent {:g}", document.Nodes().size(), area.Width,
                                   area.Height, area.Extent);
    uint32_t color = theme.Colors.TextHint;

    if (!session.Live->Refusal().empty())
    {
        text = session.Live->Refusal().front().Message;
        color = theme.Colors.Warning;
    }
    else if (files.IsKeepingBroken())
    {
        text = "Autosave failed; save the graph manually.";
        color = theme.Colors.Warning;
    }
    else if (memory.Pressure != cc::MemoryPressure::Normal && memory.Pressure != cc::MemoryPressure::Invalid)
    {
        text = cc::MessageOf(memory);
        color = theme.Colors.Warning;
    }

    const dd::ui::ResolvedFont font = dd::ui::ResolveFont(dd::ui::TextRole::Unit);
    ImFont* const drawFont = font.Font != nullptr ? font.Font : ImGui::GetFont();
    const ImVec2 textSize =
        drawFont->CalcTextSizeA(font.Size, FLT_MAX, 0.0f, text.data(), text.data() + text.size());
    const float padX = dd::ui::Px(10.0f);
    const float padY = dd::ui::Px(4.0f);
    const float margin = dd::ui::Px(12.0f);
    const ImVec2 pillMin{ viewport.WorkPos.x + margin,
                          viewport.WorkPos.y + viewport.WorkSize.y - margin - textSize.y - padY * 2.0f };
    const ImVec2 pillMax{ pillMin.x + textSize.x + padX * 2.0f, pillMin.y + textSize.y + padY * 2.0f };
    const float pillRadius = dd::ui::Px(theme.Spacing.Radius);
    ImDrawList* const list = ImGui::GetWindowDrawList();
    list->AddRectFilled(pillMin, pillMax, dd::ui::WithAlpha(theme.Colors.Surface, 0.85f), pillRadius);
    list->AddRect(pillMin, pillMax, theme.Colors.LineWeak, pillRadius, 1.0f);
    list->AddText(drawFont, font.Size, ImVec2{ pillMin.x + padX, pillMin.y + padY }, color, text.data(),
                  text.data() + text.size());
}

void LabApp::handleShortcuts()
{
    if (files.Asked() != nullptr)
    {
        return;
    }

    if (const std::optional<FileCommand> pressed = PressedFileCommand();
        pressed.has_value() && !pendingCommand.has_value() && !documentCanvas.Canvas().IsDragging())
    {
        // Clear focus so any active text field in the Inspector commits before the file command runs.
        ImGui::SetWindowFocus(nullptr);
        pendingCommand = pressed;
        pendingFrames = 0;
    }

    if (ImGui::GetIO().WantTextInput || documentCanvas.Canvas().IsDragging())
    {
        return;
    }

    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_D))
    {
        documentCanvas.DuplicateSelected();
    }

    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Z))
    {
        document.Undo();
    }

    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Y) ||
        ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Z))
    {
        document.Redo();
    }
}

bool LabApp::isSettled()
{
    constexpr int32_t k_QuietFrames = 10;
    const bool isQuiet = drawnPreviews > 0 && !previews.IsBehind() && !documentCanvas.IsWorking() &&
                         drawnPreviews == previews.Revision() && !isDropped &&
                         (options->EditCount == 0 || hasUndoneEdits);
    quietFrames = isQuiet ? quietFrames + 1 : 0;

    return quietFrames > k_QuietFrames;
}

namespace
{
    graphdoc::GraphSettings NoiseSettings()
    {
        return graphdoc::GraphSettings
        {
            .Value = cc::ParamsBox::Make(noise::GridArea{}),
            .Apply = &noise::WithGridArea,
            .ReplacedField = "Grid",
        };
    }

    std::expected<std::filesystem::path, PickResult> PickedFile(const FileDialogResult& result)
    {
        switch (result.Status)
        {
        case FileDialogStatus::Chosen:
            return result.File;
        case FileDialogStatus::Cancelled:
            return std::unexpected(PickResult::Cancelled);
        default:
            return std::unexpected(PickResult::Failed);
        }
    }
}

}
