#pragma once
#ifndef DIAMOND_DOGS_IMGUI_MODULE_HPP
#define DIAMOND_DOGS_IMGUI_MODULE_HPP
#include "ImageDataFormats.hpp"
#include "RhiHandle.hpp"
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

struct ImDrawData;
struct ImFont;
struct ImGuiIO;

namespace input
{
    struct InputEvent;
    class InputFrame;
    enum class CaptureFlags : uint8_t;
}

namespace rhi
{
    class Device;
    class Instance;
}

/** @brief The editor's faces. Each slot is one face; the size is chosen at each PushFont */
struct ImGuiFontSet
{
    /** @brief Inria Sans Tab Light, with the Greek merge */
    ImFont* Light{ nullptr };
    /** @brief Inria Sans Tab Regular, with the Greek merge. ImGui's default font */
    ImFont* Regular{ nullptr };
    /** @brief Inria Sans Tab Bold, with the Greek merge */
    ImFont* Bold{ nullptr };
    /** @brief Inria Sans Tab Regular with the caption tracking (+6 % at 12.5 px) */
    ImFont* Caption{ nullptr };
    /** @brief Saira Tab Medium, for hero numbers only */
    ImFont* Hero{ nullptr };
};

/** @brief What draws ImGui's lists */
enum class ImGuiRenderer : uint8_t
{
    Invalid = 0,
    /** @brief imgui_impl_vulkan: Render records the draws into a command buffer */
    OfficialVulkan = 1,
    /** @brief imgui_loom: EndFrame gives the draw data to imgui_loom::Renderer. Instance, Device, the image counts and
     *  ColorFormat are not read */
    Loom = 2
};

struct ImGuiModuleCreateInfo
{
    void* PlatformWindowHandle{ nullptr };
    const rhi::Instance* Instance{ nullptr };
    const rhi::Device* Device{ nullptr };
    /** @brief The packed API version the instance was created with (RhiSystem::GetVulkanApiVersion) */
    uint32_t VulkanApiVersion{ 0u };
    uint32_t MinImageCount{ 0u };
    uint32_t ImageCount{ 0u };
    /** @brief The format of the color attachment that Render draws into, usually the swapchain's */
    ImageFormat ColorFormat{};
    /** @brief Installs the GLFW input callbacks. They chain to the callbacks that were installed before them. */
    bool InstallInputCallbacks{ false };
    /** @brief Optional root folder of the engine's TTF fonts (assets/fonts). Empty keeps ImGui's default font. */
    std::filesystem::path FontDirectory{};
    /** @brief Where ImGui keeps the window and dock layout. Empty keeps no file */
    std::filesystem::path IniFilePath{};
    ImGuiRenderer Renderer{ ImGuiRenderer::OfficialVulkan };
};

/**
 * @brief Dear ImGui on the official GLFW backend, and the official Vulkan backend (dynamic rendering) or imgui_loom.
 *
 * One instance owns the ImGui context, so at most one may exist at a time. Draw on the thread that owns the window.
 */
class ImGuiModule
{
public:
    explicit ImGuiModule(const ImGuiModuleCreateInfo& create_info);
    ~ImGuiModule();

    ImGuiModule(const ImGuiModule&) = delete;
    ImGuiModule& operator=(const ImGuiModule&) = delete;

    /** @brief Starts an ImGui frame. ImGui calls are valid until Render. */
    void BeginFrame();
    /** @brief OfficialVulkan only. Ends the ImGui frame and records its draws. The caller has begun dynamic rendering on
     *  cmd, with one color attachment of the ColorFormat given at creation. */
    void Render(const rhi::CommandBufferHandle& cmd);
    /** @brief Loom only. Ends the ImGui frame and returns its draw data, for imgui_loom::Renderer::Update. */
    [[nodiscard]] ImDrawData& EndFrame();
    /** @brief Call after the swapchain is recreated with another minimum image count. */
    void SetMinImageCount(uint32_t min_image_count);
    /** @brief Returns the loaded font slots. Every slot is non-null: missing files fall back to ImGui's default font. */
    [[nodiscard]] const ImGuiFontSet& Fonts() const noexcept;
    /** @brief Forwards one frame of InputSystem events into ImGuiIO. */
    void FeedInput(const input::InputFrame& frame);
    /** @brief Returns the capture flags corresponding to ImGui's current WantCapture state. */
    [[nodiscard]] input::CaptureFlags CaptureState() const noexcept;
    /** @brief True when an input event waits for the next BeginFrame, or the window size is not the last frame's. Valid
     *  between frames: the UI tick policy reads it to decide whether to begin a frame. */
    [[nodiscard]] bool HasPendingInput() const;
    /** @brief True when the last frame ended with an active item (a drag, a text field) or a moving window */
    [[nodiscard]] bool IsInteracting() const;

private:
    void feedPointerDown(ImGuiIO& io, const input::InputEvent& event);
    void feedPointerMove(ImGuiIO& io, const input::InputEvent& event);
    void feedPointerEnd(ImGuiIO& io, const input::InputEvent& event);

    ImGuiFontSet fonts{};
    // ImGui keeps a pointer to the path, so the module owns the string
    std::string iniFilePath{};
    void* window{ nullptr };
    ImGuiRenderer renderer{ ImGuiRenderer::Invalid };
    bool installedInputCallbacks{ false };
    bool pendingInput{ false };
    std::optional<int32_t> activeTouchPointerId{};
    bool activeTouchIsTouch{ false };
};

#endif // !DIAMOND_DOGS_IMGUI_MODULE_HPP
