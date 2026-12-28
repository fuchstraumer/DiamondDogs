#include "CaptureImport.hpp"
#include "CommandBuffer.hpp"
#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "DeviceCapability.hpp"
#include "DeviceConfig.hpp"
#include "DeviceFilter.hpp"
#include "DeviceRequirements.hpp"
#include "DisplayTarget.hpp"
#include "FrameCapture.hpp"
#include "FrameTarget.hpp"
#include "GpuTimers.hpp"
#include "GraphBuilder.hpp"
#include "ImGuiModule.hpp"
#include "InputFrame.hpp"
#include "LoadedBundle.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomGraph.hpp"
#include "PassBuilders.hpp"
#include "PlanetCamera.hpp"
#include "PlanetGraph.hpp"
#include "PlatformSystem.hpp"
#include "PlatformTypes.hpp"
#include "process/CrashReport.hpp"
#include "RecordContext.hpp"
#include "ResourceContext.hpp"
#include "RhiSystem.hpp"
#include "SequenceBuilder.hpp"
#include "ShaderLibrary.hpp"
#include "SpineNeeds.hpp"
#include "Swapchain.hpp"
#include "SwapchainFrameTarget.hpp"
#include "TerrainLoom.hpp"
#include "PlanetSky.hpp"
#include "ViewOptions.hpp"
#include "geo/Drainage.hpp"
#include "WindowedBoot.hpp"
#include "utility/Delegate.hpp"
#include <imgui.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <iostream>
#include <memory>
#include <numbers>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// PlanetView, T0 (README.md): one PlanetGen frame drawn as a lit planet with an atmosphere. Orbit camera on the mouse:
// left drag moves over the planet, right drag turns and tilts, the wheel zooms.
namespace
{
    constexpr int32_t k_FrameSlots = 2;
    constexpr double k_SettleSeconds = 0.1;
    constexpr int64_t k_TimeoutNs = 5'000'000'000;
    constexpr uint32_t k_WindowWidth = 1600u;
    constexpr uint32_t k_WindowHeight = 900u;
    // the Hillaire atmosphere's ground radius (AtmosphereLoom.cpp), so the sky and the sea agree (terrain plan section 12)
    constexpr double k_PlanetRadius = 6'360'000.0;
    // the Hillaire top radius minus the ground radius (AtmosphereLoom.cpp)
    constexpr double k_AtmosphereTop = 100'000.0;
    constexpr loom::SequenceKey k_UiSequence{ "Planet.Ui.Sequence" };
    constexpr loom::PassKey k_UiPass{ "Planet.Ui" };
    constexpr loom::AnchorKey k_UiDone{ "Planet.Ui.Done" };
    constexpr loom::PassKey k_ScreenshotPass{ "Planet.Screenshot" };

    constexpr bootstrap::BundleRequest k_Bundles[]
    {
        bootstrap::BundleRequest
        {
            .FileName = "PlanetView.ldmanifest",
            .BuildTreePath = PLANET_VIEW_MANIFEST,
            .Profile = rhi::k_SpirvProfileName,
        },
    };

    // The knobs on the panel
    struct ViewSettings
    {
        float HeightScale{ 1.0f };
        // the subsolar point, in degrees
        float SunLatitude{ 15.0f };
        float SunLongitude{ 30.0f };
        float ExposureEv{ 0.0f };
        float SkyScale{ 1.0f };
        float StarScale{ 0.05f };
        // the terrain LOD split threshold, in pixels of projected error
        float LodPixels{ 2.0f };
        bool ShowLodLevels{ false };
        // the drainage overlay, as TerrainOverlay values, and the river threshold (log10 km^2)
        int32_t Overlay{ 0 };
        float RiverThresholdLog10{ 5.0f };
        bool UseTaa{ true };
        float TaaBlendAlpha{ 0.1f };
    };

    // The 8-sample Halton (2, 3) sequence in pixels, centred on 0
    [[nodiscard]] double Halton(uint32_t index, uint32_t base) noexcept
    {
        double result = 0.0;
        double fraction = 1.0 / static_cast<double>(base);

        while (index > 0u)
        {
            result += fraction * static_cast<double>(index % base);
            index /= base;
            fraction /= static_cast<double>(base);
        }

        return result;
    }

    [[nodiscard]] math::Double3 SunDirection(const ViewSettings& settings) noexcept
    {
        const double latitude = settings.SunLatitude * (std::numbers::pi / 180.0);
        const double longitude = settings.SunLongitude * (std::numbers::pi / 180.0);
        return math::Double3(std::cos(latitude) * std::cos(longitude),
                             std::cos(latitude) * std::sin(longitude),
                             std::sin(latitude));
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

    [[nodiscard]] std::optional<capture::CaptureEncoding> CaptureEncodingFor(ColorSpace color_space) noexcept
    {
        switch (color_space)
        {
        case ColorSpace::sRGB_Nonlinear:
            return capture::CaptureEncoding::sRGB;
        case ColorSpace::Extended_sRGB_Linear:
            return capture::CaptureEncoding::LinearExtendedSRGB;
        case ColorSpace::HDR10_ST2084:
            return capture::CaptureEncoding::HDR10_PQ;
        default:
            return std::nullopt;
        }
    }

    void PrintDiagnostics(const loom::CollectingSink& sink)
    {
        for (const loom::Diagnostic& diagnostic : sink.Diagnostics())
        {
            std::cerr << std::format("{} {}: {} (pass '{}', resource '{}')\n", loom::ToString(diagnostic.Code),
                                     loom::ToString(diagnostic.Severity), loom::SummaryOf(diagnostic.Code),
                                     diagnostic.Pass.Name, diagnostic.Resource.Name);
        }
    }

    // One line about the drainage classification: the cost, the outlets, the largest basins and the depressions
    void PrintDrainageSummary(const planet_view::HeightField& field, const geo::DrainageField& drainage, double milliseconds)
    {
        std::vector<float> outletAreas;

        for (uint64_t cell = 0u; cell < field.Elevation_m.size(); ++cell)
        {
            if (drainage.Outlet[cell] == static_cast<int64_t>(cell))
            {
                outletAreas.push_back(drainage.Area_km2[cell]);
            }
        }

        std::ranges::sort(outletAreas, std::ranges::greater{});
        std::string largest;

        for (size_t basin = 0u; basin < std::min<size_t>(outletAreas.size(), 5u); ++basin)
        {
            largest += std::format("{}{:.2f}", largest.empty() ? "" : ", ", outletAreas[basin] / 1.0e6f);
        }

        float deepest = 0.0f;

        for (const geo::SinkBasin& sink : drainage.Sinks)
        {
            deepest = std::max(deepest, sink.MaxDepth_m);
        }

        std::println("drainage: {:.1f} ms, {} outlets, largest basins {} Mkm^2, {} closed depressions (deepest {:.0f} m)",
                     milliseconds, outletAreas.size(), largest, drainage.Sinks.size(), deepest);
    }

    // ImGui: the panel. Begin before the Tick; Record draws over the composited screen.
    class UiPass
    {
    public:
        UiPass(ImGuiModule& imgui_module, planet_view::PlanetCamera& planet_camera, ViewSettings& view_settings,
               std::string capture_label) noexcept :
            imgui{ &imgui_module },
            camera{ &planet_camera },
            settings{ &view_settings },
            label{ std::move(capture_label) }
        {
        }

        // The terrain's last LOD selection, shown on the panel
        void ShowLod(const planet_view::TerrainResources& terrain_resources) noexcept
        {
            terrain = &terrain_resources;
        }

        void Begin()
        {
            imgui->BeginFrame();

            const double altitudeKm = (camera->EyePlanet().Length() - k_PlanetRadius) / 1000.0;

            ImGui::Begin("PlanetView");
            ImGui::TextUnformatted(label.c_str());
            const planet_view::CameraPose pose = planet_view::PoseFromState(camera->Current());
            ImGui::Text("eye altitude %.1f km", altitudeKm);
            ImGui::Text("--camera=%.4f,%.4f,%.3f,%.2f,%.2f", pose.LatitudeDeg, pose.LongitudeDeg, pose.DistanceKm,
                        pose.HeadingDeg, pose.TiltDeg);
            ImGui::SliderFloat("height scale", &settings->HeightScale, 1.0f, 50.0f);
            ImGui::SliderFloat("sun latitude", &settings->SunLatitude, -90.0f, 90.0f);
            ImGui::SliderFloat("sun longitude", &settings->SunLongitude, -180.0f, 180.0f);
            ImGui::SliderFloat("exposure EV", &settings->ExposureEv, -6.0f, 6.0f);
            ImGui::SliderFloat("sky scale", &settings->SkyScale, 0.0f, 4.0f);
            ImGui::SliderFloat("star scale", &settings->StarScale, 0.0f, 16.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
            ImGui::Checkbox("TAA", &settings->UseTaa);
            ImGui::SliderFloat("LOD pixels", &settings->LodPixels, 0.25f, 16.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
            ImGui::Checkbox("show LOD levels", &settings->ShowLodLevels);
            ImGui::Combo("drainage overlay", &settings->Overlay, "none\0rivers\0basins\0depressions\0");
            ImGui::SliderFloat("river threshold log10 km2", &settings->RiverThresholdLog10, 3.0f, 7.0f);

            if (terrain != nullptr)
            {
                const planet_view::TerrainLodReport& report = terrain->Report();
                ImGui::Text("patches %u drawn of %u leaves, %u behind the horizon", report.Uploaded,
                            report.Stats.Leaves, report.Stats.HorizonCulled);
                ImGui::Text("deepest level %u, %u balance splits", report.Stats.DeepestLevel, report.Stats.BalanceSplits);

                if (report.Truncated)
                {
                    ImGui::TextUnformatted("patch limit reached: raise LOD pixels");
                }
            }

            ImGui::End();
            rendered = false;
        }

        void End() const
        {
            if (!rendered)
            {
                ImGui::EndFrame();
            }
        }

        void Record(loom::RecordContext& context)
        {
            imgui->Render(context.CommandBuffer().Handle());
            rendered = true;
        }

    private:
        ImGuiModule* imgui;
        planet_view::PlanetCamera* camera;
        ViewSettings* settings;
        const planet_view::TerrainResources* terrain{ nullptr };
        std::string label;
        bool rendered{ false };
    };

    // Copies the screen of one frame to a PNG (--screenshot-frame)
    class Screenshot
    {
    public:
        Screenshot(ResourceContext& resources, const Swapchain& swapchain, std::optional<int32_t> frame) :
            target{ &swapchain },
            wantedFrame{ frame },
            capture{ resources, 1u, CaptureDirectory(), 1u }
        {
        }

        // FrameCapture writes into the folder and does not make it
        [[nodiscard]] static std::filesystem::path CaptureDirectory()
        {
            const std::filesystem::path directory{ "captures" };
            std::error_code error;
            std::filesystem::create_directories(directory, error);
            return directory;
        }

        [[nodiscard]] bool DueAt(int32_t frame) const noexcept
        {
            return wantedFrame.has_value() && *wantedFrame == frame;
        }

        void Record(loom::RecordContext& context)
        {
            const std::optional<loom::AcquiredTarget> acquired = context.TargetOf(planet_view::k_Screen);
            const std::optional<capture::CaptureEncoding> encoding = CaptureEncodingFor(target->ColorSpace());

            if (!acquired.has_value() || !encoding.has_value())
            {
                std::cerr << "screenshot: the screen cannot be captured\n";
                return;
            }

            const math::Float2 extent = target->GetExtent();
            capture::CaptureSource source{};
            source.Image = acquired->Image;
            source.Width = static_cast<uint32_t>(extent.x);
            source.Height = static_cast<uint32_t>(extent.y);
            source.Format = target->ImageFormat();
            source.Encoding = *encoding;
            source.CurrentLayout = rhi::ImageLayout::TransferSource;
            source.SrcStages = rhi::PipelineStage::Copy;
            source.SrcAccess = rhi::Access::None;
            source.FinalLayout = rhi::ImageLayout::TransferSource;
            source.DstStages = rhi::PipelineStage::Copy;
            source.DstAccess = rhi::Access::None;
            (void)capture.RecordCopy(context.CommandBuffer(), 0u, source, std::format("planetview_{}", *wantedFrame));
        }

        void Flush()
        {
            capture.Flush();
        }

    private:
        const Swapchain* target;
        std::optional<int32_t> wantedFrame;
        capture::FrameCapture capture;
    };

    void RegisterUiAndScreenshot(loom::GraphBuilder& graph, UiPass& ui, Screenshot& screenshot)
    {
        const auto uiRecord = [&ui](loom::RecordBuilder& pass)
        {
            pass.Uses(planet_view::k_Screen, loom::ResourceAccess::ReadWrite, loom::ImageUse::ColorTarget);
            pass.Record(Delegate<void(loom::RecordContext&)>::Create<UiPass, &UiPass::Record>(&ui));
        };

        const auto uiSequence = [&uiRecord](loom::SequenceBuilder& sequence)
        {
            sequence.After(planet_view::CompositeDoneAnchor());
            sequence.AddRecord(k_UiPass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, uiRecord);
            sequence.ExposeAnchor(k_UiDone);
        };

        graph.AddSequence(k_UiSequence, uiSequence);

        const auto screenshotRecord = [&screenshot](loom::RecordBuilder& pass)
        {
            pass.After(k_UiDone);
            pass.Uses(planet_view::k_Screen, loom::ResourceAccess::Read, loom::ImageUse::TransferSource);
            pass.Record(Delegate<void(loom::RecordContext&)>::Create<Screenshot, &Screenshot::Record>(&screenshot));
        };

        graph.AddRecord(k_ScreenshotPass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, screenshotRecord);
    }

    struct BuildArguments
    {
        WindowedBoot& Boot;
        UiPass& Ui;
        Screenshot& Shot;
        loom::CollectingSink& Sink;
        std::span<const loom::FrameTargetBinding> Targets;
        color::DisplayEncoding Encoding;
    };

    std::unique_ptr<loom::Graph> BuildGraph(const BuildArguments& arguments)
    {
        loom::GraphBuilder builder{ "Planet.Graph", "Planet.Shaders" };
        planet_view::DeclarePlanetGraph(builder, color::TonemapperKind::AgXPunchy, arguments.Encoding);
        RegisterUiAndScreenshot(builder, arguments.Ui, arguments.Shot);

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

    // Planet frame -> view frame
    [[nodiscard]] math::Double3 ToView(const planet_view::ViewFrame& frame, const math::Double3& value) noexcept
    {
        return math::Double3(frame.Rotation[0].Dot(value), frame.Rotation[1].Dot(value), frame.Rotation[2].Dot(value));
    }

    // --gpu-timings: the mean GPU time of each pass over the frames after a warm-up, printed at exit
    class GpuTimingTable
    {
    public:
        static constexpr uint64_t k_WarmUpFrames = 60u;

        GpuTimingTable(const loom::Graph& graph, bool enabled) :
            active{ enabled }
        {
            for (const loom::KeyRef& passKey : graph.Compiled().PassKeys())
            {
                names.emplace(rhi::HashGpuTimerName(passKey.Name), std::string{ passKey.Name });
            }
        }

        void Collect(const loom::Graph& graph)
        {
            const std::optional<rhi::GpuTimingBlock> latest = active ? graph.LatestTimings() : std::nullopt;

            if (!latest.has_value() || latest->Submission <= lastSubmission)
            {
                return;
            }

            lastSubmission = latest->Submission;
            ++seen;

            if (seen <= k_WarmUpFrames)
            {
                return;
            }

            for (const rhi::GpuTiming& timing : latest->Timings)
            {
                totals[timing.Hash] += timing.Nanoseconds;
            }

            topLevel += latest->TopLevelNanoseconds;
            ++counted;
        }

        void Print() const
        {
            if (!active)
            {
                return;
            }

            if (counted == 0u)
            {
                std::println("gpu timings: no frames after the {} frame warm-up", k_WarmUpFrames);
                return;
            }

            std::vector<std::pair<double, std::string>> rows;

            for (const auto& [hash, nanoseconds] : totals)
            {
                const auto found = names.find(hash);
                std::string name = (found != names.end()) ? found->second : std::format("scope {:016x}", hash);
                rows.emplace_back(nanoseconds / static_cast<double>(counted) * 1e-6, std::move(name));
            }

            std::ranges::sort(rows, std::greater{});
            std::println("gpu timings: mean of {} frames (ms)", counted);

            for (const auto& [ms, name] : rows)
            {
                std::println("  {:8.4f}  {}", ms, name);
            }

            std::println("  {:8.4f}  total (top-level scopes)", topLevel / static_cast<double>(counted) * 1e-6);
        }

    private:
        bool active;
        std::unordered_map<uint64_t, std::string> names;
        std::unordered_map<uint64_t, double> totals;
        double topLevel{ 0.0 };
        uint64_t lastSubmission{ 0u };
        uint64_t seen{ 0u };
        uint64_t counted{ 0u };
    };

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

    struct LoopContext
    {
        WindowedBoot& Boot;
        loom::Graph& Graph;
        planet_view::TerrainResources& Terrain;
        planet_view::StarCube& Stars;
        planet_view::PlanetCamera& Camera;
        ViewSettings& Settings;
        ImGuiModule& ImGui;
        input::FrameAssembler& Assembler;
        UiPass& Ui;
        Screenshot& Shot;
        GpuTimingTable& Timings;
        const color::DisplayTarget& Display;
        const planet_view::ViewOptions& Options;
    };

    void ApplyPlanetCameraInput(const input::InputFrame& frame,
                                planet_view::PlanetCamera& camera,
                                uint32_t height) noexcept
    {
        if (!frame.IsCaptured(input::ControlId::MouseLeft))
        {
            const float deltaX = frame.State(input::ControlId::MouseX).Delta;
            const float deltaY = frame.State(input::ControlId::MouseY).Delta;

            if (frame.State(input::ControlId::MouseLeft).Down)
            {
                camera.Drag(deltaX, deltaY, static_cast<double>(height));
            }
            else if (frame.State(input::ControlId::MouseRight).Down)
            {
                camera.Turn(-deltaX * 0.005, deltaY * 0.005);
            }
        }

        const float wheelY = frame.State(input::ControlId::WheelY).Delta;

        if (wheelY != 0.0f && !frame.IsCaptured(input::ControlId::WheelY))
        {
            camera.Zoom(wheelY * 0.15);
        }
    }

    struct PlanetHistory
    {
        std::optional<planet_view::ViewFrame> Frame;
        planet_view::Double4x4 ViewProjection{};
        double JitterX{ 0.0 };
        double JitterY{ 0.0 };
    };

    bool HandlePlanetTickStatus(const loom::TickResult& result,
                                loom::Graph& graph,
                                int32_t& submitted,
                                uint32_t& frame_number,
                                PlanetHistory& history,
                                const planet_view::CameraFrame& camera,
                                const planet_view::Double4x4& jittered,
                                double jitter_x,
                                double jitter_y)
    {
        switch (result.Status)
        {
        case loom::TickStatus::Submitted:
            ++submitted;
            ++frame_number;
            history.Frame = camera.Frame;
            history.ViewProjection = jittered;
            history.JitterX = jitter_x;
            history.JitterY = jitter_y;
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

    // Returns false when a Tick fails
    bool RunFrames(const LoopContext& loop)
    {
        PlatformWindowSystem& platform = loop.Boot.Window.Platform();
        Swapchain& swapchain = *platform.GetActiveSwapchain();
        ResourceContext& resources = loop.Boot.Gpu.Resources();

        auto last = std::chrono::steady_clock::now();
        int32_t submitted = 0;
        uint32_t frameNumber = 0u;
        PlanetHistory history{};

        while (!platform.ShouldWindowClose() && (loop.Options.FrameLimit <= 0 || submitted < loop.Options.FrameLimit))
        {
            loop.Assembler.StartFrame();
            platform.Update();
            const ConsumerTimelineValue pending{ loop.Graph.Timeline(), loop.Graph.PendingValue() };
            resources.Tick(std::span{ &pending, 1u });

            const math::Float2 swapExtent = swapchain.GetExtent();
            uint32_t width = static_cast<uint32_t>(std::max(1.0f, swapExtent.x));
            uint32_t height = static_cast<uint32_t>(std::max(1.0f, swapExtent.y));

            if (const std::optional<loom::TargetExtents> extents = loop.Graph.ExtentsOf(planet_view::k_Screen);
                extents.has_value() && extents->Render.Width > 0 && extents->Render.Height > 0)
            {
                width = static_cast<uint32_t>(extents->Render.Width);
                height = static_cast<uint32_t>(extents->Render.Height);
            }

            const auto now = std::chrono::steady_clock::now();
            const double delta = std::clamp(std::chrono::duration<double>{ now - last }.count(), 0.0, 0.1);
            last = now;

            const input::InputFrame& rawFrame = loop.Assembler.FinishFrame();
            loop.ImGui.FeedInput(rawFrame);
            loop.Ui.Begin();
            loop.Assembler.SetCapture(loop.ImGui.CaptureState());
            const input::InputFrame& frame = loop.Assembler.FinishFrame();
            ApplyPlanetCameraInput(frame, loop.Camera, height);

            const double aspect = static_cast<double>(width) / static_cast<double>(height);
            const planet_view::CameraFrame camera = loop.Camera.Frame(aspect);

            // jitter in NDC: the Halton sample in pixels, times 2 / extent, added to the projected x and y
            const bool jitter = loop.Settings.UseTaa;
            const uint32_t sample = (frameNumber % 8u) + 1u;
            const double jitterX = jitter ? (Halton(sample, 2u) - 0.5) * 2.0 / static_cast<double>(width) : 0.0;
            const double jitterY = jitter ? (Halton(sample, 3u) - 0.5) * 2.0 / static_cast<double>(height) : 0.0;
            planet_view::Double4x4 jittered = camera.ViewProjection;

            for (size_t column = 0u; column < 4u; ++column)
            {
                jittered[0][column] += jittered[3][column] * jitterX;
                jittered[1][column] += jittered[3][column] * jitterY;
            }

            const planet_view::ViewFrame& before = history.Frame.has_value() ? *history.Frame : camera.Frame;
            const planet_view::Double4x4& beforeViewProjection = history.Frame.has_value() ? history.ViewProjection : jittered;

            const planet_view::TerrainFrameInputs terrainInputs
            {
                .Camera = camera,
                .JitteredViewProjection = jittered,
                .PreviousJitteredViewProjection = beforeViewProjection,
                .PreviousFrame = before,
                .JitterX = jitterX,
                .JitterY = jitterY,
                .PreviousJitterX = history.Frame.has_value() ? history.JitterX : jitterX,
                .PreviousJitterY = history.Frame.has_value() ? history.JitterY : jitterY,
                .HeightScale = loop.Settings.HeightScale,
                .PixelThreshold = loop.Settings.LodPixels,
                .ViewportHeight = height,
                .FieldOfViewY = planet_view::PlanetCamera::k_FovY,
                .ShowLevels = loop.Settings.ShowLodLevels,
                .Overlay = static_cast<planet_view::TerrainOverlay>(loop.Settings.Overlay),
                .RiverThresholdLog10 = loop.Settings.RiverThresholdLog10,
            };
            loop.Terrain.Update(loop.Graph, terrainInputs);

            const planet_view::FramePassInputs passInputs
            {
                .Width = width,
                .Height = height,
                .DeltaSeconds = static_cast<float>(delta),
                .JitteredViewProjection = jittered,
                .EyeView = camera.EyeView,
                .SunDirectionView = ToView(camera.Frame, SunDirection(loop.Settings)),
                // above the atmosphere the sky SH (made for a camera inside it) is wrong, and space adds no ambient
                .SkyScale = (camera.EyeView.y < k_AtmosphereTop) ? loop.Settings.SkyScale : 0.0f,
                .UseAtmosphere = camera.EyeView.y < k_AtmosphereTop,
                .ExposureCompensationEv = loop.Settings.ExposureEv,
                .TaaBlendAlpha = loop.Settings.TaaBlendAlpha,
                .UseTaa = loop.Settings.UseTaa && history.Frame.has_value(),
                .Display = loop.Display,
            };
            planet_view::SetFramePassParams(loop.Graph, passInputs);

            const planet_view::StarsFrameInputs starsInputs
            {
                .Width = width,
                .Height = height,
                .JitteredViewProjection = jittered,
                .View = camera.Frame,
                .Altitude = camera.EyeView.y,
                .FieldOfView = planet_view::PlanetCamera::k_FovY,
                .FaceSize = loop.Stars.FaceSize(),
                .RadianceScale = loop.Settings.StarScale,
                .InsideAtmosphere = camera.EyeView.y < k_AtmosphereTop,
            };
            planet_view::SetStarsParams(loop.Graph, starsInputs);
            loop.Graph.Enable(k_ScreenshotPass, loop.Shot.DueAt(submitted));

            const loom::TickResult result = loop.Graph.Tick(std::chrono::duration<double>{ delta });
            loop.Ui.End();
            loop.Timings.Collect(loop.Graph);

            if (!HandlePlanetTickStatus(result, loop.Graph, submitted, frameNumber, history, camera, jittered, jitterX, jitterY))
            {
                return false;
            }
        }

        return true;
    }

    int32_t Run(WindowedBoot& boot,
                const planet_view::ViewOptions& options,
                const planet_view::HeightField& field,
                const geo::DrainageField& drainage,
                std::string label)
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
            .InstallInputCallbacks = false,
            .FontDirectory = PLANET_VIEW_FONT_DIR,
        };
        ImGuiModule imgui{ imguiInfo };
        input::FrameAssembler assembler{ 1024, 256 };
        InputAssemblerGuard assemblerGuard{ platform, assembler };

        ViewSettings settings{};
        settings.Overlay = static_cast<int32_t>(options.Overlay);

        if (options.Sun.has_value())
        {
            settings.SunLatitude = static_cast<float>((*options.Sun)[0]);
            settings.SunLongitude = static_cast<float>((*options.Sun)[1]);
        }

        if (options.ExposureEv.has_value())
        {
            settings.ExposureEv = static_cast<float>(*options.ExposureEv);
        }
        const planet_view::PlanetCamera::State defaultState
        {
            .TargetDirection = math::Double3(1.0, 0.3, 0.35),
            .Distance = 2.5 * k_PlanetRadius,
            .Heading = 0.0,
            .Tilt = 0.0,
        };
        const planet_view::PlanetCamera::State initialState =
            options.Camera ? planet_view::StateFromPose(*options.Camera) : defaultState;
        planet_view::PlanetCamera camera{ k_PlanetRadius, initialState };
        UiPass ui{ imgui, camera, settings, std::move(label) };
        Screenshot screenshot{ resources, swapchain, options.ScreenshotFrame };

        const color::SurfaceChoice surfaceChoice
        {
            .Format = swapchain.ImageFormat(),
            .Space = swapchain.ColorSpace(),
            .Encoding = EncodingForSwapchain(swapchain),
        };
        const color::DisplayTarget display =
            color::ResolveDisplayTarget(platform.GetActiveDisplayInfo().ColorCapabilities, surfaceChoice, color::DisplayOverrides{});

        loom::SwapchainFrameTarget target{ device, swapchain };
        const loom::FrameTargetBinding binding{ .Key = planet_view::k_Screen, .Target = target };
        loom::CollectingSink sink;

        const BuildArguments arguments
        {
            .Boot = boot,
            .Ui = ui,
            .Shot = screenshot,
            .Sink = sink,
            .Targets = std::span{ &binding, 1u },
            .Encoding = display.Encoding,
        };

        std::unique_ptr<loom::Graph> graph = BuildGraph(arguments);

        if (!graph)
        {
            return 1;
        }

        std::expected<planet_view::StarCube, std::string> stars = planet_view::StarCube::Load(resources, options.SkyCube);

        if (!stars.has_value())
        {
            std::cerr << stars.error() << '\n';
            return 1;
        }

        stars->Supply(*graph);
        planet_view::SupplyGraphImports(*graph, resources);
        planet_view::TerrainResources terrain{ resources, field, drainage, k_PlanetRadius };
        terrain.Supply(*graph);
        ui.ShowLod(terrain);
        GpuTimingTable timings{ *graph, options.GpuTimings };

        const LoopContext loop
        {
            .Boot = boot,
            .Graph = *graph,
            .Terrain = terrain,
            .Stars = *stars,
            .Camera = camera,
            .Settings = settings,
            .ImGui = imgui,
            .Assembler = assembler,
            .Ui = ui,
            .Shot = screenshot,
            .Timings = timings,
            .Display = display,
            .Options = options,
        };
        const bool ran = RunFrames(loop);
        timings.Print();

        // the graph holds the futures, so it gives the handles back before it goes
        planet_view::GraphImports imports = planet_view::GraphImportsOf(*graph);
        terrain.ReclaimFrom(*graph);
        stars->ReclaimFrom(*graph);

        // the graph waits for its own work before the screenshot flushes and the imports go
        graph.reset();
        screenshot.Flush();
        terrain.Destroy();
        stars->Destroy();
        planet_view::DestroyGraphImports(resources, imports);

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
        needs.push_back(bootstrap::NeutralNeed(bootstrap::DeviceCapability::MeshShader, bootstrap::NeedLevel::Required));
        return needs;
    }
}

int main(int argc, char** argv)
{
    foundation::process::InstallCrashReport();
    const std::vector<std::string_view> arguments(argv + 1, argv + argc);
    const std::expected<planet_view::ViewOptions, std::string> options = planet_view::ParseViewOptions(arguments);

    if (!options)
    {
        std::cerr << options.error() << '\n';
        return 2;
    }

    const std::expected<planet_view::CaptureIndex, std::string> index = planet_view::ReadCaptureIndex(options->CaptureDir);

    if (!index)
    {
        std::cerr << index.error() << '\n';
        return 1;
    }

    if (!index->LawFromCapture)
    {
        std::println("note: raw_frames.json has no elevation law; using the continuum v1 law");
    }

    const std::expected<uint32_t, std::string> frame = planet_view::PickFrame(*index, options->TimeMy);

    if (!frame)
    {
        std::cerr << frame.error() << '\n';
        return 1;
    }

    const std::expected<planet_view::HeightField, std::string> field = planet_view::ImportHeightField(*index, *frame);

    if (!field)
    {
        std::cerr << field.error() << '\n';
        return 1;
    }

    const std::string label = std::format("frame {} of {}: t = {:.4f} My, order {}", *frame, index->Frames.size(),
                                          index->Frames[*frame].TimeMy, field->Order);
    std::println("{}", label);

    const auto classifyStart = std::chrono::steady_clock::now();
    const geo::DrainageField drainage = geo::ClassifyDrainage(field->Order, field->Elevation_m, k_PlanetRadius);
    const double classifyMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - classifyStart).count();
    PrintDrainageSummary(*field, drainage, classifyMs);

    const PlatformWindowCreateInfo windowInfo
    {
        "DiamondDogs - PlanetView",
        nullptr, // the primary display
        PlatformWindowMode::Windowed,
        k_WindowWidth,
        k_WindowHeight,
        100,
        100,
        60.0f,
        PlatformWindowBehaviorFlags{ true, true, true, false, false }
    };

    const bootstrap::DeviceConfig config
    {
        .ApiVersion = rhi::ApiVersion::Latest,
        .Validation = options->Validation ? rhi::ValidationLayers::Full : rhi::ValidationLayers::None,
        .ApplicationName = "PlanetView",
    };

    const std::vector<bootstrap::Need> needs = AppNeeds();
    WindowedBoot boot;

    if (!StartWindowedBoot(boot, std::span{ argv, static_cast<size_t>(argc) }, k_Bundles, needs, config, windowInfo))
    {
        return 1;
    }

    return Run(boot, *options, *field, drainage, label);
}
