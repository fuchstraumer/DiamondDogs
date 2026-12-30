#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "Device.hpp"
#include "DeviceCapability.hpp"
#include "DeviceConfig.hpp"
#include "DeviceFilter.hpp"
#include "DeviceRequirements.hpp"
#include "DisplayTarget.hpp"
#include "GpuBatch.hpp"
#include "GraphBuilder.hpp"
#include "ImGuiLoomRenderer.hpp"
#include "ImGuiModule.hpp"
#include "KindRegistry.hpp"
#include "LabApp.hpp"
#include "LabBoot.hpp"
#include "LabGraph.hpp"
#include "LoadedBundle.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomGraph.hpp"
#include "NoiseKinds.hpp"
#include "PassBuilders.hpp"
#include "PlatformSystem.hpp"
#include "PlatformTypes.hpp"
#include "PreviewAtlas.hpp"
#include "RecordContext.hpp"
#include "ResourceContext.hpp"
#include "RhiSystem.hpp"
#include "ScreenCapture.hpp"
#include "SpineNeeds.hpp"
#include "Swapchain.hpp"
#include "SwapchainFrameTarget.hpp"
#include "io/UserFolders.hpp"
#include "process/CrashReport.hpp"
#include "utility/Delegate.hpp"
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <format>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// NoiseLab (README.md): interactive noise graph editor with live per-node previews.
// --frames=N ends after N frames. --capture=<stem> writes captures/<stem>.png once previews settle.
// --paper-white=<nits> sets UI white (80 matches theme sRGB in captures). --extent=<x> sets grid extent (> 0).
// --select=<title>, --add=<kind>, --menu configure initial capture state. --edits=N runs N random edits then undoes.
// --file=<path> opens a graph. --save=<path> writes it when the run ends. --recovery=<folder> keeps unsaved work there.
namespace
{
    constexpr int32_t k_FrameSlots = 2;
    constexpr double k_SettleSeconds = 0.1;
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

    [[nodiscard]] std::optional<noise_lab::LabOptions> ParseOptions(int argc, char* argv[]);
    [[nodiscard]] color::DisplayEncoding EncodingOf(const Swapchain& swapchain) noexcept;
    [[nodiscard]] std::vector<bootstrap::Need> AppNeeds();
    void PrintDiagnostics(const loom::CollectingSink& sink);

    std::unique_ptr<loom::Graph> BuildGraph(noise_lab::LabBoot& boot, const loom::CompileInputs& inputs,
                                            loom::SwapchainFrameTarget& target, noise_lab::ScreenCapture& screen_capture,
                                            color::DisplayEncoding encoding, loom::CollectingSink& sink)
    {
        loom::GraphBuilder builder{ "NoiseLab.Graph", "NoiseLab.Shaders" };
        noise_lab::DeclareLabGraph(builder, encoding);

        const auto capturePass = [&screen_capture](loom::RecordBuilder& pass)
        {
            pass.Uses(noise_lab::k_Screen, loom::ResourceAccess::Read, loom::ImageUse::TransferSource);
            pass.Record(Delegate<void(loom::RecordContext&)>::Create<noise_lab::ScreenCapture,
                                                                     &noise_lab::ScreenCapture::Record>(&screen_capture));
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

    int32_t RunLab(noise_lab::LabBoot& boot, const noise_lab::LabOptions& options)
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
            platform.GetActiveDisplayInfo().ColorCapabilities, surface,
            color::DisplayOverrides{ .PaperWhiteNits = options.PaperWhiteNits });

        ImGuiModuleCreateInfo imguiInfo{};
        imguiInfo.PlatformWindowHandle = platform.GetWindowHandle();
        imguiInfo.InstallInputCallbacks = false;
        imguiInfo.FontDirectory = NOISE_LAB_FONT_DIR;
        imguiInfo.Renderer = ImGuiRenderer::Loom;
        ImGuiModule imgui{ imguiInfo };

        noise_lab::ScreenCapture screenCapture{ resources, swapchain, options.CaptureName };
        loom::SwapchainFrameTarget target{ device, swapchain };
        loom::CollectingSink sink;
        // Realize before GpuBatch so ResourceContext assigns our graph one of its 4 consumer timeline slots.
        std::unique_ptr<loom::Graph> graph =
            BuildGraph(boot, compileInputs, target, screenCapture, display.Encoding, sink);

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
            const std::vector<cc::Diagnostic> registrationProblems = noise::RegisterNoiseKinds(batch, registry);

            if (!registrationProblems.empty())
            {
                for (const cc::Diagnostic& problem : registrationProblems)
                {
                    std::cerr << "NoiseLab: " << problem.Message << "\n";
                }

                succeeded = false;
            }
            else
            {
                registry.Freeze();

                const std::unique_ptr<noise_lab::LabApp> lab =
                    std::make_unique<noise_lab::LabApp>(boot, options, registry, batch, *graph, imgui, screenCapture);
                succeeded = lab->Run();
                device.WaitDeviceIdle();
                lab->Stop();
                previews = lab->TakePreviews();
            }

            compositeInputs = noise_lab::CompositeInputsOf(*graph);
        }

        graph.reset();

        if (previews.has_value())
        {
            previews->Destroy();
        }

        noise_lab::DestroyCompositeInputs(resources, compositeInputs);

        if (succeeded && !screenCapture.Finish())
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

    // Parses the whole suffix after prefix into value, requiring a value >= min_value and no trailing characters.
    template<typename T>
    bool ReadNumber(std::string_view argument, std::string_view prefix, T& value, T min_value)
    {
        const std::string_view number = argument.substr(prefix.size());
        const char* const end = number.data() + number.size();
        const std::from_chars_result parsed = std::from_chars(number.data(), end, value);

        if (parsed.ec == std::errc{} && parsed.ptr == end && value >= min_value)
        {
            return true;
        }

        std::cerr << std::format("NoiseLab: {} expects a valid number\n", prefix);

        return false;
    }

    std::optional<noise_lab::LabOptions> ParseOptions(int argc, char* argv[])
    {
        constexpr std::string_view k_Edits{ "--edits=" };
        constexpr std::string_view k_Extent{ "--extent=" };
        constexpr std::string_view k_PaperWhite{ "--paper-white=" };
        constexpr std::string_view k_Frames{ "--frames=" };
        constexpr std::string_view k_Capture{ "--capture=" };
        constexpr std::string_view k_Select{ "--select=" };
        constexpr std::string_view k_Add{ "--add=" };
        constexpr std::string_view k_File{ "--file=" };
        constexpr std::string_view k_Save{ "--save=" };
        constexpr std::string_view k_Recovery{ "--recovery=" };
        noise_lab::LabOptions options;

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
            else if (argument.starts_with(k_File))
            {
                options.FilePath = argument.substr(k_File.size());
            }
            else if (argument.starts_with(k_Save))
            {
                options.SavePath = argument.substr(k_Save.size());
            }
            else if (argument.starts_with(k_Recovery))
            {
                options.RecoveryPath = argument.substr(k_Recovery.size());
            }
            else if (argument == "--menu")
            {
                options.OpensMenu = true;
            }
            else if (argument.starts_with(k_PaperWhite))
            {
                options.PaperWhiteNits = 0.0f;

                if (!ReadNumber(argument, k_PaperWhite, *options.PaperWhiteNits, 0.0f))
                {
                    return std::nullopt;
                }
            }
            else if (argument.starts_with(k_Extent))
            {
                options.Extent = 0.0f;

                if (!ReadNumber(argument, k_Extent, *options.Extent, 0.0f) || *options.Extent <= 0.0f)
                {
                    std::cerr << "NoiseLab: --extent= must be greater than 0\n";

                    return std::nullopt;
                }
            }
            else if ((argument.starts_with(k_Frames) && !ReadNumber(argument, k_Frames, options.FrameLimit, int32_t{ 0 })) ||
                     (argument.starts_with(k_Edits) && !ReadNumber(argument, k_Edits, options.EditCount, int32_t{ 0 })))
            {
                return std::nullopt;
            }
            // Unrecognized flags are forwarded to LaunchStage.
        }

        // An unattended run must not leave work behind that the next start of the author offers.
        if (options.RecoveryPath.empty() && options.FrameLimit == 0)
        {
            options.RecoveryPath = foundation::io::UserConfigDirectory("NoiseLab");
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
    const std::optional<noise_lab::LabOptions> options = ParseOptions(argc, argv);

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
    noise_lab::LabBoot boot;

    if (!noise_lab::StartLabBoot(boot, std::span{ argv, static_cast<size_t>(argc) }, k_Bundles, AppNeeds(), config,
                                 windowInfo))
    {
        return 1;
    }

    return RunLab(boot, *options);
}
