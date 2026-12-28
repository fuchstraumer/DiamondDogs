#include "ImGuiLoomRun.hpp"
#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "Device.hpp"
#include "DeviceStage.hpp"
#include "FrameCapture.hpp"
#include "FramePlan.hpp"
#include "FrameTarget.hpp"
#include "GraphBuilder.hpp"
#include "ImGuiLoomRenderer.hpp"
#include "ImGuiModule.hpp"
#include "LoadedBundle.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomGraph.hpp"
#include "PassBuilders.hpp"
#include "PlatformSystem.hpp"
#include "RecordContext.hpp"
#include "ResizeTest.hpp"
#include "ResourceContext.hpp"
#include "RhiSystem.hpp"
#include "SpineNeeds.hpp"
#include "ShaderProgram.hpp"
#include "Swapchain.hpp"
#include "SwapchainFrameTarget.hpp"
#include "WindowedBoot.hpp"
#include "imgui.h"
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <utility>

namespace
{

    constexpr loom::FrameTargetKey k_Screen{ "ImGuiTest.Screen" };
    constexpr loom::ResourceKey<loom::Image> k_Ui{ "ImGuiTest.Ui" };
    constexpr loom::PassKey k_DrawPass{ "ImGuiTest.Draw" };
    constexpr loom::PassKey k_CompositePass{ "ImGuiTest.Composite" };
    constexpr loom::PassKey k_CapturePass{ "ImGuiTest.Capture" };
    constexpr int32_t k_FrameSlots = 2;
    constexpr double k_SettleSeconds = 0.1;
    constexpr int64_t k_TimeoutNs = 5'000'000'000;
    // the official path clears the swapchain image to this color
    constexpr std::array<float, 4> k_ClearColor{ 0.05f, 0.05f, 0.08f, 1.0f };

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

    // Copies the screen to imgui_loom.png at the frame the options name. The pass runs every frame and records only then.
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
                std::cerr << "the screen was not acquired in the capture frame\n";
                return;
            }

            capture::CaptureSource source{};
            source.Image = acquired->Image;
            source.Width = static_cast<uint32_t>(acquired->Extent.Width);
            source.Height = static_cast<uint32_t>(acquired->Extent.Height);
            source.Format = TargetSwapchain.ImageFormat();
            source.Encoding = CaptureEncodingOf(TargetSwapchain);
            source.CurrentLayout = rhi::ImageLayout::TransferSource;
            source.SrcStages = rhi::PipelineStage::Copy;
            source.SrcAccess = rhi::Access::None;
            source.FinalLayout = rhi::ImageLayout::TransferSource;
            source.DstStages = rhi::PipelineStage::Copy;
            source.DstAccess = rhi::Access::None;
            Recorded = Capture.RecordCopy(context.CommandBuffer(), 0u, source, "imgui_loom");
        }
    };

    std::unique_ptr<loom::Graph> BuildGraph(WindowedBoot& boot, loom::SwapchainFrameTarget& target, ScreenCapture& screen_capture,
                                            loom::CollectingSink& sink)
    {
        loom::GraphBuilder builder{ "ImGuiTest.Graph", "ImGuiTest.Shaders" };
        builder.Import(k_Screen);
        builder.Output(loom::OutputDeclaration{ .Target = k_Screen, .OnSkip = loom::OutputFallback::KeepLast() });

        // persistent: an OnTrigger draw leaves it as it is between UI updates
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

        imgui_loom::AddDrawPass(builder, imgui_loom::DrawPassInfo{ .Pass = k_DrawPass, .Target = k_Ui, .Policy = loom::RunPolicy::OnTrigger });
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
            std::cerr << "Compile failed\n";

            for (const loom::Diagnostic& diagnostic : sink.Diagnostics())
            {
                std::cerr << std::format("{}: {} (pass '{}', resource '{}')\n", loom::ToString(diagnostic.Code),
                                         loom::SummaryOf(diagnostic.Code), diagnostic.Pass.Name, diagnostic.Resource.Name);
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
            std::cerr << std::format("Realize refused the graph: {}\n", loom::ToString(realized.error()));
            return nullptr;
        }

        return std::move(*realized);
    }

    loom::TickStatus TickOnce(WindowedBoot& boot, loom::Graph& graph, std::chrono::steady_clock::time_point& last)
    {
        PlatformWindowSystem& platform = boot.Window.Platform();
        ResourceContext& resources = boot.Gpu.Resources();
        platform.Update();
        const ConsumerTimelineValue pending{ graph.Timeline(), graph.PendingValue() };
        resources.Tick(std::span{ &pending, 1u });

        const auto now = std::chrono::steady_clock::now();
        const loom::TickResult result = graph.Tick(std::chrono::duration<double>{ now - last });
        last = now;

        if (result.Status == loom::TickStatus::NoFrameSlot && !graph.WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs)))
        {
            return loom::TickStatus::Failed;
        }

        return result.Status;
    }

}

namespace
{
    void DrawStressUi()
    {
        ImGui::SetNextWindowPos(ImVec2{ 620.0f, 20.0f });
        ImGui::SetNextWindowSize(ImVec2{ 640.0f, 680.0f });
        ImGui::Begin("Stress", nullptr, ImGuiWindowFlags_NoSavedSettings);

        for (int32_t size = 10; size < 106; ++size)
        {
            ImGui::PushFont(nullptr, static_cast<float>(size));
            ImGui::TextUnformatted("Stress 0123456789 ABCDEFGHIJKLMNOPQRSTUVWXYZ abcdefghijklmnopqrstuvwxyz");
            ImGui::PopFont();
        }

        ImDrawList& list = *ImGui::GetWindowDrawList();
        const ImVec2 origin = ImGui::GetWindowPos();

        for (int32_t index = 0; index < 20000; ++index)
        {
            const float x = origin.x + 10.0f + static_cast<float>(index % 200) * 3.0f;
            const float y = origin.y + 40.0f + static_cast<float>(index / 200) * 3.0f;
            list.AddRectFilled(ImVec2{ x, y }, ImVec2{ x + 2.0f, y + 2.0f }, IM_COL32(255, index % 255, 80, 255));
        }

        ImGui::End();
    }
}

void DrawTestUi(bool fixed_text, bool stress)
{
    if (stress && ImGui::GetFrameCount() >= k_StressFrame)
    {
        DrawStressUi();
    }

    ImGui::ShowDemoWindow();
    ImGui::Begin("DiamondDogs", nullptr, ImGuiWindowFlags_AlwaysAutoResize);

    if (fixed_text)
    {
        ImGui::TextUnformatted("Frame time: (fixed for the capture)");
    }
    else
    {
        ImGui::Text("Frame time: %.3f ms", 1000.0f / ImGui::GetIO().Framerate);
    }

    if (ImGui::GetFrameCount() >= k_LateGlyphFrame)
    {
        ImGui::PushFont(nullptr, 31.0f);
        ImGui::TextUnformatted("Late glyphs: Loom 0123456789");
        ImGui::PopFont();
    }

    ImGui::End();
}

capture::CaptureEncoding CaptureEncodingOf(const Swapchain& swapchain) noexcept
{
    const bool halfFloat = swapchain.ImageFormat().ComponentFormat == ImageComponentFormats::RGBA16;

    switch (swapchain.ColorSpace())
    {
    case ColorSpace::Extended_sRGB_Linear:
        return capture::CaptureEncoding::LinearExtendedSRGB;
    case ColorSpace::HDR10_ST2084:
        return capture::CaptureEncoding::HDR10_PQ;
    default:
        return halfFloat ? capture::CaptureEncoding::LinearExtendedSRGB : capture::CaptureEncoding::sRGB;
    }
}

std::span<const bootstrap::Need> LoomBackendNeeds() noexcept
{
    return std::span<const bootstrap::Need>{ k_Needs, std::size(k_Needs) };
}

int RunLoomBackend(WindowedBoot& boot, const ImGuiRunOptions& options)
{
    PlatformWindowSystem& platform = boot.Window.Platform();
    ResourceContext& resources = boot.Gpu.Resources();
    const rhi::Device& device = *boot.Device.Rhi().GetDevice();
    Swapchain& swapchain = *platform.GetActiveSwapchain();
    const bool capturing = options.CaptureFrame >= 0;

    if (capturing && !swapchain.SupportsTransferSource())
    {
        std::cerr << "the swapchain cannot be a transfer source, so it cannot be captured\n";
        return 1;
    }

    ImGuiModuleCreateInfo imguiInfo{};
    imguiInfo.PlatformWindowHandle = platform.GetWindowHandle();
    imguiInfo.InstallInputCallbacks = true;
    imguiInfo.Renderer = ImGuiRenderer::Loom;
    ImGuiModule imgui{ imguiInfo };

    // window positions from an earlier run would make two captures differ
    if (capturing)
    {
        ImGui::GetIO().IniFilename = nullptr;
    }

    int exitCode = 0;
    capture::FrameCapture frameCapture{ resources, 1u, std::filesystem::current_path(), 1u };
    ScreenCapture screenCapture{ .Capture = frameCapture, .TargetSwapchain = swapchain };

    {
        loom::SwapchainFrameTarget target{ device, swapchain };
        loom::CollectingSink sink;
        std::unique_ptr<loom::Graph> graph = BuildGraph(boot, target, screenCapture, sink);

        if (!graph)
        {
            return 1;
        }

        // destroyed before the graph: its destroys wait on the graph's timeline
        auto renderer = std::make_unique<imgui_loom::Renderer>(resources, device, k_DrawPass);
        renderer->Attach(*graph);
        imgui_loom::SetCompositeBackground(*graph, k_ClearColor);
        int32_t submitted = 0;
        int32_t uiFrames = 0;
        auto last = std::chrono::steady_clock::now();

        while (!platform.ShouldWindowClose() && (options.FrameLimit < 0 || submitted < options.FrameLimit))
        {
            if (options.Resize)
            {
                ApplyScheduledResize(platform, submitted);
            }

            if (renderer->ReadyForFrame(*graph))
            {
                imgui.BeginFrame();
                DrawTestUi(capturing, options.Stress);
                uiFrames += renderer->Update(*graph, imgui.EndFrame()) ? 1 : 0;
            }

            renderer->BeforeTick(*graph);
            screenCapture.Armed = submitted == options.CaptureFrame;
            const loom::TickStatus status = TickOnce(boot, *graph, last);
            renderer->AfterTick(*graph);

            if (status == loom::TickStatus::Failed || status == loom::TickStatus::Invalid)
            {
                std::cerr << "Tick failed\n" << graph->ExplainLastTick();
                exitCode = 1;
                break;
            }

            submitted += status == loom::TickStatus::Submitted ? 1 : 0;
        }

        const imgui_loom::TextureCounts& counts = renderer->Counts();
        std::cout << std::format("{} frames submitted, {} UI frames; textures: {} created, {} updates of {} rects, {} destroyed; "
                                 "{} set growths\n",
                                 submitted, uiFrames, counts.Creates, counts.Updates, counts.UpdateRects, counts.Destroys,
                                 counts.SetGrowths);

        // the capture must cover the update path, or a fault in it cannot show
        if (capturing && counts.Updates == 0)
        {
            std::cerr << "no texture update ran before the capture\n";
            exitCode = 1;
        }

        // the stress scene must reach the destroy and the growth paths, or it proves nothing about them
        if (options.Stress && (counts.Destroys == 0 || counts.SetGrowths == 0))
        {
            std::cerr << std::format("--stress reached {} destroys and {} set growths; both must be above 0\n",
                                     counts.Destroys, counts.SetGrowths);
            exitCode = 1;
        }


        if (options.Resize)
        {
            exitCode = std::max(exitCode, VerifyScheduledResize(platform, target.RecreateCount()));
        }

        device.WaitDeviceIdle();
        renderer.reset();
        graph.reset();
    }

    frameCapture.Flush();

    if (capturing && (!screenCapture.Recorded || frameCapture.WrittenCount() != 1u))
    {
        std::cerr << std::format("the capture was not written ({} written, {} failed)\n", frameCapture.WrittenCount(),
                                 frameCapture.FailedCount());
        exitCode = 1;
    }

    return exitCode;
}
