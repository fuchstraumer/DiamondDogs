#pragma once
#ifndef DIAMOND_DOGS_IMGUI_TEST_LOOM_RUN_HPP
#define DIAMOND_DOGS_IMGUI_TEST_LOOM_RUN_HPP
#include "DeviceRequirements.hpp"
#include "FrameCapture.hpp"
#include <cstdint>
#include <span>

class Swapchain;
struct WindowedBoot;

struct ImGuiRunOptions
{
    // -1: until the window closes
    int32_t FrameLimit{ -1 };
    bool Resize{ false };
    // the frame to write to a PNG, or -1 for no capture
    int32_t CaptureFrame{ -1 };
    // --stress: from ImGui frame k_StressFrame, more glyphs than the first atlas holds (ImGui makes a larger texture and
    // destroys the old one) and more vertices than the first buffer set holds (the set grows)
    bool Stress{ false };
};

// The test window's content. With fixed_text, no text changes from frame to frame, so two captures can be compared.
// From ImGui frame k_LateGlyphFrame, a line at a font size that no earlier frame used: ImGui bakes its glyphs then, into
// the atlas that exists, so the renderer gets texture updates and not only the first create.
inline constexpr int32_t k_LateGlyphFrame = 30;
inline constexpr int32_t k_StressFrame = 40;
void DrawTestUi(bool fixed_text, bool stress);

// The capture encoding of the swapchain's format and color space, as OceanFft chooses it
[[nodiscard]] capture::CaptureEncoding CaptureEncodingOf(const Swapchain& swapchain) noexcept;

// The device needs of the Loom backend: shader objects, and DrawIndirectCount
[[nodiscard]] std::span<const bootstrap::Need> LoomBackendNeeds() noexcept;

// --backend=loom: ImGuiModule with ImGuiRenderer::Loom, imgui_loom's draw pass into a persistent UI image (OnTrigger),
// and a composite onto the swapchain. Returns the exit code.
[[nodiscard]] int RunLoomBackend(WindowedBoot& boot, const ImGuiRunOptions& options);

#endif // !DIAMOND_DOGS_IMGUI_TEST_LOOM_RUN_HPP
