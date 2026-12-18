#include "ArcballCamera.hpp"
#include "ArcballController.hpp"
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
#include "FrameLimit.hpp"
#include "FramePlan.hpp"
#include "FrameTarget.hpp"
#include "GpuPyramid.hpp"
#include "GraphBuilder.hpp"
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
#include "WindowedBoot.hpp"
#include "math/MathStorage.hpp"
#include "timing/FramePacer.hpp"
#include "utility/Delegate.hpp"
#include <imgui.h>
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
    constexpr int32_t k_RefusedToolPort = -1;
    // At most one presented frame on its way to the display when a frame starts: the lowest latency
    constexpr uint32_t k_DefaultFramesToDisplay = 1u;
    // The pacer sleeps to within this of a deadline, then spins
    constexpr std::chrono::microseconds k_PacerSpinMargin{ 300 };
    // One present reaches the display within a few refreshes; a second means the wait is broken
    constexpr std::chrono::nanoseconds k_PresentWaitTimeout{ 1'000'000'000 };
    constexpr loom::SequenceKey k_UiSequence{ "Ocean.Ui.Sequence" };
    constexpr loom::PassKey k_UiPass{ "Ocean.Ui" };
    constexpr loom::AnchorKey k_UiDoneAnchor{ "Ocean.Ui.Done" };

    struct AppCommandLine
    {
        int32_t FrameLimit{ 0 };
        int32_t WindowWidth{ 1600 };
        int32_t WindowHeight{ 900 };
        PlatformWindowMode WindowMode{ PlatformWindowMode::Windowed };
        ocean_loom::ValidationMode Validation{ ocean_loom::ValidationMode::Enabled };
        std::filesystem::path CaptureDirectory{ "captures" };
        std::optional<int32_t> ToolPort;
        std::optional<double> FixedDeltaSeconds;
        // no --pacing: VRR ceiling on an adaptive-sync display, else vsync alone (see PacerSettingsFor)
        std::optional<foundation::PacingMode> Pacing;
        double CadenceHz{ 0.0 };
        uint32_t MaxFramesToDisplay{ k_DefaultFramesToDisplay };
        color::TonemapperKind Tonemapper{ color::TonemapperKind::AgXPunchy };
    };

    // --tonemapper=agx|punchy|neutral. False for anything else
    [[nodiscard]] bool ParseTonemapper(std::string_view value, color::TonemapperKind& kind) noexcept
    {
        if (value == "agx")
        {
            kind = color::TonemapperKind::AgX;
            return true;
        }

        if (value == "punchy")
        {
            kind = color::TonemapperKind::AgXPunchy;
            return true;
        }

        if (value == "neutral")
        {
            kind = color::TonemapperKind::KhronosNeutral;
            return true;
        }

        return false;
    }

    // --pacing=uncapped|vrr|cadence:<hz>. False for anything else
    [[nodiscard]] bool ParsePacing(std::string_view value, foundation::PacingMode& mode, double& cadence_hz) noexcept
    {
        if (value == "uncapped")
        {
            mode = foundation::PacingMode::Uncapped;
            return true;
        }

        if (value == "vrr")
        {
            mode = foundation::PacingMode::VrrCeiling;
            return true;
        }

        constexpr std::string_view k_CadencePrefix{ "cadence:" };

        if (!value.starts_with(k_CadencePrefix))
        {
            return false;
        }

        const std::string_view hzText = value.substr(k_CadencePrefix.size());
        double hz = 0.0;
        const std::from_chars_result result = std::from_chars(hzText.data(), hzText.data() + hzText.size(), hz);

        if (result.ec != std::errc{} || result.ptr != hzText.data() + hzText.size() || hz <= 0.0)
        {
            return false;
        }

        mode = foundation::PacingMode::FixedCadence;
        cadence_hz = hz;
        return true;
    }

    [[nodiscard]] bool ParseInt32(std::string_view text, int32_t& out) noexcept
    {
        const char* begin = text.data();
        const char* end = text.data() + text.size();
        const std::from_chars_result result = std::from_chars(begin, end, out);
        return result.ec == std::errc{} && result.ptr == end;
    }

    [[nodiscard]] bool ParseDouble(std::string_view text, double& out) noexcept
    {
        const char* begin = text.data();
        const char* end = text.data() + text.size();
        const std::from_chars_result result = std::from_chars(begin, end, out);
        return result.ec == std::errc{} && result.ptr == end;
    }

    [[nodiscard]] AppCommandLine ParseCommandLine(int argc, char* argv[])
    {
        AppCommandLine cli{};
        cli.FrameLimit = ParseFrameLimit(argc, argv);

        for (int index = 1; index < argc; ++index)
        {
            const std::string_view argument{ argv[index] };

            if (argument.starts_with("--tool-port="))
            {
                int32_t parsedPort = k_RefusedToolPort;

                if (ParseInt32(argument.substr(12u), parsedPort))
                {
                    cli.ToolPort = parsedPort;
                }
                else
                {
                    cli.ToolPort = k_RefusedToolPort;
                }
            }
            else if (argument == "--validation=off")
            {
                cli.Validation = ocean_loom::ValidationMode::Disabled;
            }
            else if (argument == "--borderless")
            {
                cli.WindowMode = PlatformWindowMode::FullScreenWindowed;
            }
            else if (argument.starts_with("--window="))
            {
                const std::string_view spec = argument.substr(9u);
                const size_t cross = spec.find('x');

                if (cross != std::string_view::npos)
                {
                    int32_t width = 0;
                    int32_t height = 0;

                    if (ParseInt32(spec.substr(0u, cross), width) &&
                        ParseInt32(spec.substr(cross + 1u), height) &&
                        width > 0 && height > 0)
                    {
                        cli.WindowWidth = width;
                        cli.WindowHeight = height;
                    }
                }
            }
            else if (argument.starts_with("--capture="))
            {
                const std::string_view dir = argument.substr(10u);

                if (!dir.empty())
                {
                    cli.CaptureDirectory = std::filesystem::path{ dir };
                }
            }
            else if (argument.starts_with("--pacing="))
            {
                foundation::PacingMode mode = foundation::PacingMode::Invalid;
                double cadenceHz = 0.0;

                if (ParsePacing(argument.substr(9u), mode, cadenceHz))
                {
                    cli.Pacing = mode;
                    cli.CadenceHz = cadenceHz;
                }
                else
                {
                    std::cerr << std::format("unknown {} (uncapped, vrr, cadence:<hz>); using the default\n", argument);
                }
            }
            else if (argument.starts_with("--tonemapper="))
            {
                color::TonemapperKind kind = color::TonemapperKind::AgXPunchy;

                if (ParseTonemapper(argument.substr(13u), kind))
                {
                    cli.Tonemapper = kind;
                }
                else
                {
                    std::cerr << std::format("unknown {} (agx, punchy, neutral); using punchy\n", argument);
                }
            }
            else if (argument.starts_with("--latency="))
            {
                int32_t frames = 0;

                if (ParseInt32(argument.substr(10u), frames) && frames >= 0)
                {
                    cli.MaxFramesToDisplay = static_cast<uint32_t>(frames);
                }
            }
            else if (argument.starts_with("--dt="))
            {
                double dt = 0.0;

                if (ParseDouble(argument.substr(5u), dt) && dt > 0.0)
                {
                    cli.FixedDeltaSeconds = dt;
                }
            }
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

    // The ImGui pass. It owns the ImGui frame: Begin before the Tick, and the Record callback renders it over the
    // composited screen target. When Tick records nothing, End closes the frame so that the next Begin is valid.
    class UiPass
    {
    public:
        UiPass(ImGuiModule& imgui_module,
               ocean_loom::OceanPanel& ocean_panel,
               const ocean_loom::PanelContext& panel_context,
               ArcballCamera& _camera) noexcept :
            imgui{ &imgui_module },
            panel{ &ocean_panel },
            context{ panel_context },
            camera{ &_camera }
        {
        }

        void Begin()
        {
            imgui->BeginFrame();
            ImGuiIO& io = ImGui::GetIO();
            const CameraViewport viewport{ io.DisplaySize.x, io.DisplaySize.y };

            const bool anyDragButton = ImGui::IsMouseDown(ImGuiMouseButton_Left) ||
                                       ImGui::IsMouseDown(ImGuiMouseButton_Right) ||
                                       ImGui::IsMouseDown(ImGuiMouseButton_Middle);
            const bool wantDrag = !io.WantCaptureMouse && anyDragButton;

            if (wantDrag && !dragging)
            {
                controller.BeginManipulation(*camera);
                dragging = true;
            }
            else if (!wantDrag && dragging)
            {
                controller.EndManipulation();
                dragging = false;
            }

            if (!io.WantCaptureMouse)
            {
                const ImVec2 delta = io.MouseDelta;
                const math::Float2 cursor{ io.MousePos.x, io.MousePos.y };
                const math::Float2 previousCursor{ io.MousePos.x - delta.x, io.MousePos.y - delta.y };

                if (ImGui::IsMouseDragging(ImGuiMouseButton_Left))
                {
                    controller.Orbit(*camera, -delta.x * 0.005f, delta.y * 0.005f, CameraMotionKind::Drag);
                }
                else if (ImGui::IsMouseDragging(ImGuiMouseButton_Right) ||
                         ImGui::IsMouseDragging(ImGuiMouseButton_Middle))
                {
                    controller.PanScreen(*camera, previousCursor, cursor, viewport);
                }

                if (std::abs(io.MouseWheel) > 0.0f)
                {
                    controller.ZoomAt(*camera, io.MouseWheel * 0.15f, cursor, viewport, CameraMotionKind::Step);
                }

                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                {
                    controller.Focus(*camera, cursor, viewport, 0.35f);
                }
            }

            controller.Update(*camera, io.DeltaTime);

            // the changes of every Begin since the last Consume add up, so a frame that is not submitted loses none
            const ocean_loom::PanelChanges drawn = panel->Draw(context);
            changes.SeaState |= drawn.SeaState;
            changes.Atmosphere |= drawn.Atmosphere;
            changes.FoamRebuild |= drawn.FoamRebuild;
            rendered = false;
        }

        void End()
        {
            if (!rendered)
            {
                ImGui::EndFrame();
            }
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

        void Record(loom::RecordContext& context)
        {
            if (hideUi)
            {
                return;
            }

            imgui->Render(context.CommandBuffer().Handle());
            rendered = true;
        }

    private:
        ImGuiModule* imgui;
        ocean_loom::OceanPanel* panel;
        ocean_loom::PanelContext context;
        ArcballCamera* camera;
        ArcballController controller{};
        ocean_loom::PanelChanges changes{};
        bool dragging{ false };
        bool rendered{ false };
        bool hideUi{ false };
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

    void RegisterUi(loom::GraphBuilder& graph, UiPass& ui)
    {
        const auto uiSequence = [&ui](loom::SequenceBuilder& sequence)
        {
            sequence.After(ocean_loom::CompositeDoneAnchor());

            const auto build = [&ui](loom::RecordBuilder& pass)
            {
                pass.Uses(ocean_loom::k_Screen, loom::ResourceAccess::ReadWrite, loom::ImageUse::ColorTarget);
                pass.Record(Delegate<void(loom::RecordContext&)>::Create<UiPass, &UiPass::Record>(&ui));
            };

            sequence.AddRecord(k_UiPass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, build);
            sequence.ExposeAnchor(k_UiDoneAnchor);
        };

        graph.AddSequence(k_UiSequence, uiSequence);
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
    };

    std::unique_ptr<loom::Graph> BuildGraph(const BuildArguments& arguments)
    {
        constexpr ocean::TemporalTaaMode taaMode = ocean::TemporalTaaMode::Enabled;
        constexpr ocean::TemporalAutoExposureMode autoExposureMode = ocean::TemporalAutoExposureMode::Enabled;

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
                                     taaMode,
                                     autoExposureMode);
        ocean_loom::RegisterComposite(
            builder,
            taaMode,
            autoExposureMode,
            Delegate<void(loom::RecordContext&)>::Create<ocean_loom::OceanLoomTools,
                                                         &ocean_loom::OceanLoomTools::RecordManualExposure>(&arguments.Tools),
            arguments.Tonemapper,
            arguments.DisplayEncoding);
        RegisterUi(builder, arguments.Ui);
        arguments.Tools.RegisterCapturePass(builder, k_UiDoneAnchor);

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

    // Returns false when a Tick fails
    bool RunFrames(WindowedBoot& boot,
                   loom::Graph& graph,
                   const ocean_loom::GraphImports& imports,
                   UiPass& ui,
                   ocean_loom::OceanLoomTools& tools,
                   ocean::OceanClock& clock,
                   ArcballCamera& camera,
                   const ocean::OceanSettings& settings,
                   const ocean_loom::ExposureToolSettings& exposure,
                   const color::DisplayTarget& display_target,
                   const AppCommandLine& cli)
    {
        PlatformWindowSystem& platform = boot.Window.Platform();
        Swapchain& swapchain = *platform.GetActiveSwapchain();
        ResourceContext& resources = boot.Gpu.Resources();
        const ocean::CascadeTerms cascades = MakeCascadeTerms();
        ocean::FoamStepper foamStepper{};
        ocean::ViewHistory viewHistory{};
        std::optional<ocean_loom::HostQuadtreeParams> frozenQuadtreeParams{};
        std::optional<std::array<math::Float4, 6>> frozenFrustumPlanes{};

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
        int32_t uploadSlot = 0;

        while (!platform.ShouldWindowClose() &&
               !tools.QuitRequested() &&
               (cli.FrameLimit <= 0 || submitted < cli.FrameLimit))
        {
            // the pacer decides when the frame starts: before input, so the frame reads the newest input
            (void)pacer.WaitForFrameStart(platform.GetActiveSwapchain()->LastPresentId());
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

            tools.BeginFrame(frameNumber, static_cast<int32_t>(width), static_cast<int32_t>(height));

            if (tools.QuitRequested())
            {
                break;
            }

            // the panel's edits come from the last frame's Begin; the first frame uploads the starting sea state
            const ocean_loom::PanelChanges panelChanges = ui.ConsumeChanges();
            const bool seaStateDirty = tools.ConsumeSeaStateDirty() || panelChanges.SeaState || (frameNumber == 0u);

            if (seaStateDirty)
            {
                ocean_loom::UpdateSpectrumParams(graph, resources, imports, uploadSlot, settings.Sea);
                const ocean::SeaStateResult resolved = ocean::ApplySeaState(settings.Sea.State, settings.Sea.SpectrumBase);
                unresolvedSlopeVariance = ocean::UnresolvedSlopeVariance(resolved.Spectrum, rippleCutoff);
            }

            if (tools.ConsumeAtmosphereDirty() || panelChanges.Atmosphere)
            {
                ocean_loom::UpdateAtmosphereParams(graph, resources, imports, uploadSlot, settings.Atmosphere);
            }

            if (panelChanges.FoamRebuild)
            {
                foamStepper.Invalidate();
            }

            const auto now = std::chrono::steady_clock::now();
            const double rawDelta = std::chrono::duration<double>{ now - last }.count();
            last = now;
            const double clampedDelta = cli.FixedDeltaSeconds.value_or(std::clamp(rawDelta, 0.0, 0.1));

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

            if (settings.Debug.FreezeLodAndCulling)
            {
                if (!frozenQuadtreeParams.has_value())
                {
                    frozenQuadtreeParams = quadtreeParams;
                    std::array<math::Float4, 6> planes{};

                    for (size_t i = 0; i < 6u; ++i)
                    {
                        planes[i] = viewParams.FrustumPlanes[i];
                    }

                    frozenFrustumPlanes = planes;
                }

                quadtreeParams = *frozenQuadtreeParams;

                for (size_t i = 0; i < 6u; ++i)
                {
                    viewParams.FrustumPlanes[i] = (*frozenFrustumPlanes)[i];
                }
            }
            else
            {
                frozenQuadtreeParams.reset();
                frozenFrustumPlanes.reset();
            }

            ocean_loom::UpdateFrameUniforms(graph,
                                            resources,
                                            imports,
                                            uploadSlot,
                                            viewParams,
                                            frameConstants,
                                            quadtreeParams);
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
            ui.SetHidden(tools.CaptureHidesUi());
            graph.Enable(ocean_loom::OceanLoomTools::CapturePassKey(), tools.HasQueuedCapture());

            ui.Begin();
            const loom::TickResult result = graph.Tick(std::chrono::duration<double>{ clampedDelta });
            ui.End();

            switch (result.Status)
            {
            case loom::TickStatus::Submitted:
                tools.OnFrameSubmitted(graph.LastSubmit().Value);
                ++submitted;
                ++frameNumber;
                uploadSlot = (uploadSlot + 1) % ocean_loom::k_FrameUploadSlots;
                viewHistory = viewFrame.Next;
                break;
            case loom::TickStatus::NoFrameSlot:
                if (!graph.WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs)))
                {
                    std::cerr << "timed out on a frame slot\n" << graph.ExplainLastTick();
                    return false;
                }
                break;
            case loom::TickStatus::NothingToRun:
            case loom::TickStatus::TargetNotReady:
                break;
            case loom::TickStatus::Invalid:
            case loom::TickStatus::Failed:
                std::cerr << "Tick failed\n" << graph.ExplainLastTick();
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

        const ImGuiModuleCreateInfo imguiInfo
        {
            .PlatformWindowHandle = platform.GetWindowHandle(),
            .Instance = rhiSystem.GetInstance(),
            .Device = &device,
            .VulkanApiVersion = rhiSystem.GetVulkanApiVersion(),
            .MinImageCount = swapchain.ImageCount(),
            .ImageCount = swapchain.ImageCount(),
            .ColorFormat = swapchain.ImageFormat(),
            .InstallInputCallbacks = true,
            .FontDirectory = OCEAN_FFT_FONT_DIR,
        };
        ImGuiModule imgui{ imguiInfo };

        ocean::OceanSettings settings{};
        ocean::OceanClock clock{};
        ArcballCamera camera{};
        ocean_loom::ExposureToolSettings exposure{};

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
        };
        ocean_loom::OceanPanel panel{ imgui.Fonts() };
        UiPass ui{ imgui, panel, panelContext, camera };

        const ocean_loom::ToolHostContext toolContext
        {
            .Device = device,
            .Resources = resources,
            .TargetSwapchain = swapchain,
            .Settings = settings,
            .Clock = clock,
            .Camera = camera,
            .Exposure = exposure,
            .CaptureDirectory = cli.CaptureDirectory,
            .ToolPort = cli.ToolPort,
            .Validation = cli.Validation,
        };
        ocean_loom::OceanLoomTools tools{ toolContext };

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
                                        color::DisplayOverrides{});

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
        };

        std::unique_ptr<loom::Graph> graph = BuildGraph(arguments);

        if (!graph)
        {
            return 1;
        }

        ocean_loom::GraphImports imports = ocean_loom::SupplyGraphImports(*graph, resources, asset_folder);
        tools.AttachGraph(*graph);
        panel.AttachGraph(*graph);

        if (!tools.StartServer())
        {
            graph.reset();
            ocean_loom::DestroyGraphImports(resources, imports);
            return 1;
        }

        const bool ran = RunFrames(boot, *graph, imports, ui, tools, clock, camera, settings, exposure, displayTarget, cli);

        // the graph waits for its own work before captures flush and imports, ImGui, mipChains and the target go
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

    std::vector<bootstrap::Need> AppNeeds()
    {
        std::vector<bootstrap::Need> needs;
        needs.append_range(bootstrap::ShaderObjectNeeds());
        needs.append_range(bootstrap::QueryPoolNeeds());
        needs.push_back(bootstrap::NeutralNeed(bootstrap::DeviceCapability::MeshShader, bootstrap::NeedLevel::Wanted));
        return needs;
    }
}

int main(int argc, char* argv[])
{
    foundation::process::InstallCrashReport();
    const AppCommandLine cli = ParseCommandLine(argc, argv);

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

    const std::vector<bootstrap::Need> needs = AppNeeds();
    WindowedBoot boot;

    if (!StartWindowedBoot(boot, std::span{ argv, static_cast<size_t>(argc) }, k_Bundles, needs, config, windowInfo))
    {
        return 1;
    }

    return Run(boot, assetFolder, cli);
}
