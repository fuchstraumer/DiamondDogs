#pragma once
#ifndef DIAMOND_DOGS_PLANET_VIEW_OPTIONS_HPP
#define DIAMOND_DOGS_PLANET_VIEW_OPTIONS_HPP
#include "PlanetCamera.hpp"
#include <array>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace planet_view
{
    struct ViewOptions
    {
        // A PlanetGen capture folder with raw_frames.json (PlanetContinuumSphere --dump-raw-window=A,B)
        std::filesystem::path CaptureDir;
        // The simulation time to show; the nearest raw frame is used
        double TimeMy;
        // --frames=N: exit after N submitted frames; 0 runs until the window closes
        int32_t FrameLimit;
        // --validation=off turns the Vulkan validation layers off
        bool Validation;
        // --screenshot-frame=N: writes the screen of frame N to captures/planetview_<N>.png
        std::optional<int32_t> ScreenshotFrame;
        // --sky=<path>: the star background, a BC6H cube map (megapack cube); without it the sky above the
        // atmosphere is black
        std::optional<std::filesystem::path> SkyCube;
        // --camera=lat,lon,distance_km,heading,tilt (degrees): the start pose; without it the app's default view
        std::optional<CameraPose> Camera;
        // --gpu-timings: print each pass's mean GPU time at exit (frames after the first 60)
        bool GpuTimings;
        // --overlay=rivers|basins|depressions: the drainage overlay at start, as TerrainOverlay values (0: none)
        uint32_t Overlay;
        // --sun=lat,lon (degrees): the subsolar point at start; without it 15, 30
        std::optional<std::array<double, 2>> Sun;
        // --exposure=EV: the exposure at start; without it 0
        std::optional<double> ExposureEv;
    };

    // Reads --capture=<dir> and --time-my=<t> (both required), and --frames=N, --validation=off and
    // --screenshot-frame=N, --sky=<path>, --camera=<pose>, --gpu-timings and --overlay=<name>. Returns the usage text with the error on failure.
    [[nodiscard]] std::expected<ViewOptions, std::string> ParseViewOptions(std::span<const std::string_view> arguments);
}

#endif // !DIAMOND_DOGS_PLANET_VIEW_OPTIONS_HPP
