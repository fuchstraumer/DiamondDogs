#include "ArcballCamera.hpp"
#include "CommandBuffer.hpp"
#include "Compile.hpp"
#include "DeferredLoom.hpp"
#include "Device.hpp"
#include "DeviceCapability.hpp"
#include "DeviceConfig.hpp"
#include "DeviceRequirements.hpp"
#include "DisplayTarget.hpp"
#include "FoamStepper.hpp"
#include "FrameLimit.hpp"
#include "FrameTarget.hpp"
#include "GpuPyramid.hpp"
#include "GraphBuilder.hpp"
#include "ImGuiModule.hpp"
#include "LoadedBundle.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomGraph.hpp"
#include "OceanClock.hpp"
#include "OceanFrameData.hpp"
#include "OceanGraph.hpp"
#include "OceanSettings.hpp"
#include "OceanSimulation.hpp"
#include "OceanSimulationLoom.hpp"
#include "PassBuilders.hpp"
#include "PlatformSystem.hpp"
#include "RecordContext.hpp"
#include "ResourceContext.hpp"
#include "RhiSystem.hpp"
#include "ShaderBundle.hpp"
#include "ShaderLibrary.hpp"
#include "SpineNeeds.hpp"
#include "SurfaceLoom.hpp"
#include "Swapchain.hpp"
#include "SwapchainFrameTarget.hpp"
#include "TemporalLoom.hpp"
#include "WindowedBoot.hpp"
#include <imgui.h>
#include <algorithm>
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
    constexpr float k_SdrPaperWhiteNits = 200.0f;
    constexpr float k_MinLogLum = -8.0f;
    constexpr float k_MaxLogLum = 4.0f;
    constexpr loom::PassKey k_UiPass{ "Ocean.Ui" };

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
               ocean::OceanClock& _clock,
               ArcballCamera& _camera,
               ocean::OceanSettings& _settings) noexcept :
            imgui{ &imgui_module },
            clock{ &_clock },
            camera{ &_camera },
            settings{ &_settings }
        {
        }

        void Begin()
        {
            imgui->BeginFrame();
            ImGuiIO& io = ImGui::GetIO();

            if (!io.WantCaptureMouse)
            {
                if (ImGui::IsMouseDragging(ImGuiMouseButton_Left))
                {
                    const ImVec2 delta = io.MouseDelta;
                    camera->Orbit(-delta.x * 0.005f, delta.y * 0.005f);
                }

                if (std::abs(io.MouseWheel) > 0.0f)
                {
                    const float nextDistance = camera->Current.Distance * std::exp(-io.MouseWheel * 0.15f);
                    ArcballCamera::State nextState = camera->Current;
                    nextState.Distance = nextDistance;
                    camera->SetState(nextState);
                }
            }

            ImGui::Begin("OceanFft (Loom)");
            ImGui::Text("%.2f ms (%.1f FPS)", 1000.0f / std::max(io.Framerate, 1.0f), io.Framerate);
            ImGui::Text("Sim time: %.2f s", clock->Time());

            bool paused = clock->Paused();

            if (ImGui::Checkbox("Pause", &paused))
            {
                clock->SetPaused(paused);
            }

            ImGui::SliderFloat("Choppiness", &settings->Sea.Choppiness, 0.0f, 2.0f);
            ImGui::SliderFloat("Sun Elevation", &settings->Lighting.SunElevation, 0.02f, 1.5f);
            ImGui::SliderFloat("Sun Azimuth", &settings->Lighting.SunAzimuth, -3.14f, 3.14f);
            ImGui::SliderFloat("SSR Intensity", &settings->Lighting.SsrIntensity, 0.0f, 2.0f);
            ImGui::Text("Camera: dist %.1f m, pitch %.2f, yaw %.2f",
                        camera->Current.Distance,
                        camera->Current.Pitch,
                        camera->Current.Yaw);
            ImGui::End();
            rendered = false;
        }

        void End()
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
        ocean::OceanClock* clock;
        ArcballCamera* camera;
        ocean::OceanSettings* settings;
        bool rendered{ false };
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
        const auto build = [&ui](loom::RecordBuilder& pass)
        {
            pass.After(ocean_loom::CompositeDoneAnchor());
            pass.Uses(ocean_loom::k_Screen, loom::ResourceAccess::ReadWrite, loom::ImageUse::ColorTarget);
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

    void SetPerFramePassParams(loom::Graph& graph,
                               uint32_t width,
                               uint32_t height,
                               float delta_seconds,
                               const ocean::OceanSettings& settings,
                               const ocean::HostViewParameters& view_params)
    {
        const float invWidth = (width > 0u) ? (1.0f / static_cast<float>(width)) : 0.0f;
        const float invHeight = (height > 0u) ? (1.0f / static_cast<float>(height)) : 0.0f;

        ocean::HostSpecularAaParams specAaParams{};
        specAaParams.Push.Dimensions = { width, height };
        specAaParams.Push.SpecularAaStrength = settings.Surface.SpecularAaStrength;
        specAaParams.Push.Padding = 0.0f;
        graph.Set(ocean::OceanDeferredGraph::SpecularAaParamsKey(), specAaParams);

        ocean::HostHiZParams hiZParams{};
        hiZParams.Push.DstDimensions = { (width + 1u) / 2u, (height + 1u) / 2u };
        hiZParams.Push.SrcDimensions = { width, height };
        graph.Set(ocean::OceanDeferredGraph::HiZParamsKey(), hiZParams);

        ocean::HostDeferredLightingParams lightParams{};
        static_assert(sizeof(lightParams.Push.InvViewProjection) == sizeof(view_params.InvViewProjection));
        std::memcpy(lightParams.Push.InvViewProjection, &view_params.InvViewProjection, sizeof(lightParams.Push.InvViewProjection));
        lightParams.Push.Dimensions = { width, height };
        lightParams.Push.InvDimensions = math::Float2{ invWidth, invHeight };
        graph.Set(ocean::OceanDeferredGraph::DeferredLightingParamsKey(), lightParams);

        ocean::HostTaaParams taaParams{};
        taaParams.Push.Dimensions = { width, height };
        taaParams.Push.InvDimensions = math::Float2{ invWidth, invHeight };
        graph.Set(ocean::OceanTemporalGraph::TaaParamsKey(), taaParams);

        ocean::HostAutoExposureParams exposureParams{};
        exposureParams.Push.Dimensions = { width, height };
        exposureParams.Push.DeltaTime = delta_seconds;
        exposureParams.Push.AdaptationSpeed = settings.Temporal.AutoExposureSpeed;
        exposureParams.Push.MinLogLum = k_MinLogLum;
        exposureParams.Push.MaxLogLum = k_MaxLogLum;
        exposureParams.Push.CompensationEv = 0.0f;
        exposureParams.Push.Padding = 0.0f;
        graph.Set(ocean::OceanTemporalGraph::AutoExposureParamsKey(), exposureParams);

        ocean_loom::HostCompositeParams compositeParams{};
        compositeParams.display.PaperWhiteNits = k_SdrPaperWhiteNits;
        compositeParams.display.PeakNits = k_SdrPaperWhiteNits;
        compositeParams.display.BlackNits = 0.0f;
        compositeParams.display.BloomIntensity = 0.0f;
        graph.Set(ocean_loom::CompositeParamsKey(), compositeParams);
    }

    struct BuildArguments
    {
        WindowedBoot& Boot;
        UiPass& Ui;
        loom::CollectingSink& Sink;
        std::span<const loom::FrameTargetBinding> Targets;
        ocean::OceanSimulationMipChains* MipChains;
    };

    std::unique_ptr<loom::Graph> BuildGraph(const BuildArguments& arguments)
    {
        constexpr ocean::TemporalTaaMode taaMode = ocean::TemporalTaaMode::Enabled;
        constexpr ocean::TemporalAutoExposureMode autoExposureMode = ocean::TemporalAutoExposureMode::Enabled;

        loom::GraphBuilder builder{ "Ocean.Graph", "Ocean.Shaders" };
        ocean_loom::InitializeGraph(builder);
        ocean_loom::RegisterScreen(builder);
        ocean_loom::RegisterSimulation(builder, arguments.MipChains, ocean::FoamMode::On, k_FoamResolution);
        ocean_loom::RegisterEnvironment(builder);
        ocean_loom::RegisterSurface(builder, ocean::SurfaceMeshShaderMode::Enabled, ocean::SurfaceWireframeMode::Fill);
        ocean_loom::RegisterLighting(builder,
                                     ocean::DeferredSpecularAaMode::Enabled,
                                     ocean::DeferredHiZMode::Enabled,
                                     taaMode,
                                     autoExposureMode);
        ocean_loom::RegisterComposite(builder,
                                      taaMode,
                                      autoExposureMode,
                                      color::TonemapperKind::AgX,
                                      color::DisplayEncoding::SrgbNonlinear);
        RegisterUi(builder, arguments.Ui);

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
            .Timestamps = loom::PassTimestamps::Off,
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
                   ocean::OceanClock& clock,
                   ArcballCamera& camera,
                   const ocean::OceanSettings& settings,
                   int32_t frame_limit)
    {
        PlatformWindowSystem& platform = boot.Window.Platform();
        Swapchain& swapchain = *platform.GetActiveSwapchain();
        ResourceContext& resources = boot.Gpu.Resources();
        const ocean::CascadeTerms cascades = MakeCascadeTerms();
        ocean::FoamStepper foamStepper{};
        ocean::ViewHistory viewHistory{};

        auto last = std::chrono::steady_clock::now();
        int32_t submitted = 0;
        uint64_t frameNumber = 0u;
        int32_t uploadSlot = 0;

        while (!platform.ShouldWindowClose() && (frame_limit <= 0 || submitted < frame_limit))
        {
            platform.Update();
            const ConsumerTimelineValue pending{ graph.Timeline(), graph.PendingValue() };
            resources.Tick(std::span{ &pending, 1u });

            const auto now = std::chrono::steady_clock::now();
            const double rawDelta = std::chrono::duration<double>{ now - last }.count();
            last = now;
            const double clampedDelta = std::clamp(rawDelta, 0.0, 0.1);

            const ocean::ClockTick clockTick = clock.Advance(clampedDelta, static_cast<double>(settings.Sea.TimeScale));
            const math::Float2 swapExtent = swapchain.GetExtent();
            uint32_t width = static_cast<uint32_t>(std::max(1.0f, swapExtent.x));
            uint32_t height = static_cast<uint32_t>(std::max(1.0f, swapExtent.y));

            if (const std::optional<loom::TargetExtents> targetExtents = graph.ExtentsOf(ocean_loom::k_Screen);
                targetExtents.has_value() && targetExtents->Render.Width > 0 && targetExtents->Render.Height > 0)
            {
                width = static_cast<uint32_t>(targetExtents->Render.Width);
                height = static_cast<uint32_t>(targetExtents->Render.Height);
            }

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
            const ocean::HostViewParameters viewParams =
                ocean::BuildViewParameters(viewFrame, cameraFrame, clockTick.Time, settings, cascades, foamStep.View, lighting);
            const ocean::HostFrameConstants frameConstants =
                ocean::BuildFrameConstants(viewFrame, settings, lighting);
            const ocean_loom::HostQuadtreeParams quadtreeParams =
                ocean_loom::BuildQuadtreeParams(viewParams, cameraPosition, settings.Surface.Cdlod);

            ocean_loom::UpdateFrameUniforms(graph,
                                            resources,
                                            imports,
                                            uploadSlot,
                                            viewParams,
                                            frameConstants,
                                            quadtreeParams);
            ocean_loom::SetSimulationParams(graph, static_cast<float>(clockTick.Time), settings.Sea.Choppiness);
            ocean_loom::ApplyFoamStep(graph, foamStep);
            SetPerFramePassParams(graph, width, height, static_cast<float>(clampedDelta), settings, viewParams);

            ui.Begin();
            const loom::TickResult result = graph.Tick(std::chrono::duration<double>{ clampedDelta });
            ui.End();

            switch (result.Status)
            {
            case loom::TickStatus::Submitted:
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

    int32_t Run(WindowedBoot& boot, const std::filesystem::path& asset_folder, int32_t frame_limit)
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
        UiPass ui{ imgui, clock, camera, settings };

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

        loom::SwapchainFrameTarget target{ device, swapchain };
        const loom::FrameTargetBinding binding{ .Key = ocean_loom::k_Screen, .Target = target };
        loom::CollectingSink sink;

        const BuildArguments arguments
        {
            .Boot = boot,
            .Ui = ui,
            .Sink = sink,
            .Targets = std::span{ &binding, 1u },
            .MipChains = &mipChains,
        };

        std::unique_ptr<loom::Graph> graph = BuildGraph(arguments);

        if (!graph)
        {
            return 1;
        }

        ocean_loom::GraphImports imports = ocean_loom::SupplyGraphImports(*graph, resources, asset_folder);

        const bool ran = RunFrames(boot, *graph, imports, ui, clock, camera, settings, frame_limit);

        // the graph waits for its own work before imports, ImGui, mipChains and the target go
        graph.reset();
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
        needs.push_back(bootstrap::NeutralNeed(bootstrap::DeviceCapability::MeshShader, bootstrap::NeedLevel::Wanted));
        return needs;
    }
}

int main(int argc, char* argv[])
{
    const PlatformWindowCreateInfo windowInfo
    {
        "DiamondDogs - OceanFft (Loom)",
        nullptr, // the primary display
        PlatformWindowMode::Windowed,
        1600,
        900,
        100,
        100,
        60.0f,
        PlatformWindowBehaviorFlags{ true, true, true, false, false }
    };

    const bootstrap::DeviceConfig config
    {
        .ApiVersion = rhi::ApiVersion::Latest,
        .Validation = rhi::ValidationLayers::Full,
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

    return Run(boot, assetFolder, ParseFrameLimit(argc, argv));
}
