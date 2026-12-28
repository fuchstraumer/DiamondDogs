#include "BootResult.hpp"
#include "DeviceConfig.hpp"
#include "DeviceRequirements.hpp"
#include "FrameLimit.hpp"
#include "ImGuiLoomRenderer.hpp"
#include "ImGuiLoomRun.hpp"
#include "ImGuiModule.hpp"
#include "ImGuiScene.hpp"
#include "ModuleDescriptor.hpp"
#include "PlatformSystem.hpp"
#include "PlatformTypes.hpp"
#include "ResizeTest.hpp"
#include "ShaderBundle.hpp"
#include "RhiSystem.hpp"
#include "WindowedBoot.hpp"
#include <charconv>
#include <cstdint>
#include <optional>
#include <iostream>
#include <span>
#include <string_view>
#include <vector>

namespace
{

    std::optional<std::string_view> FlagValue(int argc, char* argv[], std::string_view prefix)
    {
        for (int index = 1; index < argc; ++index)
        {
            const std::string_view argument{ argv[index] };

            if (argument.starts_with(prefix))
            {
                return argument.substr(prefix.size());
            }
        }

        return std::nullopt;
    }

    constexpr bootstrap::BundleRequest k_Bundles[]
    {
        bootstrap::BundleRequest
        {
            .FileName = "ShaderLibrary.ldmanifest",
            .BuildTreePath = IMGUI_TEST_MANIFEST,
            .Profile = rhi::k_SpirvProfileName,
        },
    };

}

// Opens a window and draws the Dear ImGui demo through ImGuiModule. --backend=official (the default) draws with
// imgui_impl_vulkan; --backend=loom draws with imgui_loom through a Loom graph. --frames=N for an unattended run,
// --resize to resize the window and recreate the swapchain, --capture=N to write frame N to imgui_<backend>.png with
// text that does not change, so the two backends can be compared.
int main(int argc, char* argv[])
{
    const std::string_view backend = FlagValue(argc, argv, "--backend=").value_or("official");

    if (backend != "official" && backend != "loom")
    {
        std::cerr << "--backend= takes official or loom\n";
        return 1;
    }

    const bool loomBackend = backend == "loom";
    ImGuiRunOptions options
    {
        .FrameLimit = ParseFrameLimit(argc, argv),
        .Resize = ParseResizeTest(argc, argv),
        .CaptureFrame = -1,
        .Stress = FlagValue(argc, argv, "--stress").has_value(),
    };

    if (const std::optional<std::string_view> frame = FlagValue(argc, argv, "--capture="); frame.has_value())
    {
        const std::from_chars_result parsed = std::from_chars(frame->data(), frame->data() + frame->size(), options.CaptureFrame);

        if (parsed.ec != std::errc{} || options.CaptureFrame < 0)
        {
            std::cerr << "--capture= takes a frame number\n";
            return 1;
        }

    }

    const PlatformWindowCreateInfo windowInfo
    {
        "DiamondDogs - ImGui Test",
        nullptr, // use primary display
        PlatformWindowMode::Windowed,
        1280,
        720,
        100,
        100,
        60.0f,
        PlatformWindowBehaviorFlags{ true, true, true, false, false }
    };
    const bootstrap::DeviceConfig config
    {
        .ApiVersion = rhi::ApiVersion::Latest,
        .Validation = rhi::ValidationLayers::Full,
        .ApplicationName = "ImGuiTest",
    };
    WindowedBoot boot;

    const std::span<const bootstrap::Need> needs = loomBackend ? LoomBackendNeeds() : std::span<const bootstrap::Need>{};

    if (!StartWindowedBoot(boot, std::span{ argv, static_cast<size_t>(argc) }, k_Bundles, needs, config, windowInfo))
    {
        return 1;
    }

    if (loomBackend)
    {
        return RunLoomBackend(boot, options);
    }

    PlatformWindowSystem& platformSystem = boot.Window.Platform();
    ImGuiScene scene(&boot.Device.Rhi(), &platformSystem, boot.Gpu.Resources(), options.CaptureFrame, options.Stress);

    scene.Initialize(nullptr);

    const int32_t frameLimit = options.FrameLimit;
    const bool resizeTest = options.Resize;
    int32_t framesRendered = 0;

    while (!platformSystem.ShouldWindowClose() && (frameLimit < 0 || framesRendered < frameLimit))
    {
        if (resizeTest)
        {
            ApplyScheduledResize(platformSystem, framesRendered);
        }

        platformSystem.Update();
        scene.Render(nullptr);
        ++framesRendered;
    }

    int exitCode = 0;

    if (resizeTest)
    {
        exitCode = VerifyScheduledResize(platformSystem, scene.SwapchainRecreationCount());
    }

    // the GPU stage destroys the swapchain
    scene.Destroy();

    if (options.CaptureFrame >= 0 && !scene.CaptureWritten())
    {
        std::cerr << "the capture was not written\n";
        exitCode = 1;
    }

    return exitCode;
}
