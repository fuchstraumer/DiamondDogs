#include "ImGuiModule.hpp"
#include "Device.hpp"
#include "ImageDataFormatsVulkan.hpp"
#include "InputFrame.hpp"
#include "InputTypes.hpp"
#include "Instance.hpp"
#include "RhiHandle.hpp"
#include "imgui.h"
#include "imgui_internal.h"
#include "backends/imgui_impl_glfw.h"
#include "backends/imgui_impl_vulkan.h"
#include "vulkan/vulkan_core.h"
#include <GLFW/glfw3.h>
#include <array>
#include <cassert>
#include <cfloat>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <span>
#include <string>
#include <system_error>

namespace
{
    void CheckVkResult(VkResult result);
    [[nodiscard]] ImFont* LoadFace(ImFontAtlas& atlas, const std::filesystem::path& file_path, float extra_advance_x,
                                   const std::filesystem::path& greek_path, ImFont* fallback);
    [[nodiscard]] ImGuiFontSet LoadFontSet(const std::filesystem::path& font_directory);
    [[nodiscard]] ImVec2 FramebufferToDisplay(const ImGuiIO& io, float x, float y) noexcept;
    [[nodiscard]] int32_t ToImGuiMouseButton(input::ControlId control) noexcept;
    [[nodiscard]] ImGuiKey ToImGuiKey(input::ControlId control) noexcept;
    void UpdateModifiers(ImGuiIO& io, input::ModifierFlags modifiers) noexcept;
    [[nodiscard]] ImGuiMouseSource ToImGuiMouseSource(input::DeviceKind device) noexcept;
    void FeedCursorPosition(ImGuiIO& io, const input::InputEvent& event) noexcept;
    void FeedAxisDelta(ImGuiIO& io, const input::InputEvent& event) noexcept;
    void FeedButton(ImGuiIO& io, const input::InputEvent& event) noexcept;
}

ImGuiModule::ImGuiModule(const ImGuiModuleCreateInfo& create_info)
{
    assert(create_info.Renderer == ImGuiRenderer::OfficialVulkan || create_info.Renderer == ImGuiRenderer::Loom);
    renderer = create_info.Renderer;
    installedInputCallbacks = create_info.InstallInputCallbacks;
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
    [[maybe_unused]] const bool glfwInitialized = ImGui_ImplGlfw_InitForVulkan(static_cast<GLFWwindow*>(window), create_info.InstallInputCallbacks);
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

    [[maybe_unused]] const bool vulkanInitialized = ImGui_ImplVulkan_Init(&initInfo);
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
    pendingInput = false;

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

void ImGuiModule::FeedInput(const input::InputFrame& frame)
{
    ImGuiIO& io = ImGui::GetIO();
    const std::span<const input::InputEvent> events = frame.Events();
    pendingInput = pendingInput || !events.empty();

    for (const input::InputEvent& event : events)
    {
        switch (event.Kind)
        {
        case input::InputEventKind::FocusGained:
            io.AddFocusEvent(true);
            break;
        case input::InputEventKind::FocusLost:
            io.AddFocusEvent(false);
            break;
        case input::InputEventKind::CursorPosition:
            FeedCursorPosition(io, event);
            break;
        case input::InputEventKind::AxisDelta:
            FeedAxisDelta(io, event);
            break;
        case input::InputEventKind::ButtonDown:
        case input::InputEventKind::ButtonUp:
            FeedButton(io, event);
            break;
        case input::InputEventKind::Text:
            io.AddInputCharacter(event.CodePoint);
            break;
        case input::InputEventKind::PointerDown:
            feedPointerDown(io, event);
            break;
        case input::InputEventKind::PointerMove:
            feedPointerMove(io, event);
            break;
        case input::InputEventKind::PointerUp:
        case input::InputEventKind::PointerCancel:
            feedPointerEnd(io, event);
            break;
        default:
            break;
        }
    }
}

void ImGuiModule::feedPointerDown(ImGuiIO& io, const input::InputEvent& event)
{
    if (activeTouchPointerId.has_value())
    {
        return;
    }

    const ImVec2 position = FramebufferToDisplay(io, event.X, event.Y);
    activeTouchPointerId = event.PointerId;
    activeTouchIsTouch = event.Device == input::DeviceKind::Touch;
    io.AddMouseSourceEvent(ToImGuiMouseSource(event.Device));
    io.AddMousePosEvent(position.x, position.y);
    io.AddMouseButtonEvent(0, true);
}

void ImGuiModule::feedPointerMove(ImGuiIO& io, const input::InputEvent& event)
{
    if (!activeTouchPointerId.has_value() || *activeTouchPointerId != event.PointerId)
    {
        return;
    }

    const ImVec2 position = FramebufferToDisplay(io, event.X, event.Y);
    io.AddMouseSourceEvent(ToImGuiMouseSource(event.Device));
    io.AddMousePosEvent(position.x, position.y);
}

void ImGuiModule::feedPointerEnd(ImGuiIO& io, const input::InputEvent& event)
{
    if (!activeTouchPointerId.has_value() || *activeTouchPointerId != event.PointerId)
    {
        return;
    }

    if (event.Kind == input::InputEventKind::PointerUp)
    {
        const ImVec2 position = FramebufferToDisplay(io, event.X, event.Y);
        io.AddMousePosEvent(position.x, position.y);
    }

    io.AddMouseButtonEvent(0, false);

    // drop hover state after a touch lifts so ImGui does not leave buttons highlighted
    if (activeTouchIsTouch)
    {
        io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
    }

    activeTouchPointerId.reset();
    activeTouchIsTouch = false;
}

input::CaptureFlags ImGuiModule::CaptureState() const noexcept
{
    const ImGuiIO& io = ImGui::GetIO();
    input::CaptureFlags flags = input::CaptureFlags::Invalid;

    if (io.WantCaptureKeyboard)
    {
        flags |= input::CaptureFlags::Keyboard;
    }

    if (io.WantCaptureMouse)
    {
        flags |= input::CaptureFlags::Mouse | input::CaptureFlags::Touch;
    }

    return flags;
}

bool ImGuiModule::HasPendingInput() const
{
    const ImGuiContext& context = *ImGui::GetCurrentContext();

    if (installedInputCallbacks)
    {
        // the GLFW callbacks queue each event at once; NewFrame consumes the queue
        if (context.InputEventsQueue.Size > 0)
        {
            return true;
        }
    }
    else if (pendingInput)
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
            static constexpr std::array<ImWchar, 3> k_GreekRange{ 0x0370, 0x03FF, 0 };
            ImFontConfig greekConfig{};
            greekConfig.MergeMode = true;
            greekConfig.PixelSnapH = true;
            greekConfig.GlyphExtraAdvanceX = extra_advance_x;
            greekConfig.GlyphRanges = k_GreekRange.data();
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

    ImVec2 FramebufferToDisplay(const ImGuiIO& io, float x, float y) noexcept
    {
        const float scaleX = io.DisplayFramebufferScale.x > 0.0f ? io.DisplayFramebufferScale.x : 1.0f;
        const float scaleY = io.DisplayFramebufferScale.y > 0.0f ? io.DisplayFramebufferScale.y : 1.0f;
        return ImVec2{ x / scaleX, y / scaleY };
    }

    int32_t ToImGuiMouseButton(input::ControlId control) noexcept
    {
        switch (control)
        {
        case input::ControlId::MouseLeft:
            return ImGuiMouseButton_Left;
        case input::ControlId::MouseRight:
            return ImGuiMouseButton_Right;
        case input::ControlId::MouseMiddle:
            return ImGuiMouseButton_Middle;
        case input::ControlId::MouseBack:
            return 3;
        case input::ControlId::MouseForward:
            return 4;
        default:
            return -1;
        }
    }

    ImGuiKey ToImGuiKey(input::ControlId control) noexcept
    {
        switch (control)
        {
        case input::ControlId::KeyA:
            return ImGuiKey_A;
        case input::ControlId::KeyB:
            return ImGuiKey_B;
        case input::ControlId::KeyC:
            return ImGuiKey_C;
        case input::ControlId::KeyD:
            return ImGuiKey_D;
        case input::ControlId::KeyE:
            return ImGuiKey_E;
        case input::ControlId::KeyF:
            return ImGuiKey_F;
        case input::ControlId::KeyG:
            return ImGuiKey_G;
        case input::ControlId::KeyH:
            return ImGuiKey_H;
        case input::ControlId::KeyI:
            return ImGuiKey_I;
        case input::ControlId::KeyJ:
            return ImGuiKey_J;
        case input::ControlId::KeyK:
            return ImGuiKey_K;
        case input::ControlId::KeyL:
            return ImGuiKey_L;
        case input::ControlId::KeyM:
            return ImGuiKey_M;
        case input::ControlId::KeyN:
            return ImGuiKey_N;
        case input::ControlId::KeyO:
            return ImGuiKey_O;
        case input::ControlId::KeyP:
            return ImGuiKey_P;
        case input::ControlId::KeyQ:
            return ImGuiKey_Q;
        case input::ControlId::KeyR:
            return ImGuiKey_R;
        case input::ControlId::KeyS:
            return ImGuiKey_S;
        case input::ControlId::KeyT:
            return ImGuiKey_T;
        case input::ControlId::KeyU:
            return ImGuiKey_U;
        case input::ControlId::KeyV:
            return ImGuiKey_V;
        case input::ControlId::KeyW:
            return ImGuiKey_W;
        case input::ControlId::KeyX:
            return ImGuiKey_X;
        case input::ControlId::KeyY:
            return ImGuiKey_Y;
        case input::ControlId::KeyZ:
            return ImGuiKey_Z;
        case input::ControlId::Digit1:
            return ImGuiKey_1;
        case input::ControlId::Digit2:
            return ImGuiKey_2;
        case input::ControlId::Digit3:
            return ImGuiKey_3;
        case input::ControlId::Digit4:
            return ImGuiKey_4;
        case input::ControlId::Digit5:
            return ImGuiKey_5;
        case input::ControlId::Digit6:
            return ImGuiKey_6;
        case input::ControlId::Digit7:
            return ImGuiKey_7;
        case input::ControlId::Digit8:
            return ImGuiKey_8;
        case input::ControlId::Digit9:
            return ImGuiKey_9;
        case input::ControlId::Digit0:
            return ImGuiKey_0;
        case input::ControlId::Enter:
            return ImGuiKey_Enter;
        case input::ControlId::Escape:
            return ImGuiKey_Escape;
        case input::ControlId::Backspace:
            return ImGuiKey_Backspace;
        case input::ControlId::Tab:
            return ImGuiKey_Tab;
        case input::ControlId::Space:
            return ImGuiKey_Space;
        case input::ControlId::Minus:
            return ImGuiKey_Minus;
        case input::ControlId::Equal:
            return ImGuiKey_Equal;
        case input::ControlId::BracketLeft:
            return ImGuiKey_LeftBracket;
        case input::ControlId::BracketRight:
            return ImGuiKey_RightBracket;
        case input::ControlId::Backslash:
            return ImGuiKey_Backslash;
        case input::ControlId::Semicolon:
            return ImGuiKey_Semicolon;
        case input::ControlId::Quote:
            return ImGuiKey_Apostrophe;
        case input::ControlId::Backquote:
            return ImGuiKey_GraveAccent;
        case input::ControlId::Comma:
            return ImGuiKey_Comma;
        case input::ControlId::Period:
            return ImGuiKey_Period;
        case input::ControlId::Slash:
            return ImGuiKey_Slash;
        case input::ControlId::CapsLock:
            return ImGuiKey_CapsLock;
        case input::ControlId::F1:
            return ImGuiKey_F1;
        case input::ControlId::F2:
            return ImGuiKey_F2;
        case input::ControlId::F3:
            return ImGuiKey_F3;
        case input::ControlId::F4:
            return ImGuiKey_F4;
        case input::ControlId::F5:
            return ImGuiKey_F5;
        case input::ControlId::F6:
            return ImGuiKey_F6;
        case input::ControlId::F7:
            return ImGuiKey_F7;
        case input::ControlId::F8:
            return ImGuiKey_F8;
        case input::ControlId::F9:
            return ImGuiKey_F9;
        case input::ControlId::F10:
            return ImGuiKey_F10;
        case input::ControlId::F11:
            return ImGuiKey_F11;
        case input::ControlId::F12:
            return ImGuiKey_F12;
        case input::ControlId::PrintScreen:
            return ImGuiKey_PrintScreen;
        case input::ControlId::ScrollLock:
            return ImGuiKey_ScrollLock;
        case input::ControlId::Pause:
            return ImGuiKey_Pause;
        case input::ControlId::Insert:
            return ImGuiKey_Insert;
        case input::ControlId::Home:
            return ImGuiKey_Home;
        case input::ControlId::PageUp:
            return ImGuiKey_PageUp;
        case input::ControlId::Delete:
            return ImGuiKey_Delete;
        case input::ControlId::End:
            return ImGuiKey_End;
        case input::ControlId::PageDown:
            return ImGuiKey_PageDown;
        case input::ControlId::ArrowRight:
            return ImGuiKey_RightArrow;
        case input::ControlId::ArrowLeft:
            return ImGuiKey_LeftArrow;
        case input::ControlId::ArrowDown:
            return ImGuiKey_DownArrow;
        case input::ControlId::ArrowUp:
            return ImGuiKey_UpArrow;
        case input::ControlId::NumLock:
            return ImGuiKey_NumLock;
        case input::ControlId::NumpadDivide:
            return ImGuiKey_KeypadDivide;
        case input::ControlId::NumpadMultiply:
            return ImGuiKey_KeypadMultiply;
        case input::ControlId::NumpadSubtract:
            return ImGuiKey_KeypadSubtract;
        case input::ControlId::NumpadAdd:
            return ImGuiKey_KeypadAdd;
        case input::ControlId::NumpadEnter:
            return ImGuiKey_KeypadEnter;
        case input::ControlId::Numpad1:
            return ImGuiKey_Keypad1;
        case input::ControlId::Numpad2:
            return ImGuiKey_Keypad2;
        case input::ControlId::Numpad3:
            return ImGuiKey_Keypad3;
        case input::ControlId::Numpad4:
            return ImGuiKey_Keypad4;
        case input::ControlId::Numpad5:
            return ImGuiKey_Keypad5;
        case input::ControlId::Numpad6:
            return ImGuiKey_Keypad6;
        case input::ControlId::Numpad7:
            return ImGuiKey_Keypad7;
        case input::ControlId::Numpad8:
            return ImGuiKey_Keypad8;
        case input::ControlId::Numpad9:
            return ImGuiKey_Keypad9;
        case input::ControlId::Numpad0:
            return ImGuiKey_Keypad0;
        case input::ControlId::NumpadDecimal:
            return ImGuiKey_KeypadDecimal;
        case input::ControlId::NumpadEqual:
            return ImGuiKey_KeypadEqual;
        case input::ControlId::F13:
            return ImGuiKey_F13;
        case input::ControlId::F14:
            return ImGuiKey_F14;
        case input::ControlId::F15:
            return ImGuiKey_F15;
        case input::ControlId::F16:
            return ImGuiKey_F16;
        case input::ControlId::F17:
            return ImGuiKey_F17;
        case input::ControlId::F18:
            return ImGuiKey_F18;
        case input::ControlId::F19:
            return ImGuiKey_F19;
        case input::ControlId::F20:
            return ImGuiKey_F20;
        case input::ControlId::F21:
            return ImGuiKey_F21;
        case input::ControlId::F22:
            return ImGuiKey_F22;
        case input::ControlId::F23:
            return ImGuiKey_F23;
        case input::ControlId::F24:
            return ImGuiKey_F24;
        case input::ControlId::ContextMenu:
            return ImGuiKey_Menu;
        case input::ControlId::ControlLeft:
            return ImGuiKey_LeftCtrl;
        case input::ControlId::ShiftLeft:
            return ImGuiKey_LeftShift;
        case input::ControlId::AltLeft:
            return ImGuiKey_LeftAlt;
        case input::ControlId::MetaLeft:
            return ImGuiKey_LeftSuper;
        case input::ControlId::ControlRight:
            return ImGuiKey_RightCtrl;
        case input::ControlId::ShiftRight:
            return ImGuiKey_RightShift;
        case input::ControlId::AltRight:
            return ImGuiKey_RightAlt;
        case input::ControlId::MetaRight:
            return ImGuiKey_RightSuper;
        default:
            return ImGuiKey_None;
        }
    }

    void UpdateModifiers(ImGuiIO& io, input::ModifierFlags modifiers) noexcept
    {
        io.AddKeyEvent(ImGuiMod_Ctrl, input::Any(modifiers & input::ModifierFlags::Control));
        io.AddKeyEvent(ImGuiMod_Shift, input::Any(modifiers & input::ModifierFlags::Shift));
        io.AddKeyEvent(ImGuiMod_Alt, input::Any(modifiers & input::ModifierFlags::Alt));
        io.AddKeyEvent(ImGuiMod_Super, input::Any(modifiers & input::ModifierFlags::Super));
    }

    ImGuiMouseSource ToImGuiMouseSource(input::DeviceKind device) noexcept
    {
        if (device == input::DeviceKind::Touch)
        {
            return ImGuiMouseSource_TouchScreen;
        }

        if (device == input::DeviceKind::Pen)
        {
            return ImGuiMouseSource_Pen;
        }

        return ImGuiMouseSource_Mouse;
    }

    void FeedCursorPosition(ImGuiIO& io, const input::InputEvent& event) noexcept
    {
        const ImVec2 position = FramebufferToDisplay(io, event.X, event.Y);
        io.AddMouseSourceEvent(ImGuiMouseSource_Mouse);
        io.AddMousePosEvent(position.x, position.y);
    }

    void FeedAxisDelta(ImGuiIO& io, const input::InputEvent& event) noexcept
    {
        if (event.Control == input::ControlId::WheelX)
        {
            // ImGui's horizontal wheel is negative to the right; InputSystem's WheelX is positive right
            io.AddMouseWheelEvent(-event.X, 0.0f);
        }
        else if (event.Control == input::ControlId::WheelY)
        {
            io.AddMouseWheelEvent(0.0f, event.X);
        }
    }

    void FeedButton(ImGuiIO& io, const input::InputEvent& event) noexcept
    {
        const bool isDown = event.Kind == input::InputEventKind::ButtonDown;

        if (event.Device == input::DeviceKind::Mouse)
        {
            UpdateModifiers(io, event.Modifiers);
            const int32_t button = ToImGuiMouseButton(event.Control);

            if (button >= 0)
            {
                io.AddMouseSourceEvent(ImGuiMouseSource_Mouse);
                io.AddMouseButtonEvent(button, isDown);
            }
        }
        else if (event.Device == input::DeviceKind::Keyboard)
        {
            UpdateModifiers(io, event.Modifiers);
            const ImGuiKey key = ToImGuiKey(event.Control);

            if (key != ImGuiKey_None)
            {
                io.AddKeyEvent(key, isDown);
            }
        }
    }
}
