#include "ArcballCamera.hpp"
#include "OceanShell.hpp"
#include "io/UserFolders.hpp"
#include "ArcballController.hpp"
#include "ArcballInputAdapter.hpp"
#include "AudioPanel.hpp"
#include "AudioSettings.hpp"
#include "AudioSystem.hpp"
#include "InputFrame.hpp"
#include "CommandBuffer.hpp"
#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "Declarations.hpp"
#include "SceneDeferredLoom.hpp"
#include "SceneGBufferLayout.hpp"
#include "WaterLoom.hpp"
#include "Device.hpp"
#include "DeviceCapability.hpp"
#include "DeviceConfig.hpp"
#include "DeviceFilter.hpp"
#include "DeviceRequirements.hpp"
#include "DisplayTarget.hpp"
#include "AtmosphereLoom.hpp"
#include "FoamStepper.hpp"
#include "FramePlan.hpp"
#include "FrameTarget.hpp"
#include "GpuPyramid.hpp"
#include "GraphBuilder.hpp"
#include "ImGuiLoomRenderer.hpp"
#include "ImGuiModule.hpp"
#include "LoadedBundle.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "OceanClock.hpp"
#include "OceanFrameData.hpp"
#include "OceanGraph.hpp"
#include "OceanLoomTools.hpp"
#include "OceanLoomUi.hpp"
#include "OceanSettings.hpp"
#include "OceanSimulation.hpp"
#include "OceanSimulationLoom.hpp"
#include "PassBuilders.hpp"
#include "PassStatements.hpp"
#include "PlatformSystem.hpp"
#include "PlatformTypes.hpp"
#include "process/CrashReport.hpp"
#include "RecordContext.hpp"
#include "ResourceContext.hpp"
#include "RhiFlags.hpp"
#include "RhiSystem.hpp"
#include "SeaState.hpp"
#include "SeaStateMaskLoom.hpp"
#include "SequenceBuilder.hpp"
#include "ShaderBundle.hpp"
#include "ShaderLibrary.hpp"
#include "SpineNeeds.hpp"
#include "SurfaceLoom.hpp"
#include "Swapchain.hpp"
#include "SwapchainFrameTarget.hpp"
#include "TargetExtents.hpp"
#include "TemporalLoom.hpp"
#include "UiTickPolicy.hpp"
#include "WindowedBoot.hpp"
#include "math/MathStorage.hpp"
#include "timing/FramePacer.hpp"
#include "utility/Delegate.hpp"
#include "cli/CommandLine.hpp"
#include <imgui.h>
#include <vulkan/vulkan_core.h>
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <format>
#include <iostream>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

// OceanFftLoom: the OceanFft demo running on Loom. Boots a window, builds the full ocean graph from OceanGraph.cpp,
// drives per-frame simulation/camera/deferred/temporal/composite updates, and draws ImGui over the composited frame.
// --frames=N exits after N submitted frames.

namespace
{
    constexpr int32_t k_FrameSlots = 2;
    constexpr double k_SettleSeconds = 0.1;
    constexpr int64_t k_TimeoutNs = 5'000'000'000;
    constexpr int32_t k_IfftSize = 512;
    constexpr int32_t k_FoamResolution = 1024;
    constexpr float k_MinLogLum = -8.0f;
    constexpr float k_MaxLogLum = 4.0f;
    constexpr float k_RepeatableExposureSpeed = 1000.0f;
    // At most one presented frame on its way to the display when a frame starts: the lowest latency
    constexpr uint32_t k_DefaultFramesToDisplay = 1u;
    // The pacer sleeps to within this of a deadline, then spins
    constexpr std::chrono::microseconds k_PacerSpinMargin{ 300 };
    // One present reaches the display within a few refreshes; a second means the wait is broken
    constexpr std::chrono::nanoseconds k_PresentWaitTimeout{ 1'000'000'000 };
    constexpr loom::PassKey k_UiPass{ "Ocean.Ui" };
    constexpr loom::PassKey k_UiDrawPass{ "Ocean.UiDraw" };

    // --ui-backend=official|loom. Official is the comparison path for imgui_loom; both draw into the UI image
    enum class UiBackend : uint8_t
    {
        Invalid,
        Official,
        Loom,
    };

    struct AppCommandLine
    {
        int32_t FrameLimit{ 0 };
        int32_t WindowWidth{ 1600 };
        int32_t WindowHeight{ 900 };
        PlatformWindowMode WindowMode{ PlatformWindowMode::Windowed };
        ocean_loom::ValidationMode Validation{ ocean_loom::ValidationMode::Enabled };
        std::filesystem::path CaptureDirectory{ "captures" };
        // empty: no sound
        std::filesystem::path AmbianceFile;
        std::optional<int32_t> ToolPort;
        std::optional<double> FixedDeltaSeconds;
        // no --pacing: VRR ceiling on an adaptive-sync display, else vsync alone (see PacerSettingsFor)
        std::optional<foundation::PacingMode> Pacing;
        double CadenceHz{ 0.0 };
        uint32_t MaxFramesToDisplay{ k_DefaultFramesToDisplay };
        color::TonemapperKind Tonemapper{ color::TonemapperKind::AgXPunchy };
        UiBackend Ui{ UiBackend::Loom };
        // replaces the display's SDR white level. 80 makes a capture show the UI at its sRGB values
        std::optional<double> PaperWhiteNits;
    };

    struct WindowSize
    {
        int32_t Width{ 0 };
        int32_t Height{ 0 };
    };

    struct PacingFlag
    {
        foundation::PacingMode Mode{ foundation::PacingMode::Invalid };
        double CadenceHz{ 0.0 };
    };

    // --window=<w>x<h>, both positive
    std::expected<WindowSize, std::string> ConvertWindowSize(std::string_view text)
    {
        const size_t cross = text.find('x');

        if (cross == std::string_view::npos)
        {
            return std::unexpected{ std::string{ "expected <width>x<height>" } };
        }

        const std::expected<int32_t, std::string> width = foundation::cli::ConvertStrict<int32_t>(text.substr(0u, cross));
        const std::expected<int32_t, std::string> height = foundation::cli::ConvertStrict<int32_t>(text.substr(cross + 1u));

        if (!width.has_value() || !height.has_value() || *width <= 0 || *height <= 0)
        {
            return std::unexpected{ std::string{ "width and height must be positive integers" } };
        }

        return WindowSize{ .Width = *width, .Height = *height };
    }

    // --pacing=uncapped|vrr|cadence:<hz>
    std::expected<PacingFlag, std::string> ConvertPacing(std::string_view text)
    {
        if (text == "uncapped")
        {
            return PacingFlag{ .Mode = foundation::PacingMode::Uncapped, .CadenceHz = 0.0 };
        }

        if (text == "vrr")
        {
            return PacingFlag{ .Mode = foundation::PacingMode::VrrCeiling, .CadenceHz = 0.0 };
        }

        constexpr std::string_view k_CadencePrefix{ "cadence:" };

        if (!text.starts_with(k_CadencePrefix))
        {
            return std::unexpected{ std::string{ "expected uncapped, vrr or cadence:<hz>" } };
        }

        const std::expected<double, std::string> hz = foundation::cli::ConvertStrict<double>(text.substr(k_CadencePrefix.size()));

        if (!hz.has_value() || *hz <= 0.0)
        {
            return std::unexpected{ std::string{ "the cadence must be a positive number of hertz" } };
        }

        return PacingFlag{ .Mode = foundation::PacingMode::FixedCadence, .CadenceHz = *hz };
    }

    constexpr std::array k_TonemapperChoices
    {
        foundation::cli::NamedValue<color::TonemapperKind>{ "agx", color::TonemapperKind::AgX },
        foundation::cli::NamedValue<color::TonemapperKind>{ "punchy", color::TonemapperKind::AgXPunchy },
        foundation::cli::NamedValue<color::TonemapperKind>{ "neutral", color::TonemapperKind::KhronosNeutral },
    };

    constexpr std::array k_ValidationChoices
    {
        foundation::cli::NamedValue<ocean_loom::ValidationMode>{ "on", ocean_loom::ValidationMode::Enabled },
        foundation::cli::NamedValue<ocean_loom::ValidationMode>{ "off", ocean_loom::ValidationMode::Disabled },
    };

    constexpr std::array k_UiBackendChoices
    {
        foundation::cli::NamedValue<UiBackend>{ "official", UiBackend::Official },
        foundation::cli::NamedValue<UiBackend>{ "loom", UiBackend::Loom },
    };

    void PrintCliError(const foundation::cli::CliResult& result, const foundation::cli::CommandLine& command_line)
    {
        if (result.Flag.empty())
        {
            std::cerr << std::format("OceanFft: {} ({})\n\n", result.Detail, foundation::cli::ToString(result.Code));
        }
        else
        {
            std::cerr << std::format("OceanFft: {}: {} ({})\n\n", result.Flag, result.Detail,
                                     foundation::cli::ToString(result.Code));
        }

        std::cerr << command_line.Usage();
    }

    // The dock layout lives in the user's config folder, not beside the executable. Empty keeps no file
    [[nodiscard]] std::filesystem::path UiLayoutFile()
    {
        const std::filesystem::path folder = foundation::io::UserConfigDirectory("OceanFft");
        return folder.empty() ? std::filesystem::path{} : folder / "imgui.ini";
    }

    // The parsed command line, or the exit code: 0 after --help, 2 after an error
    [[nodiscard]] std::expected<AppCommandLine, int32_t> ParseCommandLine(int argc, char* argv[])
    {
        using foundation::cli::ValueRange;
        AppCommandLine cli{};
        WindowSize window{ .Width = cli.WindowWidth, .Height = cli.WindowHeight };
        std::optional<PacingFlag> pacing{};
        bool borderless = false;
        int32_t maxFramesToDisplay = static_cast<int32_t>(cli.MaxFramesToDisplay);

        foundation::cli::CommandLine commandLine{ std::span<char* const>{ argv, static_cast<size_t>(argc) } };
        foundation::cli::FlagSet flags{ "OceanFft" };
        flags.Value("frames", cli.FrameLimit, ValueRange<int32_t>{ 0, 1'000'000'000 }, "N",
                    "Exit after N submitted frames. 0 runs until the window closes.")
            .Value("tool-port", cli.ToolPort, ValueRange<int32_t>{ 0, 65535 }, "port",
                   "Start the tool server on 127.0.0.1. 0 lets the system choose, and prints the port.")
            .Choice("validation", cli.Validation, std::span<const foundation::cli::NamedValue<ocean_loom::ValidationMode>>{ k_ValidationChoices }, "Vulkan validation layers (default on).")
            .Switch("borderless", borderless, "Full-screen borderless window.")
            .Custom("window", window, &ConvertWindowSize, "WxH", "Window size in pixels (default 1600x900).")
            .Value("capture", cli.CaptureDirectory, "dir", "Folder for captures (default captures).")
            .Value("ambiance", cli.AmbianceFile, "file", "A sound file (WAV, FLAC or MP3) to loop. No sound without it.")
            .Custom("pacing", pacing, &ConvertPacing, "uncapped|vrr|cadence:<hz>",
                    "Frame pacing. Default: the VRR ceiling on an adaptive-sync display, else vsync.")
            .Choice("tonemapper", cli.Tonemapper, std::span<const foundation::cli::NamedValue<color::TonemapperKind>>{ k_TonemapperChoices }, "Tonemapper (default punchy).")
            .Value("latency", maxFramesToDisplay, ValueRange<int32_t>{ 0, 8 }, "frames",
                   "Frames that may be on their way to the display when a frame starts (default 1).")
            .Value("paper-white", cli.PaperWhiteNits, ValueRange<double>{ 1.0, 10000.0 }, "nits",
                   "Paper white in nits, in place of the display's SDR white level.")
            .Value("dt", cli.FixedDeltaSeconds, ValueRange<double>{ 1.0e-6, 1.0 }, "seconds",
                   "A fixed frame time instead of the measured one.")
            .Choice("ui-backend", cli.Ui, std::span<const foundation::cli::NamedValue<UiBackend>>{ k_UiBackendChoices },
                    "The ImGui renderer: loom (default) or official, the comparison path.");

        // the boot stages read these from argv themselves; they are declared so that Finish accepts them
        std::filesystem::path bootConfig{};
        std::string bootProfile{};
        bool bootTimings = false;
        foundation::cli::FlagSet bootFlags{ "Boot" };
        bootFlags.Value("config", bootConfig, "file", "The boot config file.")
            .Value("profile", bootProfile, "name", "The boot profile.")
            .Switch("boot-timings", bootTimings, "Print the boot timings.");

        for (const foundation::cli::FlagSet* layer : { &flags, &bootFlags })
        {
            const foundation::cli::CliResult claimed = commandLine.Claim(*layer);

            if (!claimed.Succeeded())
            {
                PrintCliError(claimed, commandLine);
                return std::unexpected{ 2 };
            }
        }

        const foundation::cli::CliResult finished = commandLine.Finish();

        if (finished.Code == foundation::cli::CliCode::HelpRequested)
        {
            std::cout << commandLine.Usage();
            return std::unexpected{ 0 };
        }

        if (!finished.Succeeded())
        {
            PrintCliError(finished, commandLine);
            return std::unexpected{ 2 };
        }

        cli.WindowWidth = window.Width;
        cli.WindowHeight = window.Height;
        cli.WindowMode = borderless ? PlatformWindowMode::FullScreenWindowed : PlatformWindowMode::Windowed;
        cli.MaxFramesToDisplay = static_cast<uint32_t>(maxFramesToDisplay);

        if (pacing.has_value())
        {
            cli.Pacing = pacing->Mode;
            cli.CadenceHz = pacing->CadenceHz;
        }

        return cli;
    }

    constexpr bootstrap::BundleRequest k_Bundles[]
    {
        bootstrap::BundleRequest
        {
            .FileName = "OceanFft.ldmanifest",
            .BuildTreePath = OCEAN_FFT_MANIFEST,
            .Profile = rhi::k_SpirvProfileName,
        },
    };

    // The UI. With imgui_loom, a UI tick (an ImGui frame and the OnTrigger UI draw) runs only when UiTickPolicy says so:
    // the frames between ticks run no ImGui and no UI draw, and the UI image keeps the last draw. With the official
    // backend, every frame runs ImGui, and a Record pass draws into the UI image. The composite reads the image.
    class UiPass
    {
    public:
        UiPass(ImGuiModule& imgui_module,
               ocean_loom::OceanShell& ocean_shell,
               const ocean_loom::PanelContext& panel_context,
               UiBackend ui_backend) noexcept :
            imgui{ &imgui_module },
            shell{ &ocean_shell },
            context{ panel_context },
            backend{ ui_backend }
        {
        }

        // imgui_loom only, after Realize
        void Attach(loom::Graph& graph, std::unique_ptr<imgui_loom::Renderer> loom_renderer)
        {
            renderer = std::move(loom_renderer);
            renderer->Attach(graph);
        }

        // After the device is idle, and before the graph goes
        void Detach() noexcept
        {
            renderer.reset();
        }

        // Before the Tick. forced: a capture waits, so the UI must be current in this frame. measured_seconds: the
        // real time since the last frame, for the frame time readout
        void BeginTick(loom::Graph& graph, double measured_seconds, bool forced)
        {
            // about the last 60 frames, as ImGui's own Framerate averages
            constexpr float k_FrameTimeWeight = 1.0f / 60.0f;
            const float measured = static_cast<float>(measured_seconds);
            context.FrameSeconds = context.FrameSeconds > 0.0f
                                       ? context.FrameSeconds + ((measured - context.FrameSeconds) * k_FrameTimeWeight)
                                       : measured;

            if (backend == UiBackend::Official)
            {
                (void)runImGui();
                rendered = false;
            }
            else
            {
                tickLoom(graph, forced);
            }
        }

        // After the Tick
        void EndTick(const loom::Graph& graph)
        {
            if (backend == UiBackend::Official)
            {
                if (!rendered)
                {
                    ImGui::EndFrame();
                }

                return;
            }

            renderer->AfterTick(graph);
        }

        void SetHidden(bool hidden) noexcept
        {
            hideUi = hidden;
        }

        [[nodiscard]] ocean_loom::PanelChanges ConsumeChanges() noexcept
        {
            const ocean_loom::PanelChanges consumed = changes;
            changes = ocean_loom::PanelChanges{};
            return consumed;
        }

        // The official backend's pass. Loom loads the image DontCare (a Write use), so clear it first
        void Record(loom::RecordContext& record)
        {
            const loom::Extent2D extent = record.RenderExtent();
            const VkClearAttachment clear{ .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .colorAttachment = 0u, .clearValue = {} };
            const VkClearRect rect
            {
                .rect = VkRect2D{ .offset = { 0, 0 }, .extent = { static_cast<uint32_t>(extent.Width), static_cast<uint32_t>(extent.Height) } },
                .baseArrayLayer = 0u,
                .layerCount = 1u,
            };
            vkCmdClearAttachments(record.CommandBuffer().Handle().As<VkCommandBuffer>(), 1u, &clear, 1u, &rect);

            if (hideUi)
            {
                return;
            }

            imgui->Render(record.CommandBuffer().Handle());
            rendered = true;
        }

        void PrintCounts() const
        {
            const UiTickCounts& ticks = policy.Counts();
            const int32_t total = ticks.Forced + ticks.Input + ticks.Animating + ticks.Idle;
            std::cout << std::format("ui: {} frames, {} UI ticks (forced {}, input {}, animating {}, idle {}), {} dropped\n",
                                     ticks.Frames, total, ticks.Forced, ticks.Input, ticks.Animating, ticks.Idle, dropped);

            if (renderer)
            {
                const imgui_loom::TextureCounts& textures = renderer->Counts();
                std::cout << std::format("ui textures: {} created, {} updates of {} rects, {} destroyed, {} set growths\n",
                                         textures.Creates, textures.Updates, textures.UpdateRects, textures.Destroys,
                                         textures.SetGrowths);
            }
        }

    private:
        void tickLoom(loom::Graph& graph, bool forced)
        {
            const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
            UiTickReason reason = UiTickReason::None;

            // a busy renderer (its set or its last draw in flight) holds the signals: they stay until a tick runs
            if (renderer->ReadyForFrame(graph))
            {
                const UiTickSignals signals
                {
                    .Forced = forced || retry || hideUi != hiddenDrawn,
                    .Input = imgui->HasPendingInput(),
                    .Animating = animating,
                };
                reason = policy.Decide(signals, now);
            }

            if (reason != UiTickReason::None)
            {
                const bool changed = runImGui();
                animating = changed || imgui->IsInteracting();
                hiddenDrawn = hideUi;
                // a set that grew drops this draw: the next frame ticks again
                retry = !renderer->Update(graph, imgui->EndFrame());
                dropped += retry ? 1 : 0;
            }

            policy.MarkFrame(reason, now);
            renderer->BeforeTick(graph);
        }

        // Begins an ImGui frame and draws the panel. True when the panel changed a value
        bool runImGui()
        {
            imgui->BeginFrame();

            // a hidden UI draws nothing, so the image is transparent for a capture without UI
            if (hideUi)
            {
                return false;
            }

            // the changes of every frame since the last Consume add up, so a frame that is not submitted loses none
            const ocean_loom::PanelChanges drawn = shell->Draw(context);
            changes.SeaState |= drawn.SeaState;
            changes.Atmosphere |= drawn.Atmosphere;
            changes.FoamRebuild |= drawn.FoamRebuild;
            return drawn.SeaState || drawn.Atmosphere || drawn.FoamRebuild;
        }

        ImGuiModule* imgui;
        ocean_loom::OceanShell* shell;
        ocean_loom::PanelContext context;
        UiBackend backend;
        std::unique_ptr<imgui_loom::Renderer> renderer;
        UiTickPolicy policy{ UiTickPolicy::k_DefaultIntervals };
        ocean_loom::PanelChanges changes{};
        int32_t dropped{ 0 };
        bool rendered{ false };
        bool hideUi{ false };
        bool hiddenDrawn{ false };
        bool animating{ false };
        bool retry{ false };
    };

    void PrintDiagnostics(const loom::CollectingSink& sink)
    {
        for (const loom::Diagnostic& diagnostic : sink.Diagnostics())
        {
            std::cerr << std::format("{} {}: {} (pass '{}', resource '{}')\n", loom::ToString(diagnostic.Code),
                                     loom::ToString(diagnostic.Severity), loom::SummaryOf(diagnostic.Code),
                                     diagnostic.Pass.Name, diagnostic.Resource.Name);
        }
    }

    // The pass that writes the UI image: imgui_loom's draw (OnTrigger), or a Record pass for the official backend
    void RegisterUi(loom::GraphBuilder& graph, UiPass& ui, UiBackend backend)
    {
        if (backend == UiBackend::Loom)
        {
            imgui_loom::AddDrawPass(graph, imgui_loom::DrawPassInfo
            {
                .Pass = k_UiDrawPass,
                .Target = ocean_loom::k_UiImage,
                .Policy = loom::RunPolicy::OnTrigger,
            });
            return;
        }

        const auto build = [&ui](loom::RecordBuilder& pass)
        {
            pass.Uses(ocean_loom::k_UiImage, loom::ResourceAccess::Write, loom::ImageUse::ColorTarget);
            pass.Record(Delegate<void(loom::RecordContext&)>::Create<UiPass, &UiPass::Record>(&ui));
        };

        graph.AddRecord(k_UiPass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, build);
    }

    ocean::CascadeTerms MakeCascadeTerms() noexcept
    {
        ocean::CascadeTerms terms{};
        terms.Size = k_IfftSize;
        const ocean::CascadeParameters params = ocean::MakeCascadeParameters(static_cast<uint32_t>(k_IfftSize));

        for (int32_t cascade = 0; cascade < ocean::k_SurfaceCascadeCount; ++cascade)
        {
            terms.LengthScales[cascade] = params.LengthScales[cascade];
        }

        return terms;
    }

    ocean::LightingTerms MakeConstantSkyLighting(const ocean::LightingSettings& lighting_settings) noexcept
    {
        ocean::LightingTerms terms{};
        terms.SunDirection = ocean::SunDirectionFromAngles(lighting_settings.SunElevation, lighting_settings.SunAzimuth);
        terms.SunRadianceAp1 = math::Float3{ 12.0f, 11.2f, 9.8f };
        terms.SkyShCoeffs[0] = math::Float4{ 0.45f, 0.72f, 1.15f, 0.0f };
        terms.SkyShCoeffs[1] = math::Float4{ 0.12f, 0.18f, 0.28f, 0.0f };
        return terms;
    }

    [[nodiscard]] color::DisplayEncoding EncodingForSwapchain(const Swapchain& swapchain) noexcept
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

    // Binds the swapchain's present wait to the pacer. A wait with nothing to wait for (an id not presented yet, or
    // one that went to a replaced swapchain) counts as done; only a timeout or an error is a failure
    class SwapchainPresentWait
    {
    public:
        explicit SwapchainPresentWait(PlatformWindowSystem& window_system) noexcept : platform{ &window_system }
        {
        }

        bool Wait(uint64_t present_id, uint64_t timeout_ns)
        {
            const PresentWaitStatus status = platform->GetActiveSwapchain()->WaitForPresent(present_id, timeout_ns);
            return status != PresentWaitStatus::Timeout && status != PresentWaitStatus::Failed;
        }

    private:
        PlatformWindowSystem* platform;
    };

    // The swapchain stays FIFO (vsync) for every mode but uncapped. With no --pacing, an adaptive-sync display gets
    // the VRR ceiling: frames start no faster than a little under the refresh rate, so FIFO never queues frames and
    // the display follows the frame rate. A fixed-refresh display gets vsync alone, because a cap below its rate would
    // repeat frames. Both keep at most MaxFramesToDisplay frames on their way to the display.
    [[nodiscard]] foundation::FramePacerSettings PacerSettingsFor(const AppCommandLine& cli,
                                                                  const PlatformWindowSystem& platform) noexcept
    {
        const DisplayRefreshRateCapabilities& refresh = platform.GetActiveDisplayInfo().RefreshRateCapabilities;
        const double activeHz = static_cast<double>(refresh.RefreshRate);
        const bool canVrr = refresh.DeclaresAdaptiveSync && activeHz > 0.0;
        const foundation::PacingMode defaultMode =
            canVrr ? foundation::PacingMode::VrrCeiling : foundation::PacingMode::Uncapped;

        return foundation::FramePacerSettings
        {
            .Mode = cli.Pacing.value_or(defaultMode),
            .CadenceHz = cli.CadenceHz,
            .VrrMaxHz = activeHz,
            .VrrGuardHz = foundation::RecommendedVrrGuardHz(activeHz),
            .MaxFramesToDisplay = cli.MaxFramesToDisplay,
            .PresentWaitTimeout = k_PresentWaitTimeout,
        };
    }

    [[nodiscard]] std::string_view PacingName(foundation::PacingMode mode) noexcept
    {
        switch (mode)
        {
        case foundation::PacingMode::Uncapped:
            return "uncapped";
        case foundation::PacingMode::FixedCadence:
            return "cadence";
        case foundation::PacingMode::VrrCeiling:
            return "vrr";
        case foundation::PacingMode::Invalid:
            return "invalid";
        }

        return "unknown";
    }

    void SetPerFramePassParams(loom::Graph& graph,
                               uint32_t width,
                               uint32_t height,
                               float delta_seconds,
                               const ocean::OceanSettings& settings,
                               const ocean_loom::ExposureToolSettings& exposure,
                               const ocean::HostViewParameters& view_params,
                               const color::DisplayTarget& display_target)
    {
        const float invWidth = (width > 0u) ? (1.0f / static_cast<float>(width)) : 0.0f;
        const float invHeight = (height > 0u) ? (1.0f / static_cast<float>(height)) : 0.0f;

        ocean::HostSpecularAaParams specAaParams{};
        specAaParams.Push.Dimensions = { width, height };
        specAaParams.Push.SpecularAaStrength = settings.Surface.SpecularAaStrength;
        specAaParams.Push.Padding = 0.0f;
        graph.Set(ocean::OceanWaterGraph::SpecularAaParamsKey(), specAaParams);

        // The shared opaque scene: tiles, the depth copy, and the sky and standard lighting classes
        const math::shader_host::UInt2 tileCounts{ (width + scene::k_TileSize - 1u) / scene::k_TileSize,
                                      (height + scene::k_TileSize - 1u) / scene::k_TileSize };

        scene::HostSceneClassifyParams classifyParams{};
        classifyParams.Push.Dimensions = { width, height };
        classifyParams.Push.TileCounts = tileCounts;
        graph.Set(scene::SceneDeferredGraph::ClassifyParamsKey(), classifyParams);

        scene::HostSceneDepthCopyParams depthCopyParams{};
        depthCopyParams.Push.Dimensions = { width, height };
        depthCopyParams.Push.TileCounts = tileCounts;
        graph.Set(scene::SceneDeferredGraph::DepthCopyParamsKey(), depthCopyParams);

        const math::Float4 cameraPositionSkyScale{ view_params.CameraPositionTime.x,
                                                   view_params.CameraPositionTime.y,
                                                   view_params.CameraPositionTime.z,
                                                   settings.Lighting.SkyIntensityScale };
        const math::Float4 sunDirectionUseAtmosphere{ view_params.SunDirectionSeabedDepth.x,
                                                      view_params.SunDirectionSeabedDepth.y,
                                                      view_params.SunDirectionSeabedDepth.z,
                                                      settings.Lighting.UseBrunetonAtmosphere ? 1.0f : 0.0f };

        scene::HostSceneSkyParams skyParams{};
        static_assert(sizeof(skyParams.Push.InvViewProjection) == sizeof(view_params.InvViewProjection));
        std::memcpy(skyParams.Push.InvViewProjection, &view_params.InvViewProjection, sizeof(skyParams.Push.InvViewProjection));
        skyParams.Push.CameraPositionSkyScale = cameraPositionSkyScale;
        skyParams.Push.SunDirectionUseAtmosphere = sunDirectionUseAtmosphere;
        skyParams.Push.Dimensions = { width, height };
        skyParams.Push.InvDimensions = math::Float2{ invWidth, invHeight };
        graph.Set(scene::SceneDeferredGraph::SkyParamsKey(), skyParams);

        scene::HostSceneStandardParams standardParams{};
        std::memcpy(standardParams.Push.InvViewProjection,
                    &view_params.InvViewProjection,
                    sizeof(standardParams.Push.InvViewProjection));
        standardParams.Push.CameraPositionSkyScale = cameraPositionSkyScale;
        standardParams.Push.SunDirectionUseAtmosphere = sunDirectionUseAtmosphere;
        standardParams.Push.Dimensions = { width, height };
        standardParams.Push.InvDimensions = math::Float2{ invWidth, invHeight };
        graph.Set(scene::SceneDeferredGraph::StandardParamsKey(), standardParams);

        ocean::HostDeferredLightingParams lightParams{};
        static_assert(sizeof(lightParams.Push.InvViewProjection) == sizeof(view_params.InvViewProjection));
        std::memcpy(lightParams.Push.InvViewProjection, &view_params.InvViewProjection, sizeof(lightParams.Push.InvViewProjection));
        lightParams.Push.Dimensions = { width, height };
        lightParams.Push.InvDimensions = math::Float2{ invWidth, invHeight };
        graph.Set(ocean::OceanWaterGraph::DeferredLightingParamsKey(), lightParams);

        ocean::HostTaaParams taaParams{};
        taaParams.Push.Dimensions = { width, height };
        taaParams.Push.InvDimensions = math::Float2{ invWidth, invHeight };
        taaParams.Push.UseTaa = (settings.Temporal.UseTaa && !settings.Temporal.RepeatableFrames) ? 1u : 0u;
        taaParams.Push.BlendAlpha = settings.Temporal.TaaBlendAlpha;
        taaParams.Push.Padding = math::Float2{ 0.0f, 0.0f };
        graph.Set(ocean::OceanTemporalGraph::TaaParamsKey(), taaParams);

        ocean::HostAutoExposureParams exposureParams{};
        exposureParams.Push.Dimensions = { width, height };
        exposureParams.Push.DeltaTime = settings.Temporal.RepeatableFrames ? 1.0f : delta_seconds;
        exposureParams.Push.AdaptationSpeed =
            settings.Temporal.RepeatableFrames ? k_RepeatableExposureSpeed : settings.Temporal.AutoExposureSpeed;
        exposureParams.Push.MinLogLum = k_MinLogLum;
        exposureParams.Push.MaxLogLum = k_MaxLogLum;
        exposureParams.Push.CompensationEv = exposure.Ev;
        exposureParams.Push.Padding = 0.0f;
        graph.Set(ocean::OceanTemporalGraph::AutoExposureParamsKey(), exposureParams);

        // the reduce stage reads the same push block: the dimensions and the log2 luminance clamp
        ocean::HostExposureReduceParams reduceParams{};
        reduceParams.Push = exposureParams.Push;
        graph.Set(ocean::OceanTemporalGraph::ExposureReduceParamsKey(), reduceParams);

        ocean_loom::HostCompositeParams compositeParams{};
        compositeParams.display.PaperWhiteNits = display_target.PaperWhiteNits;
        compositeParams.display.PeakNits = display_target.PeakNits;
        compositeParams.display.BlackNits = display_target.BlackNits;
        compositeParams.display.BloomIntensity = 0.0f;
        graph.Set(ocean_loom::CompositeParamsKey(), compositeParams);
    }

    struct BuildArguments
    {
        WindowedBoot& Boot;
        UiPass& Ui;
        ocean_loom::OceanLoomTools& Tools;
        loom::CollectingSink& Sink;
        std::span<const loom::FrameTargetBinding> Targets;
        ocean::OceanSimulationMipChains* MipChains;
        pyramid::LoomMipChain* SeaStateMaskMips;
        color::DisplayEncoding DisplayEncoding;
        color::TonemapperKind Tonemapper;
        UiBackend Backend;
    };

    std::unique_ptr<loom::Graph> BuildGraph(const BuildArguments& arguments)
    {
        constexpr ocean::TemporalTaaMode k_TaaMode = ocean::TemporalTaaMode::Enabled;
        constexpr ocean::TemporalAutoExposureMode k_AutoExposureMode = ocean::TemporalAutoExposureMode::Enabled;

        loom::GraphBuilder builder{ "Ocean.Graph", "Ocean.Shaders" };
        ocean_loom::InitializeGraph(builder);
        ocean_loom::RegisterScreen(builder);
        ocean_loom::RegisterSimulation(builder, arguments.MipChains, ocean::FoamMode::On, k_FoamResolution);
        ocean_loom::RegisterEnvironment(builder, ocean::AtmosphereMode::Hillaire);
        ocean_loom::RegisterSurface(builder,
                                    arguments.SeaStateMaskMips,
                                    ocean::SurfaceMeshShaderMode::Enabled,
                                    ocean::SurfaceWireframeMode::Fill);
        ocean_loom::RegisterLighting(builder,
                                     ocean::DeferredSpecularAaMode::Enabled,
                                     k_TaaMode,
                                     k_AutoExposureMode);
        ocean_loom::RegisterComposite(
            builder,
            k_TaaMode,
            k_AutoExposureMode,
            Delegate<void(loom::RecordContext&)>::Create<ocean_loom::OceanLoomTools,
                                                         &ocean_loom::OceanLoomTools::RecordManualExposure>(&arguments.Tools),
            arguments.Tonemapper,
            arguments.DisplayEncoding);
        RegisterUi(builder, arguments.Ui, arguments.Backend);
        arguments.Tools.RegisterCapturePass(builder, ocean_loom::CompositeDoneAnchor());

        // One bundle: the ocean shaders, ColorPipe and GpuPyramid, cooked together
        const rhi::Device& device = *arguments.Boot.Device.Rhi().GetDevice();
        const bootstrap::DeviceFilter filter = arguments.Boot.Device.Filter();

        const loom::CompileInputs inputs
        {
            .Bundle = arguments.Boot.Content.Bundles().front().Bundle,
            .Supports = filter.Supports,
            .SupportsUser = filter.User,
            .ShaderLimits = loom::ShaderLimitsOf(device),
            .Limits = loom::LayoutLimitsOf(device),
            .Capabilities = filter.Capabilities,
            .ForcedPaths = {},
        };

        std::optional<loom::CompiledGraph> compiled = loom::Compile(builder, inputs, arguments.Sink);

        if (!compiled.has_value())
        {
            std::cerr << "Compile failed\n";
            PrintDiagnostics(arguments.Sink);
            return nullptr;
        }

        const loom::RealizeInputs realizeInputs
        {
            .Resources = arguments.Boot.Gpu.Resources(),
            .Device = device,
            .FrameSlots = k_FrameSlots,
            .Timestamps = loom::PassTimestamps::On,
            .Aliasing = loom::MemoryAliasing::On,
            .Sink = arguments.Sink,
            .FrameTargets = arguments.Targets,
            .TargetSettleSeconds = k_SettleSeconds,
        };

        loom::RealizeResult realized = loom::Graph::Realize(std::move(*compiled), realizeInputs);

        if (!realized.has_value())
        {
            std::cerr << std::format("Realize refused the graph: {}\n", loom::ToString(realized.error()));
            return nullptr;
        }

        return std::move(*realized);
    }

    struct FrozenLodState
    {
        std::optional<ocean_loom::HostQuadtreeParams> QuadtreeParams;
        std::optional<std::array<math::Float4, 6>> FrustumPlanes;
    };

    void ApplyFrozenLod(bool freeze,
                        FrozenLodState& frozen,
                        ocean_loom::HostQuadtreeParams& quadtree_params,
                        ocean::HostViewParameters& view_params) noexcept
    {
        if (!freeze)
        {
            frozen.QuadtreeParams.reset();
            frozen.FrustumPlanes.reset();
            return;
        }

        if (!frozen.QuadtreeParams.has_value())
        {
            frozen.QuadtreeParams = quadtree_params;
            std::array<math::Float4, 6> planes{};

            for (size_t i = 0; i < 6u; ++i)
            {
                planes[i] = view_params.FrustumPlanes[i];
            }

            frozen.FrustumPlanes = planes;
        }

        quadtree_params = *frozen.QuadtreeParams;

        for (size_t i = 0; i < 6u; ++i)
        {
            view_params.FrustumPlanes[i] = (*frozen.FrustumPlanes)[i];
        }
    }

    // Returns false when the loop should abort due to timeout or tick failure
    bool HandleOceanTickStatus(const loom::TickResult& result,
                               loom::Graph& graph,
                               ocean_loom::OceanLoomTools& tools,
                               int32_t& submitted,
                               uint64_t& frame_number,
                               ocean::ViewHistory& view_history,
                               const ocean::ViewFrame& view_frame)
    {
        switch (result.Status)
        {
        case loom::TickStatus::Submitted:
            tools.OnFrameSubmitted(graph.LastSubmit().Value);
            ++submitted;
            ++frame_number;
            view_history = view_frame.Next;
            return true;
        case loom::TickStatus::NoFrameSlot:
            if (!graph.WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs)))
            {
                std::cerr << "timed out on a frame slot\n" << graph.ExplainLastTick();
                return false;
            }

            return true;
        case loom::TickStatus::NothingToRun:
        case loom::TickStatus::TargetNotReady:
            return true;
        case loom::TickStatus::Invalid:
        case loom::TickStatus::Failed:
            std::cerr << "Tick failed\n" << graph.ExplainLastTick();
            return false;
        }

        return true;
    }

    struct InputAssemblerGuard
    {
        PlatformWindowSystem& Platform;

        InputAssemblerGuard(PlatformWindowSystem& platform, input::FrameAssembler& assembler) :
            Platform{ platform }
        {
            Platform.SetInputAssembler(&assembler);
        }

        ~InputAssemblerGuard()
        {
            Platform.SetInputAssembler(nullptr);
        }

        InputAssemblerGuard(const InputAssemblerGuard&) = delete;
        InputAssemblerGuard& operator=(const InputAssemblerGuard&) = delete;
    };

    // Returns false when a Tick fails
    // A failure is a log line: the ocean runs without sound
    void StartAmbiance(audio::AudioSystem& audio_system,
                       const audio::AudioSettings& audio_settings,
                       const std::filesystem::path& loop_file,
                       ocean_loom::OceanShell& shell)
    {
        if (loop_file.empty())
        {
            return;
        }

        const auto begin = std::chrono::steady_clock::now();
        const audio::AudioResult result = audio_system.Start(audio::AudioConfig{ .LoopFile = loop_file }, audio_settings);
        const std::chrono::duration<double, std::milli> elapsed = std::chrono::steady_clock::now() - begin;

        if (result != audio::AudioResult::Success)
        {
            const std::string failure = std::format("audio: {} for \"{}\" {}",
                                                    audio::ToString(result),
                                                    loop_file.string(),
                                                    audio_system.FailureDetail());
            std::cerr << failure << "\n";
            shell.Log(dd::ui::LogLevel::Error, failure);
            return;
        }

        const audio::AudioStatus status = audio_system.Status();
        const std::string started = std::format("audio: looping \"{}\", {} frames at {} Hz, started in {:.0f} ms",
                                                loop_file.filename().string(),
                                                status.LoopFrameCount,
                                                status.SampleRate,
                                                elapsed.count());
        std::cout << started << "\n";
        shell.Log(dd::ui::LogLevel::Info, started);
    }

    bool RunFrames(WindowedBoot& boot,
                   loom::Graph& graph,
                   const ocean_loom::GraphImports& imports,
                   ImGuiModule& imgui,
                   input::FrameAssembler& assembler,
                   UiPass& ui,
                   ocean_loom::OceanLoomTools& tools,
                   ocean::OceanClock& clock,
                   ArcballCamera& camera,
                   const ocean::OceanSettings& settings,
                   const ocean_loom::ExposureToolSettings& exposure,
                   audio::AudioSystem& audio_system,
                   const audio::AudioSettings& audio_settings,
                   const color::DisplayTarget& display_target,
                   const AppCommandLine& cli)
    {
        PlatformWindowSystem& platform = boot.Window.Platform();
        Swapchain& swapchain = *platform.GetActiveSwapchain();
        ResourceContext& resources = boot.Gpu.Resources();
        const ocean::CascadeTerms cascades = MakeCascadeTerms();
        ocean::FoamStepper foamStepper{};
        ocean::ViewHistory viewHistory{};
        ArcballController controller{};
        ArcballInputAdapter cameraInput{};
        FrozenLodState frozenLod{};

        foundation::SystemPacerClock pacerClock{ k_PacerSpinMargin };
        const foundation::FramePacerSettings pacerSettings = PacerSettingsFor(cli, platform);
        foundation::FramePacer pacer{ pacerClock, pacerSettings };
        SwapchainPresentWait displayWait{ platform };

        if (swapchain.PresentWaitTier() != PresentWaitSupport::None)
        {
            pacer.SetPresentWait(
                foundation::PresentWaitDelegate::Create<SwapchainPresentWait, &SwapchainPresentWait::Wait>(&displayWait));
        }

        std::cout << std::format("pacing: {} ({:.2f} Hz display, latency limit {})\n",
                                 PacingName(pacerSettings.Mode),
                                 pacerSettings.VrrMaxHz,
                                 pacerSettings.MaxFramesToDisplay);

        // the wavenumber above which the cascades simulate nothing, and the slope variance of the ripples there
        const ocean::CascadeParameters cascadeParameters = ocean::MakeCascadeParameters(static_cast<uint32_t>(k_IfftSize));
        const float rippleCutoff = cascadeParameters.CutoffsHigh[ocean::k_SurfaceCascadeCount - 1];
        float unresolvedSlopeVariance = 0.0f;

        auto last = std::chrono::steady_clock::now();
        int32_t submitted = 0;
        uint64_t frameNumber = 0u;

        while (!platform.ShouldWindowClose() &&
               !tools.QuitRequested() &&
               (cli.FrameLimit <= 0 || submitted < cli.FrameLimit))
        {
            // the pacer decides when the frame starts: before input, so the frame reads the newest input
            (void)pacer.WaitForFrameStart(platform.GetActiveSwapchain()->LastPresentId());
            assembler.StartFrame();
            platform.Update();
            const ConsumerTimelineValue pending{ graph.Timeline(), graph.PendingValue() };
            resources.Tick(std::span{ &pending, 1u });

            const math::Float2 swapExtent = swapchain.GetExtent();
            uint32_t width = static_cast<uint32_t>(std::max(1.0f, swapExtent.x));
            uint32_t height = static_cast<uint32_t>(std::max(1.0f, swapExtent.y));

            if (const std::optional<loom::TargetExtents> targetExtents = graph.ExtentsOf(ocean_loom::k_Screen);
                targetExtents.has_value() && targetExtents->Render.Width > 0 && targetExtents->Render.Height > 0)
            {
                width = static_cast<uint32_t>(targetExtents->Render.Width);
                height = static_cast<uint32_t>(targetExtents->Render.Height);
            }

            const auto now = std::chrono::steady_clock::now();
            const double rawDelta = std::chrono::duration<double>{ now - last }.count();
            last = now;
            const double clampedDelta = cli.FixedDeltaSeconds.value_or(std::clamp(rawDelta, 0.0, 0.1));

            tools.BeginFrame(frameNumber, static_cast<int32_t>(width), static_cast<int32_t>(height));

            if (tools.QuitRequested())
            {
                break;
            }

            const input::InputFrame& rawFrame = assembler.FinishFrame();
            ui.SetHidden(tools.CaptureHidesUi());
            imgui.FeedInput(rawFrame);
            ui.BeginTick(graph, rawDelta, tools.HasQueuedCapture());
            assembler.SetCapture(imgui.CaptureState());
            const input::InputFrame& frame = assembler.FinishFrame();
            const CameraViewport viewport{ static_cast<float>(width), static_cast<float>(height) };
            cameraInput.Apply(frame, camera, controller, viewport);
            controller.Update(camera, static_cast<float>(clampedDelta));

            audio_system.Apply(audio_settings);

            const ocean_loom::PanelChanges panelChanges = ui.ConsumeChanges();
            const bool seaStateDirty = tools.ConsumeSeaStateDirty() || panelChanges.SeaState || (frameNumber == 0u);

            if (seaStateDirty)
            {
                ocean_loom::UpdateSpectrumParams(graph, settings.Sea);
                const ocean::SeaStateResult resolved = ocean::ApplySeaState(settings.Sea.State, settings.Sea.SpectrumBase);
                unresolvedSlopeVariance = ocean::UnresolvedSlopeVariance(resolved.Spectrum, rippleCutoff);
            }

            if (tools.ConsumeAtmosphereDirty() || panelChanges.Atmosphere)
            {
                ocean_loom::UpdateAtmosphereParams(graph, settings.Atmosphere);
            }

            if (panelChanges.FoamRebuild)
            {
                foamStepper.Invalidate();
            }

            const ocean::ClockTick clockTick = clock.Advance(clampedDelta, static_cast<double>(settings.Sea.TimeScale));

            const float aspect = static_cast<float>(width) / static_cast<float>(std::max(height, 1u));
            const math::Float3 cameraPosition = camera.Position();
            const ocean::CameraFrame cameraFrame
            {
                .ViewProjection = camera.ViewProjection(aspect),
                .Position = cameraPosition,
                .Extent = math::Float2{ static_cast<float>(width), static_cast<float>(height) },
            };
            const ocean::ViewFrame viewFrame =
                ocean::BuildViewFrame(cameraFrame, settings.Temporal, frameNumber, viewHistory);

            const ocean::WindSeaPhysics windPhysics = ocean::ResolveWind(settings.Sea.State);
            const float windDirectionRadians = settings.Sea.State.WindDirection * (std::numbers::pi_v<float> / 180.0f);
            const math::Float2 driftVelocity = ocean::ComputeFoamDriftVelocity(windDirectionRadians,
                                                                               windPhysics.WindSpeed,
                                                                               settings.Foam.WindDrift);
            ocean::FoamStepResult foamStep = foamStepper.Step(clockTick,
                                                              settings.Foam,
                                                              math::Float2{ cameraPosition.x, cameraPosition.z },
                                                              driftVelocity);
            foamStep.View.MaterialTint = math::Float3{ imports.FoamTint[0], imports.FoamTint[1], imports.FoamTint[2] };

            const ocean::LightingTerms lighting = MakeConstantSkyLighting(settings.Lighting);
            ocean::HostViewParameters viewParams =
                ocean::BuildViewParameters(viewFrame, cameraFrame, clockTick.Time, settings, cascades, foamStep.View, lighting);
            ocean::HostFrameConstants frameConstants =
                ocean::BuildFrameConstants(viewFrame, settings, lighting);
            frameConstants.UnresolvedSlopeVariance = unresolvedSlopeVariance;

            const ocean::SeaStateMaskSettings& seaStateMask = settings.Sea.Mask;
            frameConstants.SeaStateMaskInvSize = seaStateMask.Enabled ? 1.0f / std::max(seaStateMask.WorldSize, 1.0f) : 0.0f;
            frameConstants.SeaStateMaskOffset =
                ocean::OceanSeaStateMaskGraph::DriftOffset(seaStateMask, windDirectionRadians, clockTick.Time);
            frameConstants.SeaStateMaskSlickStrength = 1.0f;
            // cat's-paws show on a light sea. Above about 6 to 8 m/s the whole sea is rough, and they fade out
            frameConstants.SeaStateMaskCatpawStrength = 1.0f - std::clamp((windPhysics.WindSpeed - 6.0f) / 2.0f, 0.0f, 1.0f);
            frameConstants.SeaStateMaskMinEnergy = seaStateMask.MinEnergy;
            frameConstants.SeaStateMaskMaxEnergy = seaStateMask.MaxEnergy;
            const float windCos = std::cos(windDirectionRadians) * frameConstants.SeaStateMaskInvSize;
            const float windSin = std::sin(windDirectionRadians) * frameConstants.SeaStateMaskInvSize;
            frameConstants.SeaStateMaskWorldToUV = math::Float4{ windCos, windSin, -windSin, windCos };

            ocean::OceanSeaStateMaskGraph::SetParams(graph, seaStateMask, windDirectionRadians);

            ocean_loom::HostQuadtreeParams quadtreeParams =
                ocean_loom::BuildQuadtreeParams(viewParams, cameraPosition, settings.Surface.Cdlod);
            ApplyFrozenLod(settings.Debug.FreezeLodAndCulling, frozenLod, quadtreeParams, viewParams);

            ocean_loom::UpdateFrameUniforms(graph, viewParams, frameConstants, quadtreeParams);
            ocean_loom::SetSimulationParams(graph, static_cast<float>(clockTick.Time), settings.Sea.Choppiness);
            ocean_loom::ApplyFoamStep(graph, foamStep);
            ocean::OceanAtmosphereGraph::SetFrameParams(graph,
                                                        viewParams.InvViewProjection,
                                                        cameraPosition,
                                                        lighting.SunDirection);
            SetPerFramePassParams(graph,
                                  width,
                                  height,
                                  static_cast<float>(clampedDelta),
                                  settings,
                                  exposure,
                                  viewParams,
                                  display_target);

            graph.Enable(ocean::OceanTemporalGraph::ExposureReducePassKey(), exposure.Auto);
            graph.Enable(ocean::OceanTemporalGraph::AutoExposurePassKey(), exposure.Auto);
            graph.Enable(ocean_loom::ManualExposurePassKey(), true);
            graph.Enable(ocean_loom::OceanLoomTools::CapturePassKey(), tools.HasQueuedCapture());

            const loom::TickResult result = graph.Tick(std::chrono::duration<double>{ clampedDelta });
            ui.EndTick(graph);

            if (!HandleOceanTickStatus(result, graph, tools, submitted, frameNumber, viewHistory, viewFrame))
            {
                return false;
            }
        }

        return true;
    }

    int32_t Run(WindowedBoot& boot, const std::filesystem::path& asset_folder, const AppCommandLine& cli)
    {
        PlatformWindowSystem& platform = boot.Window.Platform();
        rhi::RhiSystem& rhiSystem = boot.Device.Rhi();
        rhi::Device& device = *rhiSystem.GetDevice();
        Swapchain& swapchain = *platform.GetActiveSwapchain();
        ResourceContext& resources = boot.Gpu.Resources();

        // the official backend draws into the UI image, as imgui_loom does
        const ImGuiModuleCreateInfo imguiInfo
        {
            .PlatformWindowHandle = platform.GetWindowHandle(),
            .Instance = rhiSystem.GetInstance(),
            .Device = &device,
            .VulkanApiVersion = rhiSystem.GetVulkanApiVersion(),
            .MinImageCount = swapchain.ImageCount(),
            .ImageCount = swapchain.ImageCount(),
            .ColorFormat = CommonFormats::RGBA8_UNorm,
            .InstallInputCallbacks = false,
            .FontDirectory = OCEAN_FFT_FONT_DIR,
            .IniFilePath = UiLayoutFile(),
            .Renderer = cli.Ui == UiBackend::Loom ? ImGuiRenderer::Loom : ImGuiRenderer::OfficialVulkan,
        };
        ImGuiModule imgui{ imguiInfo };
        input::FrameAssembler assembler{ 1024, 256 };
        InputAssemblerGuard assemblerGuard{ platform, assembler };

        ocean::OceanSettings settings{};
        ocean::OceanClock clock{};
        ArcballCamera camera{};
        ocean_loom::ExposureToolSettings exposure{};
        audio::AudioSettings audioSettings{};
        audio::AudioSystem audioSystem{};

        ocean::OceanSimulationSettings simulationLabels{};
        simulationLabels.Size = static_cast<uint32_t>(k_IfftSize);
        simulationLabels.WaveSize = ocean::PickWaveSize(device);
        const ocean::CascadeParameters labelCascades = ocean::MakeCascadeParameters(simulationLabels.Size);
        std::copy_n(labelCascades.LengthScales.begin(), ocean::k_CascadeCount, simulationLabels.LengthScales.begin());

        const ocean_loom::PanelContext panelContext
        {
            .Settings = settings,
            .Clock = clock,
            .Exposure = exposure,
            .Simulation = simulationLabels,
            .FrameSeconds = 0.0f,
        };
        const ocean_loom::ToolHostContext toolContext
        {
            .Device = device,
            .Resources = resources,
            .TargetSwapchain = swapchain,
            .Settings = settings,
            .Clock = clock,
            .Camera = camera,
            .Exposure = exposure,
            .Audio = audioSettings,
            .CaptureDirectory = cli.CaptureDirectory,
            .ToolPort = cli.ToolPort,
            .Validation = cli.Validation,
        };
        ocean_loom::OceanLoomTools tools{ toolContext };

        ocean_loom::OceanPanel panel{};
        ocean_loom::AudioPanel audioPanel{ audioSettings, audioSystem, cli.AmbianceFile.filename().string() };
        ocean_loom::OceanShell shell{ imgui.Fonts(), panel, audioPanel, tools };
        UiPass ui{ imgui, shell, panelContext, cli.Ui };


        const std::filesystem::path& bundlePath = boot.Content.Bundles().front().Path;
        rhi::ShaderLibraryResult<std::unique_ptr<rhi::ShaderLibrary>> library =
            rhi::ShaderLibrary::Open(bundlePath, rhi::k_SpirvProfileName);

        if (!library.has_value())
        {
            std::cerr << std::format("ShaderLibrary open failed: {}\n", rhi::ToString(library.error()));
            return 1;
        }

        std::expected<std::unique_ptr<pyramid::MipGenerator>, std::string> mipGenerator =
            pyramid::MipGenerator::Create(device, **library, pyramid::MipGeneratorCreateInfo{});

        if (!mipGenerator.has_value())
        {
            std::cerr << std::format("MipGenerator creation failed: {}\n", mipGenerator.error());
            return 1;
        }

        ocean::OceanSimulationMipChains mipChains{ **mipGenerator };
        pyramid::LoomMipChain seaStateMaskMips{ **mipGenerator, ocean::OceanSeaStateMaskGraph::MaskKey() };

        const color::SurfaceChoice surfaceChoice
        {
            .Format = swapchain.ImageFormat(),
            .Space = swapchain.ColorSpace(),
            .Encoding = EncodingForSwapchain(swapchain),
        };
        const color::DisplayTarget displayTarget =
            color::ResolveDisplayTarget(platform.GetActiveDisplayInfo().ColorCapabilities,
                                        surfaceChoice,
                                        color::DisplayOverrides
                                        {
                                            .PeakNits = std::nullopt,
                                            .BlackNits = std::nullopt,
                                            .PaperWhiteNits = cli.PaperWhiteNits.has_value() ?
                                                std::optional<float>{ static_cast<float>(*cli.PaperWhiteNits) } :
                                                std::nullopt,
                                        });

        loom::SwapchainFrameTarget target{ device, swapchain };

        // uncapped is for measuring: it presents with no vsync, where the surface offers that
        if (cli.Pacing == foundation::PacingMode::Uncapped)
        {
            const PresentModeChange change = target.SetPresentMode(PresentMode::Immediate);

            if (change == PresentModeChange::Unsupported || change == PresentModeChange::Invalid)
            {
                std::cerr << "--pacing=uncapped: the surface offers no immediate present; vsync stays on\n";
            }
        }
        const loom::FrameTargetBinding binding{ .Key = ocean_loom::k_Screen, .Target = target };
        loom::CollectingSink sink;

        const BuildArguments arguments
        {
            .Boot = boot,
            .Ui = ui,
            .Tools = tools,
            .Sink = sink,
            .Targets = std::span{ &binding, 1u },
            .MipChains = &mipChains,
            .SeaStateMaskMips = &seaStateMaskMips,
            .DisplayEncoding = displayTarget.Encoding,
            .Tonemapper = cli.Tonemapper,
            .Backend = cli.Ui,
        };

        std::unique_ptr<loom::Graph> graph = BuildGraph(arguments);

        if (!graph)
        {
            return 1;
        }

        if (cli.Ui == UiBackend::Loom)
        {
            ui.Attach(*graph, std::make_unique<imgui_loom::Renderer>(resources, device, k_UiDrawPass));
        }

        ocean_loom::GraphImports imports = ocean_loom::SupplyGraphImports(*graph, resources, asset_folder);
        tools.AttachGraph(*graph);
        panel.AttachGraph(*graph);

        if (!tools.StartServer())
        {
            device.WaitDeviceIdle();
            ui.Detach();
            ocean_loom::ReclaimGraphImports(*graph, imports);
            graph.reset();
            ocean_loom::DestroyGraphImports(resources, imports);
            return 1;
        }

        StartAmbiance(audioSystem, audioSettings, cli.AmbianceFile, shell);

        const bool ran = RunFrames(boot,
                                   *graph,
                                   imports,
                                   imgui,
                                   assembler,
                                   ui,
                                   tools,
                                   clock,
                                   camera,
                                   settings,
                                   exposure,
                                   audioSystem,
                                   audioSettings,
                                   displayTarget,
                                   cli);
        audioSystem.Stop();
        ui.PrintCounts();

        // the renderer goes with the GPU idle and before the graph: its destroys wait on the graph's timeline
        device.WaitDeviceIdle();
        ui.Detach();

        // the graph waits for its own work before captures flush and imports, ImGui, mipChains and the target go
        ocean_loom::ReclaimGraphImports(*graph, imports);
        graph.reset();
        tools.FlushCaptures();
        tools.StopServer();
        ocean_loom::DestroyGraphImports(resources, imports);

        if (sink.ErrorCount() != 0)
        {
            PrintDiagnostics(sink);
            return 1;
        }

        return ran ? 0 : 1;
    }

    std::vector<bootstrap::Need> AppNeeds(UiBackend ui_backend)
    {
        std::vector<bootstrap::Need> needs;
        needs.append_range(bootstrap::ShaderObjectNeeds());
        needs.append_range(bootstrap::QueryPoolNeeds());
        needs.push_back(bootstrap::NeutralNeed(bootstrap::DeviceCapability::MeshShader, bootstrap::NeedLevel::Wanted));

        // imgui_loom: one DrawIndirectCount per UI draw, and firstInstance picks each command's clip and texture
        if (ui_backend == UiBackend::Loom)
        {
            needs.push_back(bootstrap::NeutralNeed(bootstrap::DeviceCapability::DrawIndirectCount, bootstrap::NeedLevel::Required));
            needs.push_back(bootstrap::Need
            {
                .Name = imgui_loom::k_DrawIndirectFirstInstanceFeature,
                .Kind = bootstrap::NeedKind::DeviceFeature,
                .Level = bootstrap::NeedLevel::Required,
            });
        }

        return needs;
    }
}

int main(int argc, char* argv[])
{
    foundation::process::InstallCrashReport();
    const std::expected<AppCommandLine, int32_t> parsed = ParseCommandLine(argc, argv);

    if (!parsed.has_value())
    {
        return parsed.error();
    }

    const AppCommandLine& cli = *parsed;

    const PlatformWindowCreateInfo windowInfo
    {
        "DiamondDogs - OceanFft (Loom)",
        nullptr, // the primary display
        cli.WindowMode,
        static_cast<uint32_t>(cli.WindowWidth),
        static_cast<uint32_t>(cli.WindowHeight),
        100,
        100,
        60.0f,
        PlatformWindowBehaviorFlags{ true, true, true, false, false }
    };

    const bootstrap::DeviceConfig config
    {
        .ApiVersion = rhi::ApiVersion::Latest,
        .Validation = (cli.Validation == ocean_loom::ValidationMode::Enabled)
                          ? rhi::ValidationLayers::Full
                          : rhi::ValidationLayers::None,
        .ApplicationName = "OceanFftLoom",
    };

    const std::filesystem::path assetFolder =
        (argc > 0 && argv[0] != nullptr) ? std::filesystem::path{ argv[0] }.parent_path() : std::filesystem::current_path();

    const std::vector<bootstrap::Need> needs = AppNeeds(cli.Ui);
    WindowedBoot boot;

    if (!StartWindowedBoot(boot, std::span{ argv, static_cast<size_t>(argc) }, k_Bundles, needs, config, windowInfo))
    {
        return 1;
    }

    return Run(boot, assetFolder, cli);
}
