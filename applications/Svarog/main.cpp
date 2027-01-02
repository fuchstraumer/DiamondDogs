#include "BootResult.hpp"
#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "ContentStage.hpp"
#include "CoreStage.hpp"
#include "Device.hpp"
#include "DeviceCapability.hpp"
#include "DeviceConfig.hpp"
#include "DeviceFilter.hpp"
#include "DeviceRequirements.hpp"
#include "DeviceStage.hpp"
#include "DisplayTarget.hpp"
#include "FramePlan.hpp"
#include "FrameTarget.hpp"
#include "GpuStage.hpp"
#include "GraphBuilder.hpp"
#include "ImGuiLoomRenderer.hpp"
#include "ImGuiModule.hpp"
#include "InputFrame.hpp"
#include "LaunchStage.hpp"
#include "LoadedBundle.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomGraph.hpp"
#include "ModuleDescriptor.hpp"
#include "PlatformSystem.hpp"
#include "PlatformTypes.hpp"
#include "ResourceContext.hpp"
#include "RhiFlags.hpp"
#include "RhiSystem.hpp"
#include "ShaderBundle.hpp"
#include "SpineNeeds.hpp"
#include "SvarogApp.hpp"
#include "SvarogGraph.hpp"
#include "SvarogMeshes.hpp"
#include "Swapchain.hpp"
#include "SwapchainFrameTarget.hpp"
#include "UiTheme.hpp"
#include "WindowStage.hpp"
#include "process/CrashReport.hpp"
#include "timing/FrameLimiter.hpp"
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace
{
    constexpr int32_t k_FrameSlots = 2;
    constexpr double k_SettleSeconds = 0.1;
    constexpr int64_t k_TimeoutNs = 5'000'000'000;
    constexpr double k_MaxFps = 120.0;

    constexpr bootstrap::BundleRequest k_Bundles[]
    {
        bootstrap::BundleRequest
        {
            .FileName = "Svarog.ldmanifest",
            .BuildTreePath = SVAROG_MANIFEST,
            .Profile = rhi::k_SpirvProfileName,
        },
    };

    struct SvarogBoot
    {
        bootstrap::LaunchStage Launch;
        bootstrap::CoreStage Core;
        bootstrap::ContentStage Content;
        bootstrap::WindowStage Window;
        bootstrap::DeviceStage Device;
        bootstrap::GpuStage Gpu;
    };

    [[nodiscard]] bool ReportBoot(const bootstrap::BootResult& result);
    [[nodiscard]] std::vector<bootstrap::Need> AppNeeds();
    [[nodiscard]] color::DisplayEncoding EncodingOf(const Swapchain& swapchain) noexcept;
    void PrintDiagnostics(const loom::CollectingSink& sink);
    [[nodiscard]] bool StartSvarogBoot(SvarogBoot& boot,
                                       std::span<char* const> arguments,
                                       const bootstrap::DeviceConfig& config,
                                       const PlatformWindowCreateInfo& window_info);
    [[nodiscard]] std::optional<svarog::SvarogOptions> ParseOptions(int argc, char* argv[]);
    [[nodiscard]] std::unique_ptr<loom::Graph> BuildGraph(SvarogBoot& boot,
                                                          const loom::CompileInputs& inputs,
                                                          loom::SwapchainFrameTarget& target,
                                                          const svarog::SceneGeometry& geometry,
                                                          color::DisplayEncoding encoding,
                                                          loom::CollectingSink& sink);
    [[nodiscard]] int32_t RunSvarog(SvarogBoot& boot, const svarog::SvarogOptions& options);

    struct InputAssemblerGuard
    {
        PlatformWindowSystem& Platform;

        InputAssemblerGuard(PlatformWindowSystem& _platform, input::FrameAssembler& assembler) :
            Platform{ _platform }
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
} // namespace

int main(int argc, char* argv[])
{
    foundation::process::InstallCrashReport();
    const std::optional<svarog::SvarogOptions> options = ParseOptions(argc, argv);

    if (!options.has_value())
    {
        return 2;
    }

    const PlatformWindowCreateInfo windowInfo
    {
        "DiamondDogs - Svarog",
        nullptr,
        PlatformWindowMode::Windowed,
        1600,
        960,
        100,
        100,
        60.0f,
        PlatformWindowBehaviorFlags{ true, true, true, false, false },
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
        .ApplicationName = "Svarog",
    };

    SvarogBoot boot;

    if (!StartSvarogBoot(boot, std::span{ argv, static_cast<size_t>(argc) }, config, windowInfo))
    {
        return 1;
    }

    return RunSvarog(boot, *options);
}

namespace
{
    bool ReportBoot(const bootstrap::BootResult& result)
    {
        if (!result.Succeeded())
        {
            std::cerr << bootstrap::FormatFailure(result) << "\n";
        }

        return result.Succeeded();
    }

    std::vector<bootstrap::Need> AppNeeds()
    {
        std::vector<bootstrap::Need> needs;
        needs.append_range(bootstrap::ShaderObjectNeeds());
        needs.push_back(bootstrap::NeutralNeed(bootstrap::DeviceCapability::DrawIndirectCount,
                                               bootstrap::NeedLevel::Required));
        needs.push_back(bootstrap::Need
        {
            .Name = imgui_loom::k_DrawIndirectFirstInstanceFeature,
            .Kind = bootstrap::NeedKind::DeviceFeature,
            .Level = bootstrap::NeedLevel::Required,
        });
        return needs;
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

    void PrintDiagnostics(const loom::CollectingSink& sink)
    {
        for (const loom::Diagnostic& diagnostic : sink.Diagnostics())
        {
            std::cerr << std::format("{} {}: {} (pass '{}', resource '{}', binding '{}')\n",
                                     loom::ToString(diagnostic.Code),
                                     loom::ToString(diagnostic.Severity),
                                     loom::SummaryOf(diagnostic.Code),
                                     diagnostic.Pass.Name,
                                     diagnostic.Resource.Name,
                                     diagnostic.Binding);
        }
    }

    bool StartSvarogBoot(SvarogBoot& boot,
                         std::span<char* const> arguments,
                         const bootstrap::DeviceConfig& config,
                         const PlatformWindowCreateInfo& window_info)
    {
        if (!ReportBoot(boot.Launch.Start(arguments,
                                          std::span<const bootstrap::ModuleDescriptor>{},
                                          bootstrap::Stage::Gpu)))
        {
            return false;
        }

        if (!ReportBoot(boot.Core.Start(boot.Launch)))
        {
            return false;
        }

        if (!ReportBoot(boot.Content.Start(boot.Core, std::span{ k_Bundles })))
        {
            return false;
        }

        if (!ReportBoot(boot.Window.Start(boot.Content, window_info)))
        {
            return false;
        }

        std::vector<bootstrap::Need> needs = bootstrap::SpineNeeds(boot.Window);
        needs.append_range(AppNeeds());
        const bootstrap::DeviceRequirements requirements =
            bootstrap::GatherDeviceRequirements(boot.Content, needs);

        if (!ReportBoot(boot.Device.Start(boot.Content, requirements, config, boot.Window)))
        {
            return false;
        }

        return ReportBoot(boot.Gpu.Start(boot.Device, boot.Window));
    }

    std::optional<svarog::SvarogOptions> ParseOptions(int argc, char* argv[])
    {
        constexpr std::string_view k_Project{ "--project=" };
        constexpr std::string_view k_ToolPort{ "--tool-port=" };
        constexpr std::string_view k_PaperWhite{ "--paper-white=" };
        constexpr std::string_view k_Frames{ "--frames=" };
        constexpr std::string_view k_Theme{ "--theme=" };

        svarog::SvarogOptions options{};

        for (int index = 1; index < argc; ++index)
        {
            const std::string_view arg{ argv[index] };

            if (arg.starts_with(k_Project))
            {
                options.ProjectDir = arg.substr(k_Project.size());
            }
            else if (arg.starts_with(k_ToolPort))
            {
                const std::string_view text = arg.substr(k_ToolPort.size());
                int32_t port = 0;
                const std::from_chars_result parsed =
                    std::from_chars(text.data(), text.data() + text.size(), port);

                if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || port < 0)
                {
                    std::cerr << "Svarog: --tool-port= expects a non-negative integer\n";
                    return std::nullopt;
                }

                options.ToolPort = port;
            }
            else if (arg.starts_with(k_PaperWhite))
            {
                const std::string_view text = arg.substr(k_PaperWhite.size());
                float nits = 0.0f;
                const std::from_chars_result parsed =
                    std::from_chars(text.data(), text.data() + text.size(), nits);

                if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || nits <= 0.0f)
                {
                    std::cerr << "Svarog: --paper-white= expects a positive number\n";
                    return std::nullopt;
                }

                options.PaperWhiteNits = nits;
            }
            else if (arg.starts_with(k_Frames))
            {
                const std::string_view text = arg.substr(k_Frames.size());
                int32_t limit = 0;
                const std::from_chars_result parsed =
                    std::from_chars(text.data(), text.data() + text.size(), limit);

                if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || limit < 0)
                {
                    std::cerr << "Svarog: --frames= expects a non-negative integer\n";
                    return std::nullopt;
                }

                options.FrameLimit = limit;
            }
            else if (arg.starts_with(k_Theme))
            {
                const std::optional<dd::ui::ThemeName> theme = dd::ui::ParseThemeName(arg.substr(k_Theme.size()));

                if (!theme.has_value())
                {
                    std::cerr << "Svarog: --theme= expects slate, deep-space, fjord or gilded-ink\n";
                    return std::nullopt;
                }

                options.Theme = *theme;
            }
        }

        return options;
    }

    std::unique_ptr<loom::Graph> BuildGraph(SvarogBoot& boot,
                                            const loom::CompileInputs& inputs,
                                            loom::SwapchainFrameTarget& target,
                                            const svarog::SceneGeometry& geometry,
                                            color::DisplayEncoding encoding,
                                            loom::CollectingSink& sink)
    {
        loom::GraphBuilder builder{ "Svarog.Graph", "Svarog.Shaders" };
        svarog::DeclareSvarogGraph(builder, geometry, encoding);

        std::optional<loom::CompiledGraph> compiled = loom::Compile(builder, inputs, sink);

        if (!compiled.has_value())
        {
            std::cerr << "Svarog: Compile failed\n";
            PrintDiagnostics(sink);
            return nullptr;
        }

        const loom::FrameTargetBinding binding{ .Key = svarog::k_Screen, .Target = target };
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
            std::cerr << std::format("Svarog: Realize refused the graph: {}\n",
                                     loom::ToString(realized.error()));
            return nullptr;
        }

        return std::move(*realized);
    }

    int32_t RunSvarog(SvarogBoot& boot, const svarog::SvarogOptions& options)
    {
        PlatformWindowSystem& platform = boot.Window.Platform();
        ResourceContext& resources = boot.Gpu.Resources();
        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        Swapchain* swapchain = platform.GetActiveSwapchain();

        if (swapchain == nullptr)
        {
            std::cerr << "Svarog: active swapchain is null\n";
            return 1;
        }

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
            .Format = swapchain->ImageFormat(),
            .Space = swapchain->ColorSpace(),
            .Encoding = EncodingOf(*swapchain),
        };
        const color::DisplayTarget display = color::ResolveDisplayTarget(
            platform.GetActiveDisplayInfo().ColorCapabilities,
            surface,
            color::DisplayOverrides{ .PaperWhiteNits = options.PaperWhiteNits });

        ImGuiModuleCreateInfo imguiInfo{};
        imguiInfo.PlatformWindowHandle = platform.GetWindowHandle();
        imguiInfo.InstallInputCallbacks = false;
        imguiInfo.FontDirectory = SVAROG_FONT_DIR;
        imguiInfo.Renderer = ImGuiRenderer::Loom;
        ImGuiModule imgui{ imguiInfo };

        loom::SwapchainFrameTarget target{ device, *swapchain };
        loom::CollectingSink sink;
        const svarog::SceneGeometry geometry = svarog::BuildSceneGeometry();
        std::unique_ptr<loom::Graph> graph =
            BuildGraph(boot, compileInputs, target, geometry, display.Encoding, sink);

        if (!graph)
        {
            return 1;
        }

        svarog::SupplySvarogGraph(*graph, resources, geometry, display);
        imgui_loom::Renderer renderer{ resources, device, svarog::k_UiPass, 0 };
        renderer.Attach(*graph);

        input::FrameAssembler inputAssembler{ 1024, 256 };
        InputAssemblerGuard assemblerGuard{ platform, inputAssembler };

        svarog::SvarogApp app{ options, imgui.Fonts(), geometry };

        if (!app.Initialize())
        {
            const svarog::SceneResources sceneResources = svarog::SceneResourcesOf(*graph);
            graph.reset();
            svarog::DestroySceneResources(resources, sceneResources);
            return 1;
        }

        foundation::FrameLimiter limiter{ k_MaxFps };
        auto lastTime = std::chrono::steady_clock::now();
        int32_t submittedFrames = 0;
        bool succeeded = true;
        // input and time collect until a pass can use them, so a skipped pass loses no wheel tick or key press
        bool inputConsumed = true;
        double unusedSeconds = 0.0;

        while (!platform.ShouldWindowClose() && (options.FrameLimit == 0 || submittedFrames < options.FrameLimit))
        {
            const auto now = std::chrono::steady_clock::now();
            const std::chrono::duration<double> delta = now - lastTime;
            lastTime = now;

            unusedSeconds += delta.count();

            if (inputConsumed)
            {
                inputAssembler.StartFrame();
            }

            platform.Update();
            inputConsumed = renderer.ReadyForFrame(*graph);

            if (inputConsumed)
            {
                const input::InputFrame& inputFrame = inputAssembler.FinishFrame();
                imgui.FeedInput(inputFrame);
                imgui.BeginFrame();
                app.Tick(inputFrame, static_cast<float>(unusedSeconds));
                unusedSeconds = 0.0;
                (void)renderer.Update(*graph, imgui.EndFrame());
                svarog::WriteScene(*graph, geometry, app.Scene());
            }

            renderer.BeforeTick(*graph);
            const loom::TickResult result = graph->Tick(delta);
            renderer.AfterTick(*graph);

            const ConsumerTimelineValue timeline
            {
                graph->Timeline(),
                result.Status == loom::TickStatus::Submitted ? graph->PendingValue()
                                                             : graph->LastSubmit().Value,
            };
            resources.Tick(std::span{ &timeline, 1u });

            switch (result.Status)
            {
            case loom::TickStatus::Submitted:
                ++submittedFrames;
                break;
            case loom::TickStatus::NoFrameSlot:
                if (!graph->WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs)))
                {
                    std::cerr << "Svarog: no frame slot\n" << graph->ExplainLastTick();
                    succeeded = false;
                }

                break;
            case loom::TickStatus::Failed:
            case loom::TickStatus::Invalid:
                std::cerr << "Svarog: Tick failed\n" << graph->ExplainLastTick();
                succeeded = false;
                break;
            default:
                break;
            }

            if (!succeeded)
            {
                break;
            }

            limiter.WaitNextFrame();
        }

        device.WaitDeviceIdle();
        const ConsumerTimelineValue drainTimeline
        {
            graph->Timeline(),
            graph->LastSubmit().Value,
        };
        resources.Tick(std::span{ &drainTimeline, 1u });

        app.Shutdown();
        const svarog::SceneResources sceneResources = svarog::SceneResourcesOf(*graph);
        graph.reset();
        svarog::DestroySceneResources(resources, sceneResources);

        if (sink.ErrorCount() > 0)
        {
            PrintDiagnostics(sink);
            succeeded = false;
        }

        return succeeded ? 0 : 1;
    }
} // namespace
