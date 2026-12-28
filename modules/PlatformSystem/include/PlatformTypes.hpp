#pragma once
#ifndef DIAMOND_DOGS_PLATFORM_SYSTEM_TYPES_HPP
#define DIAMOND_DOGS_PLATFORM_SYSTEM_TYPES_HPP
#include "ImageDataFormats.hpp"
#include <cstdint>
#include <limits>
#include <optional>

namespace rhi
{
    class Device;
}

enum class PlatformWindowMode
{
    Invalid = 0,
    /** @brief Conventional bordered window with set initial dimensions */
    Windowed,
    /** @brief Exclusive fullscreen mode using a specific monitor */
    Fullscreen,
    /** @brief Borderless windowed mode that covers the entire screen */
    FullScreenWindowed,
    /** @brief Maximized windowed mode that fills the screen (excepting taskbar or other such OS primitives) but retains window borders */
    MaximizedWindowed
};

/** @brief Struct that allows setting and toggling GLFW window hints, currently. */
struct PlatformWindowBehaviorFlags
{
    bool Resizable = true;
    bool Moveable = true;
    bool Decorated = true;
    bool FocusOnShow = false;
    bool CenterMouse = false;
};

struct DisplayInfo;

struct PlatformWindowCreateInfo
{
    const char* WindowName;
    DisplayInfo* DisplayToUse; // if null, use primary display
    PlatformWindowMode DesiredWindowMode{ PlatformWindowMode::Windowed };
    uint32_t InitialWidth{ 800 };
    uint32_t InitialHeight{ 600 };
    uint32_t InitialPosX{ 0 };
    uint32_t InitialPosY{ 0 };
    float DesiredRefreshRate{ 0.0f }; // if 0.0f, use default or current refresh rate
    PlatformWindowBehaviorFlags BehaviorFlags;
    /** @brief Optional swapchain create info, if provided a swapchain will be created alongside the window using these parameters. */
    struct SwapchainCreateInfo* SwapchainInfo{ nullptr };
};

/** @brief Defines color space for a surface - note that this is not the same as a format.
 *  One format can support multiple colorspaces, as this is a tonemapping transform used for final rendering.
*/
enum class ColorSpace : uint16_t
{
    Invalid = 0,
    /** @brief Standard sRGB nonlinear encoded color space */
    sRGB_Nonlinear = 1 << 0,
    /** @brief High Dynamic Range Display P3 color space with nonlinear encoding */
    Display_P3_Nonlinear = 1 << 1,
    /** @brief Extended sRGB linear encoded color space */
    Extended_sRGB_Linear = 1 << 2,
    /** @brief HDR Display P3 color space with linear encoding */
    Display_P3_Linear = 1 << 3,
    DCI_P3_Nonlinear = 1 << 4,
    BT709_Linear = 1 << 5,
    BT709_Nonlinear = 1 << 6,
    BT2020_Linear = 1 << 7,
    /** @brief High Dynamic Range HDR10 color space with ST2084 (PQ) transfer function */
    HDR10_ST2084 = 1 << 8,
    /** @brief High Dynamic Range HDR10 with Hybrid Log-Gamma (HLG) transfer function */
    HDR10_HLG = 1 << 9,
    Extended_sRGB_Nonlinear = 1 << 10,
    PassThrough = 1 << 11,
    DisplayNativeAMD = 1 << 12
};

enum class PresentMode : uint8_t
{    
    Invalid = 0,
    /** @brief Immediate present mode. No buffering, high incidences of tearing.*/
    Immediate = 1,
    /** @brief Simple FIFO mode - vertical sync and double-buffering, effectively.*/
    VerticalSync = 2,
    /** @brief Relaxed FIFO mode - if a frame is missed, tearing is allowed. Efficient and most effective on mobile platforms.*/
    VerticalSyncRelaxed = 3,
    /** @brief Aliases to Vulkan's mailbox mode, which effectively becomes triple-buffering.*/
    VerticalSyncMailbox = 4,
    /** @brief Aliases to demand-refresh shared mode. Application may refresh as it wishes, but will also guarantee that it refreshes on a call to present.*/
    SharedDemandRefresh = 5,
    /** @brief Alias to the continued-refresh mode. Swapchain will continously refresh the contents of the screen as it sees fit, and makes no guarantee of a refresh upon a call to present.*/
    SharedContinuousRefresh = 6,
    /** @brief Alias to FIFO latest ready mode. */
    VerticalSyncLatestReady = 7
};

/** @brief Identifies which query produced a display value. */
enum class DisplayValueSource : uint8_t
{
    Invalid = 0,
    /** @brief Read from DXGI (`IDXGIOutput6::GetDesc1`). */
    Dxgi,
    /** @brief Parsed from the monitor's EDID. */
    Edid,
    /** @brief No query produced the value, so it contains a default. */
    Fallback
};

/** @brief HDR/WCG information as queried from appropriate platform APIs, before system and swapchain initialization. Informs further configuration and usage. */
struct DisplayColorCapabilities
{
    // HDR (High Dynamic Range) support
    bool hdrSupported{ false };
    bool hdrEnabled{ false };
    // true when Windows reports that policy limits advanced color on this display. Read only: nothing here changes display state.
    bool advancedColorLimitedByPolicy{ false };
    
    // WCG (Wide Color Gamut) support - can be independent of HDR
    bool wcgSupported{ false };
    bool wcgEnabled{ false };
    
    // Additional metadata
    float sdrWhiteLevel{ 80.0f }; // SDR white level in nits (80 nits is the default)
    uint32_t bitsPerColorChannel{ 8 };

    enum class ColorModes : uint8_t
    {
        Invalid = 0,
        SDR, // display referred color and luminance
        WCG, // scene referred color, display referred luminance
        HDR // scene referred color *and* luminance
    };
    ColorModes ColorMode{ ColorModes::Invalid };

    // Where MaxLuminance, MinLuminance and MaxAverageLuminance came from
    DisplayValueSource LuminanceSource{ DisplayValueSource::Invalid };
    // Where the primaries and the white point came from
    DisplayValueSource ChromaticitySource{ DisplayValueSource::Invalid };

    // Following parameters come from DXGI when it provides them, and from EDID otherwise. Manufacturer may not provide these, or they could be incorrect (spruced up, usually, to look better in marketing material)
    float MaxLuminance{ 0.0f }; // in nits
    float MinLuminance{ 0.0f }; // in nits
    float MaxAverageLuminance{ 0.0f }; // in nits

    // Chromaticity coordinates, if available from DXGI or EDID
    float RedPrimaryX{ 0.0f };
    float RedPrimaryY{ 0.0f };
    float GreenPrimaryX{ 0.0f };
    float GreenPrimaryY{ 0.0f };
    float BluePrimaryX{ 0.0f };
    float BluePrimaryY{ 0.0f };
    float WhitePointX{ 0.0f };
    float WhitePointY{ 0.0f };
    bool HasChromaticityData{ false };
    
    // Detected color space based on chromaticity analysis
    ColorSpace DetectedColorSpace{ ColorSpace::Invalid };
    float ColorSpaceConfidence{ 0.0f }; // 0.0 = no confidence, 1.0 = perfect match
    
    // Helper methods. Only really relevant on Win32, where these are separate capabilities
    bool IsFullAdvancedColorSupported() const { return hdrSupported && wcgSupported; }
    bool IsFullAdvancedColorEnabled() const { return hdrEnabled && wcgEnabled; }
    
    // Get human-readable name for detected color space
    const char* GetDetectedColorSpaceName() const;
    
    // Check if detected color space indicates wide color gamut capability
    bool HasWideColorGamut() const 
    { 
        return DetectedColorSpace == ColorSpace::Display_P3_Nonlinear ||
               DetectedColorSpace == ColorSpace::Display_P3_Linear ||
               DetectedColorSpace == ColorSpace::DCI_P3_Nonlinear ||
               DetectedColorSpace == ColorSpace::BT2020_Linear ||
               DetectedColorSpace == ColorSpace::HDR10_ST2084 ||
               DetectedColorSpace == ColorSpace::HDR10_HLG;
    }
};

/** @brief Describe the HDR support of the application as it is currently configured, after platform initialization.
 *  This is informed by 'DisplayColorCapabilities', which is queried before creating a window and swapchain.
 */
struct HDRCapabilities
{
    bool Supported{ false };
    bool Enabled{ false };
    float sdrWhiteLevel{ 80.0f }; // in nits
    uint32_t BitsPerColorChannel{ 8 };
    /** @brief Swapchain image format */
    ImageFormat SwapchainFormat{ ImageComponentFormats::Invalid, ImageDataType::UNorm };
    /** @brief Color space that was chosen during swapchain creation */
    ColorSpace ActiveColorSpace{ ColorSpace::sRGB_Nonlinear };
};

struct DisplayRefreshRateCapabilities
{
    float RefreshRate{ 0.0f }; // Exact refresh rate, queried from platform API
    bool IsInteger{ true }; // True if refresh rate is effectively an integer value
    float RoundedRefreshRate{ 0.0f }; // Rounded to nearest whole number
    // The vertical range from the EDID's range limits descriptor; 0 when unknown. Fixed-refresh displays list one too
    // (the timings they accept), so it does not prove VRR. With VRR, the active RefreshRate is the top of the window.
    float MinRefreshRate{ 0.0f };
    float MaxRefreshRate{ 0.0f };
    // The EDID says the display can refresh at a variable rate (EDID 1.4 continuous frequency, or a FreeSync block).
    // Whether the driver has it on is not known: a later settings popup can ask the user to turn it on.
    bool DeclaresAdaptiveSync{ false };
};

struct DisplayInfo
{
    uint32_t Width;
    uint32_t Height;
    DisplayColorCapabilities ColorCapabilities;
    DisplayRefreshRateCapabilities RefreshRateCapabilities;
};

/** @brief One image format and color space that a surface can present */
struct SurfaceFormatPair
{
    ImageFormat Format;
    ColorSpace Space;
};

/** @brief The static HDR metadata of a swapchain (VK_EXT_hdr_metadata), in nits and CIE 1931 xy */
struct SwapchainHdrMetadata
{
    float RedPrimaryX{ 0.0f };
    float RedPrimaryY{ 0.0f };
    float GreenPrimaryX{ 0.0f };
    float GreenPrimaryY{ 0.0f };
    float BluePrimaryX{ 0.0f };
    float BluePrimaryY{ 0.0f };
    float WhitePointX{ 0.0f };
    float WhitePointY{ 0.0f };
    float MaxLuminance{ 0.0f };
    float MinLuminance{ 0.0f };
    float MaxContentLightLevel{ 0.0f };
    float MaxFrameAverageLightLevel{ 0.0f };
};

struct SwapchainCreateInfo
{
    rhi::Device* RhiDevice{ nullptr };
    void* PlatformWindowHandle{ nullptr }; // GLFWwindow*
    uint64_t VkSurfaceHandle{ 0u };
    /** @brief Min image count for swapchain */
    uint32_t MinImageCount{ 2 };
    /** @brief Desired color space for the swapchain */
    ColorSpace DesiredColorSpace{ ColorSpace::sRGB_Nonlinear };
    /** @brief Optional image format to use for swapchain. If left to invalid default values, will auto-choose format: does not enable HDR */
    ImageFormat SwapchainFormat{ ImageComponentFormats::Invalid, ImageDataType::UNorm };
    /** @brief When set, the swapchain uses exactly this pair and ignores the other format fields. Creation fails
     * (leaving GetNativeHandle() null or returning SwapchainRecreateResult::Invalid) when the surface does not offer it.
     * The caller sets the HDR metadata with `Swapchain::SetHdrMetadata`. */
    std::optional<SurfaceFormatPair> ExplicitSurfaceFormat{ std::nullopt };
    /** @brief Presentation mode/VSync mode to attempt to apply to this swapchain. Will choose "best" option if left to default. */
    PresentMode SwapchainPresentMode{ PresentMode::Invalid };
    /** @brief If set to true, will ensure HDR is supported and enabled for this swapchain. Compatible with blank/default `DesiredColorSpace` and `SwapchainFormat`.
     * If those are set to specific HDR-capable values, will attempt to use those instead. */
    bool TryEnableHDR{ false };
    float RefreshRate{ 0.0f };
    /** @brief Index of the monitor/display used with this window. Will be used to query the platform system for dimensional info. Default value of is UINT32_MAX, which means just use the "primary" display if not changed. */
    uint32_t DisplayIndex{ std::numeric_limits<uint32_t>::max() };
    /** @brief If `TryEnableHDR` is true, this passes on the color capabilities to use for HDR configuration. Will be used to decide on a color space and set HDR metadata */
    DisplayColorCapabilities HdrColorCapabilities{};
    /** @brief Pointer to the platform system this display swapchain will be a child of. */
    void* PlatformSystemPtr{ nullptr };
};

enum class SwapchainRecreateResult : uint8_t
{
    Invalid = 0,
    Success = 1,
    /** @brief The surface has no area, because the window is minimized. The old swapchain is kept: retry once the
     * window has a size again. */
    SurfaceHasZeroArea = 2,
};


#endif //!DIAMOND_DOGS_PLATFORM_SYSTEM_TYPES_HPP