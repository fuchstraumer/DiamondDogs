#include "ImGuiModule.hpp"
#include "ImageDataFormatsVulkan.hpp"
#include "Device.hpp"
#include "Instance.hpp"
#include "RhiHandle.hpp"
#include "imgui.h"
#include "imgui_internal.h"
#include "backends/imgui_impl_glfw.h"
#include "backends/imgui_impl_vulkan.h"
#include "vulkan/vulkan_core.h"
#include <GLFW/glfw3.h>
#include <cassert>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <system_error>

namespace
{
    void CheckVkResult(VkResult result);
    [[nodiscard]] ImFont* LoadFace(ImFontAtlas& atlas, const std::filesystem::path& file_path, float extra_advance_x,
                                   const std::filesystem::path& greek_path, ImFont* fallback);
    [[nodiscard]] ImGuiFontSet LoadFontSet(const std::filesystem::path& font_directory);
}

ImGuiModule::ImGuiModule(const ImGuiModuleCreateInfo& create_info)
{
    assert(create_info.Renderer == ImGuiRenderer::OfficialVulkan || create_info.Renderer == ImGuiRenderer::Loom);
    renderer = create_info.Renderer;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    // panels dock into one window; multi-viewports stay off, so no panel leaves the main window
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    // no imgui.ini beside every executable that shows a debug window: only a path the application gives
    iniFilePath = create_info.IniFilePath.string();
    io.IniFilename = iniFilePath.empty() ? nullptr : iniFilePath.c_str();
    fonts = LoadFontSet(create_info.FontDirectory);

    window = create_info.PlatformWindowHandle;
    const bool glfwInitialized = ImGui_ImplGlfw_InitForVulkan(static_cast<GLFWwindow*>(window), create_info.InstallInputCallbacks);
    assert(glfwInitialized);

    // imgui_loom::Renderer sets the renderer backend fields of ImGuiIO itself
    if (renderer == ImGuiRenderer::Loom)
    {
        return;
    }

    const rhi::Device& device = *create_info.Device;
    // the backend deep-copies the format list, so a local is enough
    const VkFormat vkColorFormat = ToVkFormat(create_info.ColorFormat);

    ImGui_ImplVulkan_InitInfo initInfo{};
    initInfo.ApiVersion = create_info.VulkanApiVersion;
    initInfo.Instance = create_info.Instance->Handle().As<VkInstance>();
    initInfo.PhysicalDevice = device.GetPhysicalDevice().As<VkPhysicalDevice>();
    initInfo.Device = device.Handle().As<VkDevice>();
    initInfo.QueueFamily = device.GetQueueFamilyIndices().Graphics;
    initInfo.Queue = device.GetGraphicsQueue(0).As<VkQueue>();
    // the backend creates and owns its descriptor pool
    initInfo.DescriptorPoolSize = IMGUI_IMPL_VULKAN_MINIMUM_SAMPLED_IMAGE_POOL_SIZE;
    initInfo.MinImageCount = create_info.MinImageCount;
    initInfo.ImageCount = create_info.ImageCount;
    initInfo.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    initInfo.UseDynamicRendering = true;
    initInfo.PipelineInfoMain.PipelineRenderingCreateInfo = VkPipelineRenderingCreateInfoKHR{ VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR };
    initInfo.PipelineInfoMain.PipelineRenderingCreateInfo.colorAttachmentCount = 1u;
    initInfo.PipelineInfoMain.PipelineRenderingCreateInfo.pColorAttachmentFormats = &vkColorFormat;
    initInfo.CheckVkResultFn = CheckVkResult;

    const bool vulkanInitialized = ImGui_ImplVulkan_Init(&initInfo);
    assert(vulkanInitialized);
}

ImGuiModule::~ImGuiModule()
{
    if (renderer == ImGuiRenderer::OfficialVulkan)
    {
        ImGui_ImplVulkan_Shutdown();
    }

    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
}

void ImGuiModule::BeginFrame()
{
    if (renderer == ImGuiRenderer::OfficialVulkan)
    {
        ImGui_ImplVulkan_NewFrame();
    }

    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();
}

void ImGuiModule::Render(const rhi::CommandBufferHandle& cmd)
{
    assert(renderer == ImGuiRenderer::OfficialVulkan);
    ImGui::Render();
    ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmd.As<VkCommandBuffer>());
}

ImDrawData& ImGuiModule::EndFrame()
{
    assert(renderer == ImGuiRenderer::Loom);
    ImGui::Render();
    return *ImGui::GetDrawData();
}

void ImGuiModule::SetMinImageCount(uint32_t min_image_count)
{
    if (renderer != ImGuiRenderer::OfficialVulkan)
    {
        return;
    }

    ImGui_ImplVulkan_SetMinImageCount(min_image_count);
}

const ImGuiFontSet& ImGuiModule::Fonts() const noexcept
{
    return fonts;
}

bool ImGuiModule::HasPendingInput() const
{
    // the GLFW callbacks queue each event at once; NewFrame consumes the queue
    const ImGuiContext& context = *ImGui::GetCurrentContext();

    if (context.InputEventsQueue.Size > 0)
    {
        return true;
    }

    int32_t width = 0;
    int32_t height = 0;
    glfwGetWindowSize(static_cast<GLFWwindow*>(window), &width, &height);
    const ImVec2 displaySize = context.IO.DisplaySize;
    return static_cast<float>(width) != displaySize.x || static_cast<float>(height) != displaySize.y;
}

bool ImGuiModule::IsInteracting() const
{
    const ImGuiContext& context = *ImGui::GetCurrentContext();
    return context.ActiveId != 0 || context.MovingWindow != nullptr;
}

namespace
{
    void CheckVkResult(VkResult result)
    {
        if (result != VK_SUCCESS)
        {
            std::cerr << "ImGui Vulkan backend: VkResult " << static_cast<int32_t>(result) << "\n";
            assert(result >= VK_SUCCESS);
        }
    }

    ImFont* LoadFace(ImFontAtlas& atlas, const std::filesystem::path& file_path, float extra_advance_x,
                     const std::filesystem::path& greek_path, ImFont* fallback)
    {
        std::error_code error;
        if (file_path.empty() || !std::filesystem::exists(file_path, error))
        {
            return fallback;
        }

        // the size is only the default: 1.92 and later rasterize each glyph at the size of each PushFont
        constexpr float k_DefaultSize = 15.0f;

        ImFontConfig config{};
        config.PixelSnapH = true;
        config.GlyphExtraAdvanceX = extra_advance_x;
        // FreeType's default hinting: the glyphs snap to the pixel grid on both axes
        config.FontLoaderFlags = 0u;

        const std::string pathString = file_path.string();
        ImFont* loaded = atlas.AddFontFromFileTTF(pathString.c_str(), k_DefaultSize, &config);
        if (loaded == nullptr)
        {
            return fallback;
        }

        if (!greek_path.empty() && std::filesystem::exists(greek_path, error))
        {
            // U+0370 to U+03FF, so that labels can show the symbols of physics (gamma, sigma, omega, lambda, delta)
            static constexpr ImWchar k_GreekRange[] = { 0x0370, 0x03FF, 0 };
            ImFontConfig greekConfig{};
            greekConfig.MergeMode = true;
            greekConfig.PixelSnapH = true;
            greekConfig.GlyphExtraAdvanceX = extra_advance_x;
            greekConfig.GlyphRanges = k_GreekRange;
            greekConfig.FontLoaderFlags = 0u;
            const std::string greekString = greek_path.string();
            (void)atlas.AddFontFromFileTTF(greekString.c_str(), k_DefaultSize, &greekConfig);
        }

        return loaded;
    }

    ImGuiFontSet LoadFontSet(const std::filesystem::path& font_directory)
    {
        ImFontAtlas& atlas = *ImGui::GetIO().Fonts;
        ImGuiFontSet set{};

        // +6 % tracking on the 12.5 px caption. GlyphExtraAdvanceX is in pixels and does not scale with the size
        constexpr float k_CaptionTracking = 0.06f * 12.5f;

        const std::filesystem::path greek = font_directory.empty() ? std::filesystem::path{} :
                                            font_directory / "Greek" / "Greek-Regular.ttf";
        const std::filesystem::path greekLight = font_directory.empty() ? std::filesystem::path{} :
                                                 font_directory / "Greek" / "Greek-Light.ttf";
        const std::filesystem::path greekBold = font_directory.empty() ? std::filesystem::path{} :
                                                font_directory / "Greek" / "Greek-Bold.ttf";

        if (!font_directory.empty())
        {
            // the first loaded font becomes ImGui's default font
            set.Regular = LoadFace(atlas, font_directory / "InriaSansTab-Regular.bin", 0.0f, greek, nullptr);
        }

        if (set.Regular == nullptr)
        {
            // the pixel font, as before 1.92.6 (AddFontDefault now picks the vector font at larger sizes)
            set.Regular = atlas.AddFontDefaultBitmap();
        }

        set.Light = LoadFace(atlas, font_directory / "InriaSansTab-Light.bin", 0.0f, greekLight, set.Regular);
        set.Bold = LoadFace(atlas, font_directory / "InriaSansTab-Bold.bin", 0.0f, greekBold, set.Regular);
        set.Caption = LoadFace(atlas, font_directory / "InriaSansTab-Regular.bin", k_CaptionTracking, greek, set.Regular);
        set.Hero = LoadFace(atlas, font_directory / "SairaTab-Medium.bin", 0.0f, std::filesystem::path{}, set.Regular);
        return set;
    }
}
