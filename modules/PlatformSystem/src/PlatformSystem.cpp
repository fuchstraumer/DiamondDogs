#include "PlatformSystem.hpp"
#include "ImageDataFormats.hpp"
#include "PlatformSystemImpl.hpp"
// will include linux or windows version based on CMake configuration
#include "PlatformDisplayInfo.hpp"
#include "PlatformTypes.hpp"
#include "Swapchain.hpp"
#include "PlatformSurface.hpp"
#include "ShowFileDialog.hpp"
// rhi
#include "Instance.hpp"
#include "Device.hpp"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <print>
#include <span>
#include <string>
#include <utility>

#include <vulkan/vulkan_core.h>
#define GLFW_INCLUDE_VULKAN
#include "GLFW/glfw3.h"

constexpr static ColorSpace k_DefaultColorSpace = ColorSpace::sRGB_Nonlinear;
constexpr static PresentMode k_DefaultPresentMode = PresentMode::VerticalSync;
constexpr static uint32_t k_DefaultSwapchainImageCount = 2;
constexpr static ImageFormat k_DefaultSDRFormat = CommonFormats::RGBA8_SRGB;
// for now, this format seems to be common in retrieved metadata from the system APIs
constexpr static ImageFormat k_DefaultHDRFormat = CommonFormats::HDR_A2R10G10B10;

static bool EnsureSurface(PlatformSystemImpl& impl, rhi::Instance* rhi_instance);

// Factory function
PlatformWindowSystem::PlatformWindowSystem(const PlatformWindowCreateInfo& create_info) : impl(std::make_unique<PlatformSystemImpl>(create_info))
{
}

PlatformWindowSystem::~PlatformWindowSystem()
{
    Destroy();
}

void PlatformWindowSystem::Destroy()
{
    if (!impl)
    {
        return;
    }
    // make sure swapchain is destroyed before surface, because otherwise validation layers will complain
    impl->ActiveSwapchain.reset();
    impl->ActiveSurface.reset();
    // dtor will get the rest
    impl.reset();
}

void PlatformWindowSystem::CreateDefaultSwapchain(rhi::Instance* rhi_instance, rhi::Device* rhi_device)
{
    if (!EnsureSurface(*impl, rhi_instance))
    {
        return;
    }

    if (impl->ActiveSwapchain)
    {
        DestroySwapchain();
    }

    const DisplayInfo& displayInfo = impl->ActiveDisplay;
    // an HDR color space needs VK_EXT_swapchain_colorspace, which the boot asks for as Wanted. Without it, SDR
    const bool hasColorSpaces = rhi_instance->HasExtension(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
    const bool enableHDR = displayInfo.ColorCapabilities.hdrEnabled && hasColorSpaces;

    SwapchainCreateInfo createInfo{};
    createInfo.RhiDevice = rhi_device;
    createInfo.PlatformWindowHandle = impl->Window;
    createInfo.VkSurfaceHandle = impl->ActiveSurface->GetVkSurface();
    createInfo.PlatformSystemPtr = this;
    createInfo.DisplayIndex = 0u;
    createInfo.MinImageCount = k_DefaultSwapchainImageCount;
    createInfo.SwapchainPresentMode = k_DefaultPresentMode;
    createInfo.RefreshRate = displayInfo.RefreshRateCapabilities.RefreshRate;
    createInfo.TryEnableHDR = enableHDR;
    createInfo.SwapchainFormat = enableHDR ? k_DefaultHDRFormat : k_DefaultSDRFormat;
    createInfo.DesiredColorSpace = enableHDR ? displayInfo.ColorCapabilities.DetectedColorSpace : k_DefaultColorSpace;
    createInfo.HdrColorCapabilities = displayInfo.ColorCapabilities;
    impl->ActiveSwapchain = std::make_unique<Swapchain>(createInfo);
}

std::vector<SurfaceFormatPair> PlatformWindowSystem::QuerySurfaceFormats(rhi::Instance* rhi_instance, rhi::Device* rhi_device)
{
    if (!EnsureSurface(*impl, rhi_instance))
    {
        return {};
    }

    SwapchainCreateInfo createInfo{};
    createInfo.RhiDevice = rhi_device;
    createInfo.VkSurfaceHandle = impl->ActiveSurface->GetVkSurface();

    return Swapchain::QuerySurfaceFormats(createInfo);
}

void PlatformWindowSystem::CreateSwapchainWithSurfaceFormat(rhi::Instance* rhi_instance, rhi::Device* rhi_device, const SurfaceFormatPair& surface_format)
{
    if (!EnsureSurface(*impl, rhi_instance))
    {
        return;
    }

    if (impl->ActiveSwapchain)
    {
        DestroySwapchain();
    }

    SwapchainCreateInfo createInfo{};
    createInfo.RhiDevice = rhi_device;
    createInfo.PlatformWindowHandle = impl->Window;
    createInfo.VkSurfaceHandle = impl->ActiveSurface->GetVkSurface();
    createInfo.PlatformSystemPtr = this;
    createInfo.DisplayIndex = 0u;
    createInfo.MinImageCount = k_DefaultSwapchainImageCount;
    createInfo.SwapchainPresentMode = k_DefaultPresentMode;
    createInfo.RefreshRate = impl->ActiveDisplay.RefreshRateCapabilities.RefreshRate;
    createInfo.HdrColorCapabilities = impl->ActiveDisplay.ColorCapabilities;
    createInfo.ExplicitSurfaceFormat = surface_format;
    impl->ActiveSwapchain = std::make_unique<Swapchain>(createInfo);
}

void PlatformWindowSystem::CreateSwapchain(const SwapchainCreateInfo& create_info)
{
    if (impl->ActiveSwapchain)
    {
        DestroySwapchain();
    }
    impl->ActiveSwapchain = std::make_unique<Swapchain>(create_info);
}

void PlatformWindowSystem::DestroySwapchain()
{
    if (impl->ActiveSwapchain)
    {
        impl->ActiveSwapchain.reset();
    }
}

SwapchainRecreateResult PlatformWindowSystem::RecreateSwapchain()
{
    return impl->ActiveSwapchain->Recreate();
}

const Swapchain* PlatformWindowSystem::GetActiveSwapchain() const noexcept
{
    return impl->ActiveSwapchain.get();
}

Swapchain* PlatformWindowSystem::GetActiveSwapchain() noexcept
{
    return impl->ActiveSwapchain.get();
}

// Accessors
const DisplayInfo& PlatformWindowSystem::GetActiveDisplayInfo() const noexcept
{
    return impl->ActiveDisplay;
}

void* PlatformWindowSystem::GetWindowHandle() const noexcept
{
    return impl->Window;
}

PresentMode PlatformWindowSystem::GetPresentMode() const noexcept
{
    return impl->ActiveSwapchain->PresentMode();
}

PlatformWindowMode PlatformWindowSystem::GetWindowMode() const noexcept
{
    return impl->WindowMode;
}

// Lifecycle methods
void PlatformWindowSystem::Update()
{
    impl->Update();
}

void PlatformWindowSystem::WaitForEvents()
{
    impl->WaitForEvents();
}

void PlatformWindowSystem::SetInputAssembler(input::FrameAssembler* assembler)
{
    impl->SetInputAssembler(assembler);
}

bool PlatformWindowSystem::ShouldWindowClose() const
{
    return glfwWindowShouldClose(impl->Window) != 0;
}

bool PlatformWindowSystem::IsHDREnabledOnSystem() noexcept
{
    // queries platform API to determine if HDR is enabled or supported on current config/hardware etc
    // note this does not mean the display or application is currently in HDR mode, just that platform support is enabled for it
    return IsHDRSupportedAndEnabled();
}

// Window and input management methods (mirroring deprecated RhiSystem functionality)
void PlatformWindowSystem::GetWindowSize(int& w, int& h) const
{
    glfwGetWindowSize(impl->Window, &w, &h);
}

void PlatformWindowSystem::SetWindowSize(int w, int h)
{
    glfwSetWindowSize(impl->Window, w, h);
}

void PlatformWindowSystem::GetWindowPos(int& x, int& y) const
{
    glfwGetWindowPos(impl->Window, &x, &y);
}

void PlatformWindowSystem::GetFramebufferSize(int& w, int& h) const
{
    glfwGetFramebufferSize(impl->Window, &w, &h);
}

void PlatformWindowSystem::SetWindowShouldClose(bool should_close)
{
    glfwSetWindowShouldClose(impl->Window, should_close ? GLFW_TRUE : GLFW_FALSE);
}

void PlatformWindowSystem::SetWindowTitle(std::string_view title)
{
    glfwSetWindowTitle(impl->Window, std::string{ title }.c_str());
}

FileDialogResult PlatformWindowSystem::AskOpenFile(const FileDialogParams& params)
{
    return ShowFileDialog(impl->Window, FileDialogKind::Open, params);
}

FileDialogResult PlatformWindowSystem::AskSaveFile(const FileDialogParams& params)
{
    return ShowFileDialog(impl->Window, FileDialogKind::Save, params);
}

DisplayInfo PlatformWindowSystem::GetPrimaryDisplayInfo() noexcept
{
    return RetrievePlatformPrimaryDisplayInfo();
}

std::span<const char* const> PlatformWindowSystem::RequiredInstanceExtensions() const noexcept
{
    uint32_t extensionCount = 0u;
    const char** extensions = glfwGetRequiredInstanceExtensions(&extensionCount);

    if (extensions == nullptr)
    {
        return {};
    }

    return std::span<const char* const>{ extensions, extensionCount };
}

bool PlatformWindowSystem::CreateSurface(rhi::Instance* rhi_instance)
{
    if (impl->ActiveSurface)
    {
        return impl->ActiveSurface->IsValid();
    }

    std::unique_ptr<PlatformSurface> surface = std::make_unique<PlatformSurface>(rhi_instance->Handle().Get(), impl->Window);

    if (!surface->IsValid())
    {
        return false;
    }

    impl->ActiveSurface = std::move(surface);
    return true;
}

void PlatformWindowSystem::DestroySurface()
{
    // the swapchain must go before its surface
    impl->ActiveSwapchain.reset();
    impl->ActiveSurface.reset();
}

uint64_t PlatformWindowSystem::GetSurfaceHandle() const noexcept
{
    if (!impl->ActiveSurface)
    {
        return 0u;
    }

    return impl->ActiveSurface->GetVkSurface();
}

static bool EnsureSurface(PlatformSystemImpl& impl, rhi::Instance* rhi_instance)
{
    if (impl.ActiveSurface)
    {
        return impl.ActiveSurface->IsValid();
    }

    std::unique_ptr<PlatformSurface> surface = std::make_unique<PlatformSurface>(rhi_instance->Handle().Get(), impl.Window);

    if (!surface->IsValid())
    {
        std::println(stderr, "PlatformWindowSystem: failed to create window surface");
        return false;
    }

    impl.ActiveSurface = std::move(surface);
    return true;
}
