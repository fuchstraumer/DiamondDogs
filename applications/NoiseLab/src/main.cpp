#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "Device.hpp"
#include "DeviceCapability.hpp"
#include "DeviceConfig.hpp"
#include "DeviceFilter.hpp"
#include "DeviceRequirements.hpp"
#include "DisplayTarget.hpp"
#include "DocumentCanvas.hpp"
#include "Executor.hpp"
#include "FrameCapture.hpp"
#include "FrameTarget.hpp"
#include "GpuBatch.hpp"
#include "GpuGraphBinder.hpp"
#include "GraphBuilder.hpp"
#include "GraphDocument.hpp"
#include "ImGuiLoomRenderer.hpp"
#include "ImGuiModule.hpp"
#include "InspectorPanel.hpp"
#include "KindRegistry.hpp"
#include "LabGraph.hpp"
#include "LiveGraph.hpp"
#include "LoadedBundle.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomGraph.hpp"
#include "NodeInsert.hpp"
#include "NoiseKinds.hpp"
#include "ParameterEdits.hpp"
#include "PassBuilders.hpp"
#include "PlatformSystem.hpp"
#include "PlatformTypes.hpp"
#include "PointLists.hpp"
#include "PreviewAtlas.hpp"
#include "RandomEdits.hpp"
#include "RecipeTable.hpp"
#include "RecordContext.hpp"
#include "ResourceContext.hpp"
#include "RhiSystem.hpp"
#include "SpineNeeds.hpp"
#include "StarterGraph.hpp"
#include "Swapchain.hpp"
#include "SwapchainFrameTarget.hpp"
#include "UiFrame.hpp"
#include "UiTheme.hpp"
#include "UiTickPolicy.hpp"
#include "WindowedBoot.hpp"
#include "async/Scheduler.hpp"
#include "process/CrashReport.hpp"
#include "timing/FrameLimiter.hpp"
#include "timing/MonotonicClock.hpp"
#include "utility/Delegate.hpp"
#include <imgui.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

// NoiseLab (README.md): a noise graph from nodes, each with a live picture.
// --frames=N ends after N frames. --capture=<file stem> writes captures/<stem>.png once every picture is ready.
// --paper-white=<nits> sets the white of the UI; a capture encodes nits / 80, so its colors are the theme's at 80.
// --extent=<x> sets the width of the area that the noise covers; with --edits, only after the undo.
// For captures: --select=<title> selects the first node with this title, --add=<kind> adds a node and selects it, and
// --menu opens the menu that adds nodes.
// --edits=N makes N random edits with no cache, one in every third frame, and then undoes all of them.
namespace
{
    constexpr int32_t k_FrameSlots = 2;
    constexpr double k_SettleSeconds = 0.1;
    constexpr int64_t k_TimeoutNs = 5'000'000'000;
    constexpr double k_MaxFramesPerSecond = 120.0;
    constexpr int64_t k_MemoryCheckNs = 1'000'000'000;
    // a capture that is not ready by then shows what is wrong
    constexpr int32_t k_LastCaptureFrame = 600;
    // --edits: two frames in between, so that many edits finish and many others are overtaken by the next one
    constexpr int32_t k_FramesPerEdit = 3;
    // in pixels at a DPI scale of 1
    constexpr float k_PanelWidth = 340.0f;
    constexpr loom::PassKey k_CapturePass{ "NoiseLab.Capture" };

    constexpr bootstrap::BundleRequest k_Bundles[]
    {
        bootstrap::BundleRequest
        {
            .FileName = "NoiseLab.ldmanifest",
            .BuildTreePath = NOISE_LAB_MANIFEST,
            .Profile = rhi::k_SpirvProfileName,
        },
    };

    struct Options
    {
        // 0 runs until the window closes
        int32_t FrameLimit{ 0 };
        std::string CaptureName;
        std::optional<float> PaperWhiteNits;
        int32_t EditCount{ 0 };
        std::optional<float> Extent;
        std::string SelectedTitle;
        std::string AddedKind;
        bool OpensMenu{ false };
    };

    [[nodiscard]] std::optional<Options> ParseOptions(int argc, char* argv[]);
    [[nodiscard]] color::DisplayEncoding EncodingOf(const Swapchain& swapchain) noexcept;
    [[nodiscard]] capture::CaptureEncoding CaptureEncodingOf(const Swapchain& swapchain) noexcept;
    [[nodiscard]] std::vector<bootstrap::Need> AppNeeds();
    void PrintDiagnostics(const loom::CollectingSink& sink);

    // Copies the screen of one frame to a file.
    class ScreenCapture
    {
    public:
        ScreenCapture(ResourceContext& resources, const Swapchain& swapchain, std::string file_stem) :
            target{ &swapchain },
            stem{ std::move(file_stem) },
            writer{ resources, 1u, Folder(), 1u }
        {
        }

        [[nodiscard]] bool IsWanted() const noexcept
        {
            return !stem.empty() && !isRecorded;
        }

        void Arm() noexcept
        {
            isArmed = true;
        }

        void Record(loom::RecordContext& context)
        {
            const std::optional<loom::AcquiredTarget> acquired =
                isArmed ? context.TargetOf(noise_lab::k_Screen) : std::nullopt;

            if (!acquired.has_value())
            {
                return;
            }

            isArmed = false;
            capture::CaptureSource source{};
            source.Image = acquired->Image;
            source.Width = static_cast<uint32_t>(acquired->Extent.Width);
            source.Height = static_cast<uint32_t>(acquired->Extent.Height);
            source.Format = target->ImageFormat();
            source.Encoding = CaptureEncodingOf(*target);
            source.CurrentLayout = rhi::ImageLayout::TransferSource;
            source.SrcStages = rhi::PipelineStage::Copy;
            source.SrcAccess = rhi::Access::None;
            source.FinalLayout = rhi::ImageLayout::TransferSource;
            source.DstStages = rhi::PipelineStage::Copy;
            source.DstAccess = rhi::Access::None;
            isRecorded = writer.RecordCopy(context.CommandBuffer(), 0u, source, stem);
        }

        // False if a wanted capture was not written.
        [[nodiscard]] bool Finish()
        {
            writer.Flush();

            return stem.empty() || (isRecorded && writer.WrittenCount() == 1u);
        }

    private:
        [[nodiscard]] static std::filesystem::path Folder()
        {
            const std::filesystem::path folder{ "captures" };
            std::error_code error;
            std::filesystem::create_directories(folder, error);

            return folder;
        }

        const Swapchain* target{ nullptr };
        std::string stem;
        capture::FrameCapture writer;
        bool isArmed{ false };
        bool isRecorded{ false };
    };

    std::unique_ptr<loom::Graph> BuildGraph(WindowedBoot& boot, const loom::CompileInputs& inputs,
                                            loom::SwapchainFrameTarget& target, ScreenCapture& screen_capture,
                                            color::DisplayEncoding encoding, loom::CollectingSink& sink)
    {
        loom::GraphBuilder builder{ "NoiseLab.Graph", "NoiseLab.Shaders" };
        noise_lab::DeclareLabGraph(builder, encoding);

        const auto capturePass = [&screen_capture](loom::RecordBuilder& pass)
        {
            pass.Uses(noise_lab::k_Screen, loom::ResourceAccess::Read, loom::ImageUse::TransferSource);
            pass.Record(Delegate<void(loom::RecordContext&)>::Create<ScreenCapture, &ScreenCapture::Record>(&screen_capture));
        };
        builder.AddRecord(k_CapturePass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, capturePass);

        std::optional<loom::CompiledGraph> compiled = loom::Compile(builder, inputs, sink);

        if (!compiled.has_value())
        {
            std::cerr << "NoiseLab: Compile failed\n";
            PrintDiagnostics(sink);

            return nullptr;
        }

        const loom::FrameTargetBinding binding{ .Key = noise_lab::k_Screen, .Target = target };
        const loom::RealizeInputs realizeInputs
        {
            .Resources = boot.Gpu.Resources(),
            .Device = *boot.Device.Rhi().GetDevice(),
            .FrameSlots = k_FrameSlots,
            .Timestamps = loom::PassTimestamps::Off,
            .Aliasing = loom::MemoryAliasing::On,
            .Sink = sink,
            .FrameTargets = std::span{ &binding, 1u },
            .TargetSettleSeconds = k_SettleSeconds,
        };
        loom::RealizeResult realized = loom::Graph::Realize(std::move(*compiled), realizeInputs);

        if (!realized.has_value())
        {
            std::cerr << std::format("NoiseLab: Realize refused the graph: {}\n", loom::ToString(realized.error()));

            return nullptr;
        }

        return std::move(*realized);
    }

    // The runtime of the document. It must go before the batch.
    struct Session
    {
        Session(cc::GpuBatch& batch, const cc::KindRegistry& registry) :
            Executor{ Scheduler, registry, Recipes, cc::GpuSeam{ .Batch = &batch, .Owner = &batch } },
            Binder{ batch, registry },
            Live{ std::in_place, Executor, Recipes, &Binder }
        {
        }

        foundation::Scheduler Scheduler;
        cc::RecipeTable Recipes;
        cc::Executor Executor;
        graphdoc::GpuGraphBinder Binder;
        std::optional<graphdoc::LiveGraph> Live;
    };

    class Lab
    {
    public:
        Lab(WindowedBoot& boot, const Options& run_options, const cc::KindRegistry& registry, cc::GpuBatch& gpu_batch,
            loom::Graph& loom_graph, ImGuiModule& imgui_module, ScreenCapture& screen_capture) :
            platform{ &boot.Window.Platform() },
            resources{ &boot.Gpu.Resources() },
            options{ &run_options },
            batch{ &gpu_batch },
            graph{ &loom_graph },
            imgui{ &imgui_module },
            capture{ &screen_capture },
            renderer{ boot.Gpu.Resources(), *boot.Device.Rhi().GetDevice(), noise_lab::k_UiPass, 1 },
            previews{ boot.Gpu.Resources(), loom_graph },
            session{ gpu_batch, registry },
            document{ registry, graphdoc::GraphSettings{ .Value = cc::ParamsBox::Make(noise::GridArea{}),
                                                         .Apply = &noise::WithGridArea } },
            parameterEdits{ document, &noise_lab::PlaceNewPoint },
            inspectorPanel{ document, parameterEdits },
            documentCanvas{ document, parameterEdits, *session.Live, session.Executor, previews,
                            static_cast<uint64_t>(imgui_loom::ToImTextureID(imgui_loom::AppTexture(0))) },
            theme{ dd::ui::MakeEditorTheme() }
        {
            gpu_batch.AddReader(loom_graph);
            dataColors.Set("Field2D", IM_COL32(104, 198, 168, 255));
            renderer.Attach(loom_graph);
            noise_lab::AddStarterGraph(document);

            if (options->EditCount > 0)
            {
                // every image goes as soon as no node shows it
                session.Executor.SetTransientBudget(0u);
            }
            else
            {
                applyExtent();
            }
        }

        // Returns false if a frame failed.
        [[nodiscard]] bool Run()
        {
            if (!previews.IsValid())
            {
                return false;
            }

            foundation::FrameLimiter limiter{ k_MaxFramesPerSecond };
            auto last = std::chrono::steady_clock::now();
            int32_t submitted = 0;

            while (!platform->ShouldWindowClose() && (options->FrameLimit == 0 || submitted < options->FrameLimit))
            {
                const auto now = std::chrono::steady_clock::now();
                const std::chrono::duration<double> delta = now - last;
                last = now;
                platform->Update();
                editAtRandom();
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

        // Ends every run. The GPU must be idle, and the batch and the graph must still exist.
        void Stop()
        {
            session.Live.reset();
            session.Executor.Shutdown();

            while (!session.Executor.Idle())
            {
                session.Scheduler.Tick();
                batch->Tick(std::chrono::duration<double>{ 0.0 });
                // nothing submits the pending value any more
                tickResources(graph->LastSubmit().Value);
                std::this_thread::yield();
            }

            session.Scheduler.Tick();
        }

        // After the graph is gone.
        [[nodiscard]] noise_lab::PreviewAtlas TakePreviews()
        {
            return std::move(previews);
        }

    private:
        void applyExtent()
        {
            if (options->Extent.has_value())
            {
                noise::GridArea area = *document.Settings().As<noise::GridArea>();
                area.Extent = *options->Extent;
                [[maybe_unused]] const graphdoc::EditResult result = document.SetSettings(cc::ParamsBox::Make(area));
            }
        }

        void editAtRandom()
        {
            if (editsMade < options->EditCount)
            {
                if (++framesSinceEdit >= k_FramesPerEdit)
                {
                    randomEdits.EditOnce(document);
                    ++editsMade;
                    framesSinceEdit = 0;
                }
            }
            else if (options->EditCount > 0 && !hasUndoneEdits)
            {
                while (document.CanUndo())
                {
                    document.Undo();
                }

                // the first step made the starter graph
                document.Redo();
                applyExtent();
                documentCanvas.Canvas().FitNextFrame();
                hasUndoneEdits = true;
            }
        }

        // cc's images are destroyed only after our graph's timeline reaches reader_value.
        void tickResources(uint64_t reader_value)
        {
            // Our graph must be the first one: ResourceContext reads only four values and silently drops the rest.
            std::vector<ConsumerTimelineValue> pending{ ConsumerTimelineValue{ graph->Timeline(), reader_value } };
            batch->AppendPendingValues(pending);
            resources->Tick(pending);
        }

        void tickContent(std::chrono::duration<double> delta)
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
            }
        }

        void tickUi()
        {
            const int64_t now = foundation::MonotonicNanoseconds();
            UiTickReason reason = UiTickReason::None;
            const bool hasNews = previews.Revision() != drawnPreviews || document.Revision() != drawnDocument;

            if (renderer.ReadyForFrame(*graph))
            {
                const UiTickSignals signals
                {
                    .Forced = isDropped || hasNews,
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

        void drawUi()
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

            const ImGuiViewport& viewport = *ImGui::GetMainViewport();
            const float panelWidth = std::min(dd::ui::Px(k_PanelWidth), viewport.WorkSize.x * 0.5f);
            // before the canvas, so that a click there first ends what the author typed here
            drawPanel(viewport, panelWidth);

            ImGui::SetNextWindowPos(viewport.WorkPos);
            ImGui::SetNextWindowSize(ImVec2{ viewport.WorkSize.x - panelWidth, viewport.WorkSize.y });
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{ 0.0f, 0.0f });
            ImGui::Begin("Graph", nullptr,
                         ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                             ImGuiWindowFlags_NoBringToFrontOnFocus);
            ImGui::PopStyleVar();
            documentCanvas.Draw();
            applyViewOptions();
            drawStatus(viewport);
            ImGui::End();
        }

        void drawPanel(const ImGuiViewport& viewport, float width)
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
            ImGui::End();
        }

        // --select, --add and --menu, once
        void applyViewOptions()
        {
            if (std::exchange(hasViewOptions, true))
            {
                return;
            }

            if (const std::optional<cc::KindId> kind = document.Kinds().Find(options->AddedKind); kind.has_value())
            {
                const graphdoc::NodeId added = noise_lab::InsertNode(document, *kind, { 760.0f, 40.0f }, std::nullopt);
                const std::array<uint64_t, 1> selection{ added.Value };
                documentCanvas.Canvas().Select(selection);
            }

            for (const graphdoc::DocumentNode& node : document.Nodes())
            {
                if (!options->SelectedTitle.empty() && documentCanvas.Shown(node.Id.Value)->Title == options->SelectedTitle)
                {
                    const std::array<uint64_t, 1> selection{ node.Id.Value };
                    documentCanvas.Canvas().Select(selection);

                    break;
                }
            }

            if (options->OpensMenu)
            {
                documentCanvas.OpenMenu();
            }
        }

        // One quiet line over the canvas. A problem that the author cannot see on a node is in the warning color.
        void drawStatus(const ImGuiViewport& viewport)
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
            else if (memory.Pressure != cc::MemoryPressure::Normal && memory.Pressure != cc::MemoryPressure::Invalid)
            {
                text = cc::MessageOf(memory);
                color = theme.Colors.Warning;
            }

            const dd::ui::ResolvedFont font = dd::ui::ResolveFont(dd::ui::TextRole::Unit);
            const float margin = dd::ui::Px(theme.Spacing.Space4);
            const ImVec2 position{ viewport.WorkPos.x + margin, viewport.WorkPos.y + viewport.WorkSize.y - margin - font.Size };
            ImGui::GetWindowDrawList()->AddText(font.Font, font.Size, position, color, text.data(), text.data() + text.size());
        }

        void handleShortcuts()
        {
            if (ImGui::GetIO().WantTextInput || documentCanvas.Canvas().IsDragging())
            {
                return;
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

        // Every node has its final picture, and the UI shows it.
        [[nodiscard]] bool isSettled()
        {
            constexpr int32_t k_QuietFrames = 10;
            const bool isQuiet = drawnPreviews > 0 && !previews.IsBehind() && !documentCanvas.IsWorking() &&
                                 drawnPreviews == previews.Revision() && !isDropped &&
                                 (options->EditCount == 0 || hasUndoneEdits);
            quietFrames = isQuiet ? quietFrames + 1 : 0;

            return quietFrames > k_QuietFrames;
        }

        PlatformWindowSystem* platform{ nullptr };
        ResourceContext* resources{ nullptr };
        const Options* options{ nullptr };
        cc::GpuBatch* batch{ nullptr };
        loom::Graph* graph{ nullptr };
        ImGuiModule* imgui{ nullptr };
        ScreenCapture* capture{ nullptr };
        imgui_loom::Renderer renderer;
        noise_lab::PreviewAtlas previews;
        Session session;
        graphdoc::GraphDocument document;
        noise_lab::ParameterEdits parameterEdits;
        noise_lab::InspectorPanel inspectorPanel;
        noise_lab::DocumentCanvas documentCanvas;
        dd::ui::UiTheme theme;
        dd::ui::DataColorRegistry dataColors;
        UiTickPolicy policy{ UiTickPolicy::k_DefaultIntervals };
        cc::MemoryReport memory;
        int64_t lastMemoryCheck{ 0 };
        uint64_t drawnPreviews{ 0 };
        uint64_t drawnDocument{ 0 };
        bool isDropped{ false };
        int32_t quietFrames{ 0 };
        noise_lab::RandomEdits randomEdits{ 1u };
        int32_t editsMade{ 0 };
        int32_t framesSinceEdit{ 0 };
        bool hasUndoneEdits{ false };
        bool hasViewOptions{ false };
    };

    int32_t RunLab(WindowedBoot& boot, const Options& options)
    {
        PlatformWindowSystem& platform = boot.Window.Platform();
        ResourceContext& resources = boot.Gpu.Resources();
        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        Swapchain& swapchain = *platform.GetActiveSwapchain();
        const bootstrap::DeviceFilter filter = boot.Device.Filter();
        const loom::CompileInputs compileInputs
        {
            .Bundle = boot.Content.Bundles().front().Bundle,
            .Supports = filter.Supports,
            .SupportsUser = filter.User,
            .ShaderLimits = loom::ShaderLimitsOf(device),
            .Limits = loom::LayoutLimitsOf(device),
            .Capabilities = filter.Capabilities,
            .ForcedPaths = {},
        };
        const color::SurfaceChoice surface
        {
            .Format = swapchain.ImageFormat(),
            .Space = swapchain.ColorSpace(),
            .Encoding = EncodingOf(swapchain),
        };
        const color::DisplayTarget display = color::ResolveDisplayTarget(
            platform.GetActiveDisplayInfo().ColorCapabilities, surface, color::DisplayOverrides{ .PaperWhiteNits = options.PaperWhiteNits });

        ImGuiModuleCreateInfo imguiInfo{};
        imguiInfo.PlatformWindowHandle = platform.GetWindowHandle();
        imguiInfo.InstallInputCallbacks = true;
        imguiInfo.FontDirectory = NOISE_LAB_FONT_DIR;
        imguiInfo.Renderer = ImGuiRenderer::Loom;
        ImGuiModule imgui{ imguiInfo };

        ScreenCapture screenCapture{ resources, swapchain, options.CaptureName };
        loom::SwapchainFrameTarget target{ device, swapchain };
        loom::CollectingSink sink;
        // Before the batch: ResourceContext has a place for 4 timelines, and cc's images wait only for the ones in it.
        std::unique_ptr<loom::Graph> graph = BuildGraph(boot, compileInputs, target, screenCapture, display.Encoding, sink);

        if (!graph)
        {
            return 1;
        }

        noise_lab::SupplyComposite(*graph, resources, display);
        bool succeeded = true;
        std::optional<noise_lab::PreviewAtlas> previews;
        noise_lab::CompositeInputs compositeInputs;

        {
            cc::GpuBatch batch{ resources, device, compileInputs, sink };
            cc::KindRegistry registry;

            for (const cc::Diagnostic& problem : noise::RegisterNoiseKinds(batch, registry))
            {
                std::cerr << "NoiseLab: " << problem.Message << "\n";

                return 1;
            }

            registry.Freeze();

            {
                const std::unique_ptr<Lab> lab =
                    std::make_unique<Lab>(boot, options, registry, batch, *graph, imgui, screenCapture);
                succeeded = lab->Run();
                device.WaitDeviceIdle();
                lab->Stop();
                previews = lab->TakePreviews();
            }

            compositeInputs = noise_lab::CompositeInputsOf(*graph);
        }

        graph.reset();
        previews->Destroy();
        noise_lab::DestroyCompositeInputs(resources, compositeInputs);

        if (!screenCapture.Finish())
        {
            std::cerr << "NoiseLab: the capture was not written\n";
            succeeded = false;
        }

        if (sink.ErrorCount() > 0)
        {
            PrintDiagnostics(sink);
            succeeded = false;
        }

        return succeeded ? 0 : 1;
    }

    // Reads the number after prefix into value. Returns false for text that is not a number from 0 up.
    template<typename T>
    bool ReadNumber(std::string_view argument, std::string_view prefix, T& value)
    {
        const std::string_view number = argument.substr(prefix.size());
        const std::from_chars_result parsed = std::from_chars(number.data(), number.data() + number.size(), value);

        if (parsed.ec == std::errc{} && value >= T{ 0 })
        {
            return true;
        }

        std::cerr << std::format("NoiseLab: {} takes a number\n", prefix);

        return false;
    }

    std::optional<Options> ParseOptions(int argc, char* argv[])
    {
        constexpr std::string_view k_Edits{ "--edits=" };
        constexpr std::string_view k_Extent{ "--extent=" };
        constexpr std::string_view k_PaperWhite{ "--paper-white=" };
        constexpr std::string_view k_Frames{ "--frames=" };
        constexpr std::string_view k_Capture{ "--capture=" };
        constexpr std::string_view k_Select{ "--select=" };
        constexpr std::string_view k_Add{ "--add=" };
        Options options;

        for (int index = 1; index < argc; ++index)
        {
            const std::string_view argument{ argv[index] };

            if (argument.starts_with(k_Capture))
            {
                options.CaptureName = argument.substr(k_Capture.size());
            }
            else if (argument.starts_with(k_Select))
            {
                options.SelectedTitle = argument.substr(k_Select.size());
            }
            else if (argument.starts_with(k_Add))
            {
                options.AddedKind = argument.substr(k_Add.size());
            }
            else if (argument == "--menu")
            {
                options.OpensMenu = true;
            }
            else if (argument.starts_with(k_PaperWhite))
            {
                options.PaperWhiteNits = 0.0f;

                if (!ReadNumber(argument, k_PaperWhite, *options.PaperWhiteNits))
                {
                    return std::nullopt;
                }
            }
            else if (argument.starts_with(k_Extent))
            {
                options.Extent = 0.0f;

                if (!ReadNumber(argument, k_Extent, *options.Extent))
                {
                    return std::nullopt;
                }
            }
            else if ((argument.starts_with(k_Frames) && !ReadNumber(argument, k_Frames, options.FrameLimit)) ||
                     (argument.starts_with(k_Edits) && !ReadNumber(argument, k_Edits, options.EditCount)))
            {
                return std::nullopt;
            }
        }

        return options;
    }

    color::DisplayEncoding EncodingOf(const Swapchain& swapchain) noexcept
    {
        switch (swapchain.ColorSpace())
        {
        case ColorSpace::Extended_sRGB_Linear:
            return color::DisplayEncoding::ScRgbLinear;
        case ColorSpace::HDR10_ST2084:
            return color::DisplayEncoding::Hdr10Pq;
        default:
            return color::DisplayEncoding::SrgbNonlinear;
        }
    }

    capture::CaptureEncoding CaptureEncodingOf(const Swapchain& swapchain) noexcept
    {
        switch (swapchain.ColorSpace())
        {
        case ColorSpace::Extended_sRGB_Linear:
            return capture::CaptureEncoding::LinearExtendedSRGB;
        case ColorSpace::HDR10_ST2084:
            return capture::CaptureEncoding::HDR10_PQ;
        default:
            return capture::CaptureEncoding::sRGB;
        }
    }

    std::vector<bootstrap::Need> AppNeeds()
    {
        std::vector<bootstrap::Need> needs;
        needs.append_range(bootstrap::ShaderObjectNeeds());
        needs.push_back(bootstrap::NeutralNeed(bootstrap::DeviceCapability::DrawIndirectCount, bootstrap::NeedLevel::Required));
        needs.push_back(bootstrap::Need
        {
            .Name = imgui_loom::k_DrawIndirectFirstInstanceFeature,
            .Kind = bootstrap::NeedKind::DeviceFeature,
            .Level = bootstrap::NeedLevel::Required,
        });

        return needs;
    }

    void PrintDiagnostics(const loom::CollectingSink& sink)
    {
        for (const loom::Diagnostic& diagnostic : sink.Diagnostics())
        {
            std::cerr << std::format("{} {}: {} (pass '{}', resource '{}', binding '{}')\n", loom::ToString(diagnostic.Code),
                                     loom::ToString(diagnostic.Severity), loom::SummaryOf(diagnostic.Code),
                                     diagnostic.Pass.Name, diagnostic.Resource.Name, diagnostic.Binding);
        }
    }
}

int main(int argc, char* argv[])
{
    foundation::process::InstallCrashReport();
    const std::optional<Options> options = ParseOptions(argc, argv);

    if (!options.has_value())
    {
        return 2;
    }

    const PlatformWindowCreateInfo windowInfo
    {
        "DiamondDogs - NoiseLab",
        nullptr, // the primary display
        PlatformWindowMode::Windowed,
        1600,
        1000,
        100,
        100,
        60.0f,
        PlatformWindowBehaviorFlags{ true, true, true, false, false }
    };
#if defined(NDEBUG)
    constexpr rhi::ValidationLayers k_Validation = rhi::ValidationLayers::None;
#else
    constexpr rhi::ValidationLayers k_Validation = rhi::ValidationLayers::Full;
#endif
    const bootstrap::DeviceConfig config
    {
        .ApiVersion = rhi::ApiVersion::Latest,
        .Validation = k_Validation,
        .ApplicationName = "NoiseLab",
    };
    WindowedBoot boot;

    if (!StartWindowedBoot(boot, std::span{ argv, static_cast<size_t>(argc) }, k_Bundles, AppNeeds(), config, windowInfo))
    {
        return 1;
    }

    return RunLab(boot, *options);
}
