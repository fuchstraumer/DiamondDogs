#pragma once
#ifndef PLATFORM_SYSTEM_HPP
#define PLATFORM_SYSTEM_HPP
#include "FileDialog.hpp"
#include "PlatformTypes.hpp"
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

// PlatformSystem uses PImpl mostly to avoid any GLFW includes leaking into the public API
struct PlatformSystemImpl;
class Swapchain;

namespace input
{
    class FrameAssembler;
}

namespace rhi
{
    class Instance;
    class Device;
}

/**
 * @brief System that owns the core GLFW window and handles input events
 */
class PlatformWindowSystem
{

public:
    
    /** @brief Creates a window from `create_info` without creating a default surface or swapchain. */
    PlatformWindowSystem(const PlatformWindowCreateInfo& create_info);
    PlatformWindowSystem(const PlatformWindowSystem&) = delete;
    PlatformWindowSystem& operator=(const PlatformWindowSystem&) = delete;
    ~PlatformWindowSystem();

    void Destroy();

    /** @brief The instance extensions that a window surface needs on this platform, from
     * glfwGetRequiredInstanceExtensions. The names stay valid while this system exists. */
    [[nodiscard]] std::span<const char* const> RequiredInstanceExtensions() const noexcept;
    /** @brief Creates the window surface, before the physical device is chosen, so that device selection can check
     * present support. Returns false when the surface could not be created. Does nothing when a surface exists. */
    [[nodiscard]] bool CreateSurface(rhi::Instance* rhi_instance);
    /** @brief Destroys the swapchain, then the surface. Call it before the instance is destroyed. */
    void DestroySurface();
    /** @brief The VkSurfaceKHR handle as an integer, or 0 when no surface exists. */
    [[nodiscard]] uint64_t GetSurfaceHandle() const noexcept;

    // Default swapchain uses display info from window creation. Creates a surface if one does not exist yet.
    void CreateDefaultSwapchain(rhi::Instance* rhi_instance, rhi::Device* rhi_device);
    /** @brief Returns the pairs that the window's surface offers, in driver order. Creates the surface when the window has none.
     * The HDR pairs need `VK_EXT_swapchain_colorspace`. Returns an empty vector if surface creation fails. */
    [[nodiscard]] std::vector<SurfaceFormatPair> QuerySurfaceFormats(rhi::Instance* rhi_instance, rhi::Device* rhi_device);
    /** @brief Like CreateDefaultSwapchain, but with exactly `surface_format`, which must come from QuerySurfaceFormats.
     * Sets no HDR metadata. */
    void CreateSwapchainWithSurfaceFormat(rhi::Instance* rhi_instance, rhi::Device* rhi_device, const SurfaceFormatPair& surface_format);
    void CreateSwapchain(const SwapchainCreateInfo& create_info);
    void DestroySwapchain();
    /** @brief Recreates the active swapchain at the window's current size, with its last create info. Call it after
     * a present or acquire returns out of date or suboptimal, once the device has finished with the old images. */
    [[nodiscard]] SwapchainRecreateResult RecreateSwapchain();
    [[nodiscard]] const Swapchain* GetActiveSwapchain() const noexcept;
    /** @brief Returns the mutable swapchain, for Swapchain::SetHdrMetadata. */
    [[nodiscard]] Swapchain* GetActiveSwapchain() noexcept;

    /** @brief Sets the assembler that receives the input events of this window, or null to discard them. A non-null
     * assembler at once receives one focus event with the real focus state of the window. The caller keeps the
     * assembler alive until it passes null or destroys this system. Each frame, call
     * `assembler.StartFrame(); Update(); const InputFrame& frame = assembler.FinishFrame();`, because the GLFW
     * callbacks run inside Update. */
    void SetInputAssembler(input::FrameAssembler* assembler);

    /** @brief Display is chosen during window creation, and isn't managed by `DisplaySystem` as it's later in the init process. */
    [[nodiscard]] const DisplayInfo& GetActiveDisplayInfo() const noexcept;
    /** @brief Returns the window handle for the GLFWwindow attached to this platform window system instance. */
    [[nodiscard]] void* GetWindowHandle() const noexcept;
    /** @brief Returns the primary display information, as in the underlying video mode and hardware configuration. Can differ from what is active for the system and rendering, though. */
    static DisplayInfo GetPrimaryDisplayInfo() noexcept;

    /** @brief Returns active present mode for the current swapchain attached to this platform window system instance. */
    [[nodiscard]] PresentMode GetPresentMode() const noexcept;
    /** @brief Returns active windowing mode for the GLFWwindow attached to this platform window system instance. */
    [[nodiscard]] PlatformWindowMode GetWindowMode() const noexcept;

    // Lifecycle management methods
    void Update();
    void WaitForEvents();
    [[nodiscard]] bool ShouldWindowClose() const;

    // Window and input management (mirroring deprecated RhiSystem functionality)
    void GetWindowSize(int& w, int& h) const;
    void SetWindowSize(int w, int h);
    void GetWindowPos(int& x, int& y) const;
    void GetFramebufferSize(int& w, int& h) const;
    void SetWindowShouldClose(bool should_close);
    /** @brief Changes the text of the title bar. UTF-8. */
    void SetWindowTitle(std::string_view title);

    /** @brief Asks for an existing file with the system's own dialog. Blocks this thread until the author has answered: no
     * frame is drawn, and this window takes no input. Call it on the thread that created the window, outside of an ImGui
     * frame. */
    [[nodiscard]] FileDialogResult AskOpenFile(const FileDialogParams& params);
    /** @brief Asks where to save. The dialog itself asks before it returns the name of an existing file. Blocks as
     * AskOpenFile does. */
    [[nodiscard]] FileDialogResult AskSaveFile(const FileDialogParams& params);

    static bool IsHDREnabledOnSystem() noexcept;

private:

    std::unique_ptr<PlatformSystemImpl> impl;

};

#endif //!PLATFORM_SYSTEM_HPP
