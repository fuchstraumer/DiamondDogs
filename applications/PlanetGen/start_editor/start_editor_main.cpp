#include "StartEditorUi.hpp"
#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "Device.hpp"
#include "DeviceConfig.hpp"
#include "DeviceRequirements.hpp"
#include "DeviceStage.hpp"
#include "FrameCapture.hpp"
#include "FrameTarget.hpp"
#include "GraphBuilder.hpp"
#include "ImGuiLoomRenderer.hpp"
#include "ImGuiModule.hpp"
#include "LoadedBundle.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomGraph.hpp"
#include "PassBuilders.hpp"
#include "PlatformSystem.hpp"
#include "PlatformTypes.hpp"
#include "RecordContext.hpp"
#include "ResourceContext.hpp"
#include "RhiSystem.hpp"
#include "ShaderProgram.hpp"
#include "Swapchain.hpp"
#include "SwapchainFrameTarget.hpp"
#include "UiTickPolicy.hpp"
#include "WindowedBoot.hpp"
#include "cli/CommandLine.hpp"
#include "process/CrashReport.hpp"
#include "utility/Delegate.hpp"
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>

namespace
{
    constexpr loom::FrameTargetKey k_Screen{ "PlanetStartEditor.Screen" };
    constexpr loom::ResourceKey<loom::Image> k_Ui{ "PlanetStartEditor.Ui" };
    constexpr loom::PassKey k_DrawPass{ "PlanetStartEditor.Draw" };
    constexpr loom::PassKey k_CompositePass{ "PlanetStartEditor.Composite" };
    constexpr loom::PassKey k_CapturePass{ "PlanetStartEditor.Capture" };
    constexpr int32_t k_FrameSlots = 2;
    constexpr double k_SettleSeconds = 0.1;
    constexpr int64_t k_TimeoutNs = 5'000'000'000;
    constexpr std::array<float, 4> k_ClearColor{ 11.0f / 255.0f, 13.0f / 255.0f, 16.0f / 255.0f, 1.0f };

    constexpr bootstrap::BundleRequest k_Bundles[]
    {
        bootstrap::BundleRequest
        {
            .FileName = "ShaderLibrary.ldmanifest",
            .BuildTreePath = PLANET_START_EDITOR_MANIFEST,
            .Profile = rhi::k_SpirvProfileName,
        },
    };

    const bootstrap::Need k_Needs[]
    {
        bootstrap::Need
        {
            .Name = rhi::k_ShaderObjectFeature,
            .Kind = bootstrap::NeedKind::DeviceFeature,
            .Level = bootstrap::NeedLevel::Required,
        },
        bootstrap::NeutralNeed(bootstrap::DeviceCapability::DrawIndirectCount, bootstrap::NeedLevel::Required),
        bootstrap::Need
        {
            .Name = imgui_loom::k_DrawIndirectFirstInstanceFeature,
            .Kind = bootstrap::NeedKind::DeviceFeature,
            .Level = bootstrap::NeedLevel::Required,
        },
    };

    struct EditorCliOptions
    {
        int32_t FrameLimit{ -1 };
        int32_t CaptureFrame{ -1 };
        std::filesystem::path CaptureDir{ "build/planetgen_captures/start_editor" };
        rhi::ValidationLayers Validation{ rhi::ValidationLayers::None };
        std::filesystem::path CaptureRoot{ "build/planetgen_captures/start_editor" };
    };

    struct ScreenCapture
    {
        capture::FrameCapture& Capture;
        const Swapchain& TargetSwapchain;
        bool Armed{ false };
        bool Recorded{ false };

        void record(loom::RecordContext& context)
        {
            if (!Armed)
            {
                return;
            }

            Armed = false;
            const std::optional<loom::AcquiredTarget> acquired = context.TargetOf(k_Screen);

            if (!acquired.has_value())
            {
                return;
            }

            capture::CaptureEncoding encoding = capture::CaptureEncoding::sRGB;

            if (TargetSwapchain.ColorSpace() == ColorSpace::Extended_sRGB_Linear)
            {
                encoding = capture::CaptureEncoding::LinearExtendedSRGB;
            }
            else if (TargetSwapchain.ColorSpace() == ColorSpace::HDR10_ST2084)
            {
                encoding = capture::CaptureEncoding::HDR10_PQ;
            }

            capture::CaptureSource source{};
            source.Image = acquired->Image;
            source.Width = static_cast<uint32_t>(acquired->Extent.Width);
            source.Height = static_cast<uint32_t>(acquired->Extent.Height);
            source.Format = TargetSwapchain.ImageFormat();
            source.Encoding = encoding;
            source.CurrentLayout = rhi::ImageLayout::TransferSource;
            source.SrcStages = rhi::PipelineStage::Copy;
            source.SrcAccess = rhi::Access::None;
            source.FinalLayout = rhi::ImageLayout::TransferSource;
            source.DstStages = rhi::PipelineStage::Copy;
            source.DstAccess = rhi::Access::None;
            Recorded = Capture.RecordCopy(context.CommandBuffer(), 0u, source, "start_editor_frame");
        }
    };

    [[nodiscard]] bool ParseEditorCli(std::span<char* const> arguments, EditorCliOptions& out_options);
    [[nodiscard]] std::unique_ptr<loom::Graph> BuildEditorGraph(WindowedBoot& boot,
                                                                loom::SwapchainFrameTarget& target,
                                                                ScreenCapture& screen_capture,
                                                                loom::CollectingSink& sink);
}

int main(int argc, char** argv)
{
    foundation::process::InstallCrashReport();
    const std::span<char* const> arguments{ argv, static_cast<size_t>(argc) };

    EditorCliOptions cli{};

    if (!ParseEditorCli(arguments, cli))
    {
        return 1;
    }

    const PlatformWindowCreateInfo windowInfo
    {
        "DiamondDogs - Planet Start Editor",
        nullptr,
        PlatformWindowMode::Windowed,
        1600,
        940,
        80,
        60,
        60.0f,
        PlatformWindowBehaviorFlags{ true, true, true, false, false },
    };
    const bootstrap::DeviceConfig deviceConfig
    {
        .ApiVersion = rhi::ApiVersion::Latest,
        .Validation = cli.Validation,
        .ApplicationName = "PlanetStartEditor",
    };

    WindowedBoot boot;

    if (!StartWindowedBoot(boot, arguments, k_Bundles, k_Needs, deviceConfig, windowInfo))
    {
        return 1;
    }

    const rhi::Device& device = *boot.Device.Rhi().GetDevice();
    PlatformWindowSystem& platform = boot.Window.Platform();
    ResourceContext& resources = boot.Gpu.Resources();

    // ImGuiLoomRenderer writes sRGB-encoded RGBA8 directly; use an 8-bit UNORM sRGB_Nonlinear swapchain
    // so HDR displays do not apply a second sRGB transfer to the UI tokens.
    if (const Swapchain* activeSc = platform.GetActiveSwapchain();
        activeSc != nullptr && activeSc->ColorSpace() != ColorSpace::sRGB_Nonlinear)
    {
        const std::vector<SurfaceFormatPair> pairs =
            platform.QuerySurfaceFormats(boot.Device.Rhi().GetInstance(), boot.Device.Rhi().GetDevice());
        std::optional<SurfaceFormatPair> chosen;

        for (const SurfaceFormatPair& pair : pairs)
        {
            if (pair.Space == ColorSpace::sRGB_Nonlinear
                && pair.Format.DataType == ImageDataType::UNorm
                && (pair.Format.ComponentFormat == ImageComponentFormats::BGRA8
                    || pair.Format.ComponentFormat == ImageComponentFormats::RGBA8))
            {
                chosen = pair;

                if (pair.Format.ComponentFormat == ImageComponentFormats::BGRA8)
                {
                    break;
                }
            }
        }

        if (chosen.has_value())
        {
            platform.DestroySwapchain();
            platform.CreateSwapchainWithSurfaceFormat(boot.Device.Rhi().GetInstance(),
                                                      boot.Device.Rhi().GetDevice(),
                                                      *chosen);
        }
    }

    const ImGuiModuleCreateInfo imguiInfo
    {
        .PlatformWindowHandle = platform.GetWindowHandle(),
        .Instance = nullptr,
        .Device = nullptr,
        .VulkanApiVersion = 0u,
        .MinImageCount = 0u,
        .ImageCount = 0u,
        .ColorFormat = ImageFormat{},
        .InstallInputCallbacks = true,
        .FontDirectory = PLANET_START_EDITOR_FONT_DIR,
        .IniFilePath = "planet_start_editor_imgui.ini",
        .Renderer = ImGuiRenderer::Loom,
    };
    ImGuiModule imgui(imguiInfo);

    Swapchain& swapchain = *platform.GetActiveSwapchain();
    capture::FrameCapture frameCapture{ resources, 1u, cli.CaptureDir, 1u };
    ScreenCapture screenCapture{ .Capture = frameCapture, .TargetSwapchain = swapchain };

    {
        loom::SwapchainFrameTarget frameTarget{ device, swapchain };
        loom::CollectingSink sink;
        std::unique_ptr<loom::Graph> graph = BuildEditorGraph(boot, frameTarget, screenCapture, sink);

        if (graph == nullptr)
        {
            return 1;
        }

        auto renderer = std::make_unique<imgui_loom::Renderer>(resources, device, k_DrawPass);
        renderer->Attach(*graph);
        imgui_loom::SetCompositeBackground(*graph, k_ClearColor);

        const std::filesystem::path exeDir = std::filesystem::weakly_canonical(std::filesystem::path{ argv[0] }).parent_path();
        const std::filesystem::path continuumExe = exeDir / "PlanetContinuumSphere.exe";
        planet::start_editor::StartEditorUi editorUi(imgui.Fonts(), continuumExe, cli.CaptureRoot);

        int32_t submitted = 0;
        int32_t uiFrames = 0;
        auto lastTick = std::chrono::steady_clock::now();

        while (!platform.ShouldWindowClose() && (cli.FrameLimit < 0 || submitted < cli.FrameLimit))
        {
            platform.Update();
            const ConsumerTimelineValue pending{ graph->Timeline(), graph->PendingValue() };
            resources.Tick(std::span{ &pending, 1u });

            if (renderer->ReadyForFrame(*graph))
            {
                imgui.BeginFrame();
                editorUi.Draw();
                ImDrawData& drawData = imgui.EndFrame();
                uiFrames += renderer->Update(*graph, drawData) ? 1 : 0;
            }

            renderer->BeforeTick(*graph);
            screenCapture.Armed = (cli.CaptureFrame >= 0 && submitted == cli.CaptureFrame);
            const auto now = std::chrono::steady_clock::now();
            const loom::TickResult result = graph->Tick(std::chrono::duration<double>{ now - lastTick });
            lastTick = now;
            renderer->AfterTick(*graph);

            if (result.Status == loom::TickStatus::NoFrameSlot)
            {
                if (!graph->WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs)))
                {
                    std::cerr << "PlanetStartEditor: timed out waiting for frame slot\n";
                    break;
                }
            }
            else if (result.Status == loom::TickStatus::Failed || result.Status == loom::TickStatus::Invalid)
            {
                std::cerr << "PlanetStartEditor: graph tick failed:\n" << graph->ExplainLastTick() << "\n";
                break;
            }

            if (result.Status == loom::TickStatus::Submitted)
            {
                ++submitted;
            }
        }

        const imgui_loom::TextureCounts& counts = renderer->Counts();
        std::cout << std::format("[PlanetStartEditor] submitted={} uiFrames={} tex(create={}, update={}, rects={}, destroy={}, growths={})\n",
                                 submitted, uiFrames, counts.Creates, counts.Updates, counts.UpdateRects, counts.Destroys, counts.SetGrowths);

        device.WaitDeviceIdle();
        renderer.reset();
        graph.reset();
    }

    frameCapture.Flush();

    if (cli.CaptureFrame >= 0)
    {
        std::cout << std::format("[PlanetStartEditor] capture recorded={} written={} failed={}\n",
                                 screenCapture.Recorded, frameCapture.WrittenCount(), frameCapture.FailedCount());
    }

    return 0;
}

namespace
{
    bool ParseEditorCli(std::span<char* const> arguments, EditorCliOptions& out_options)
    {
        using foundation::cli::CliCode;
        using foundation::cli::CliResult;
        using foundation::cli::CommandLine;
        using foundation::cli::FlagSet;
        using foundation::cli::NamedValue;

        constexpr std::array<NamedValue<rhi::ValidationLayers>, 2> k_ValidationChoices
        {
            NamedValue<rhi::ValidationLayers>{ "none", rhi::ValidationLayers::None },
            NamedValue<rhi::ValidationLayers>{ "full", rhi::ValidationLayers::Full },
        };

        CommandLine cmd(arguments);
        FlagSet flags("PlanetStartEditor");
        flags
            .Value("frames", out_options.FrameLimit, "N", "Exit after N frames (for unattended checks).")
            .Value("capture-frame", out_options.CaptureFrame, "N", "Write frame N to start_editor_frame.png.")
            .Value("capture-dir", out_options.CaptureDir, "dir", "Directory for --capture-frame PNG output.")
            .Value("capture-root", out_options.CaptureRoot, "dir", "Directory for tectonics runs launched from the editor.")
            .Choice("validation", out_options.Validation, std::span<const NamedValue<rhi::ValidationLayers>>{ k_ValidationChoices }, "Vulkan validation level.");

        const CliResult claimRes = cmd.Claim(flags);

        if (!claimRes.Succeeded())
        {
            std::cerr << std::format("PlanetStartEditor: {}: {}\n", claimRes.Flag, claimRes.Detail);
            return false;
        }

        const CliResult finishRes = cmd.Finish();

        if (finishRes.Code == CliCode::HelpRequested)
        {
            std::cout << cmd.Usage();
            return false;
        }

        if (!finishRes.Succeeded())
        {
            std::cerr << std::format("PlanetStartEditor: {}: {}\n", finishRes.Flag, finishRes.Detail);
            return false;
        }

        return true;
    }

    std::unique_ptr<loom::Graph> BuildEditorGraph(WindowedBoot& boot,
                                                  loom::SwapchainFrameTarget& target,
                                                  ScreenCapture& screen_capture,
                                                  loom::CollectingSink& sink)
    {
        loom::GraphBuilder builder{ "PlanetStartEditor.Graph", "PlanetStartEditor.Shaders" };
        builder.Import(k_Screen);
        builder.Output(loom::OutputDeclaration{ .Target = k_Screen, .OnSkip = loom::OutputFallback::KeepLast() });
        builder.Declare(loom::ImageDeclaration
        {
            .Key = k_Ui,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Format = lodestone::TextureFormat::RGBA8Unorm,
            .Extent = loom::ExtentSource::OfTarget(k_Screen, 1.0f),
            .Mips = loom::MipSource::One(),
            .Layers = loom::LayerSource::Fixed(1),
            .Cpu = loom::CpuAccess::None,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid,
        });

        imgui_loom::AddDrawPass(builder, imgui_loom::DrawPassInfo
        {
            .Pass = k_DrawPass,
            .Target = k_Ui,
            .Policy = loom::RunPolicy::OnTrigger,
        });
        imgui_loom::AddCompositePass(builder, imgui_loom::CompositePassInfo
        {
            .Pass = k_CompositePass,
            .Ui = k_Ui,
            .Screen = k_Screen,
        });

        const auto capturePass = [&screen_capture](loom::RecordBuilder& pass)
        {
            pass.Uses(k_Screen, loom::ResourceAccess::Read, loom::ImageUse::TransferSource);
            pass.Record(Delegate<void(loom::RecordContext&)>::Create<ScreenCapture, &ScreenCapture::record>(&screen_capture));
        };
        builder.AddRecord(k_CapturePass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, capturePass);

        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        const bootstrap::DeviceFilter filter = boot.Device.Filter();
        const loom::CompileInputs inputs
        {
            .Bundle = boot.Content.Bundles().front().Bundle,
            .Supports = filter.Supports,
            .SupportsUser = filter.User,
            .ShaderLimits = loom::ShaderLimitsOf(device),
            .Limits = loom::LayoutLimitsOf(device),
            .Capabilities = filter.Capabilities,
            .ForcedPaths = {},
        };

        std::optional<loom::CompiledGraph> compiled = loom::Compile(builder, inputs, sink);

        if (!compiled.has_value())
        {
            for (const loom::Diagnostic& diagnostic : sink.Diagnostics())
            {
                std::cerr << std::format("{}: {} (pass '{}', resource '{}')\n",
                                         loom::ToString(diagnostic.Code),
                                         loom::SummaryOf(diagnostic.Code),
                                         diagnostic.Pass.Name,
                                         diagnostic.Resource.Name);
            }

            return nullptr;
        }

        const loom::FrameTargetBinding binding{ .Key = k_Screen, .Target = target };
        const loom::RealizeInputs realizeInputs
        {
            .Resources = boot.Gpu.Resources(),
            .Device = device,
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
            std::cerr << std::format("PlanetStartEditor: Realize failed: {}\n", loom::ToString(realized.error()));
            return nullptr;
        }

        return std::move(*realized);
    }
}
