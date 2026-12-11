#pragma once
#ifndef DIAMOND_DOGS_PLANET_VIEW_OPTIONS_HPP
#define DIAMOND_DOGS_PLANET_VIEW_OPTIONS_HPP
#include <expected>
#include <filesystem>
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
    };

    // Reads --capture=<dir> and --time-my=<t>; both are required. Returns the usage text with the error on failure.
    [[nodiscard]] std::expected<ViewOptions, std::string> ParseViewOptions(std::span<const std::string_view> arguments);
}

#endif // !DIAMOND_DOGS_PLANET_VIEW_OPTIONS_HPP
