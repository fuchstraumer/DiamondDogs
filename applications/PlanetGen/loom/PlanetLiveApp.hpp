#pragma once
#ifndef DIAMOND_DOGS_PLANET_LOOM_LIVE_APP_HPP
#define DIAMOND_DOGS_PLANET_LOOM_LIVE_APP_HPP

#include "PlanetPresets.hpp"
#include "StepState.hpp"
#include <cstdint>
#include <filesystem>
#include <span>
#include <string_view>

namespace loom
{
    class Graph;
}

namespace planet_loom
{
    struct PlanetLiveOptions
    {
        std::filesystem::path CaptureDir;
        PlanetPreset Preset{ PlanetPreset::Reference };
        ShapingPreset Shaping{ ShapingPreset::Legacy };
        uint64_t Seed{ 42ull };
        uint32_t Order{ 7u };
        float Dt{ 0.5f };
        uint32_t Width{ 1024u };
        uint32_t Height{ 512u };
        uint32_t Mode{ 0u };
        uint32_t Projection{ 0u };
        bool Words{ false };
        bool ValidationFull{ true };
        bool Timestamps{ true };
        bool Telemetry{ false };
        bool PlumesEnabled{ true };
        bool StartPaused{ false };
        int32_t ToolPort{ -1 };
        int32_t FrameLimit{ -1 };
        bool Explain{ false };
        bool RiftEnabled{ false };
        bool ErosionEnabled{ false };
    };

    /** Returns the readable name of the compiled pass whose Loom GPU timer hash is `hash`, or "<unknown>". The name
     *  lives as long as `graph`. */
    [[nodiscard]] std::string_view PassNameForHash(const loom::Graph& graph, uint64_t hash);

    /** Runs windowed interactive PlanetGenLoom (swapchain present, ImGui HUD, and optional AgentTools server). */
    [[nodiscard]] int RunLivePlanetApp(std::span<char* const> arguments,
                                       const PlanetLiveOptions& options,
                                       const planet::HealpixInitialState& initial);

    /** Runs headless PlanetGenLoom AgentTools server (no window; supports step, reset, plumes, and capture). */
    [[nodiscard]] int RunHeadlessToolApp(std::span<char* const> arguments,
                                           const PlanetLiveOptions& options,
                                           const planet::HealpixInitialState& initial);
}

#endif // !DIAMOND_DOGS_PLANET_LOOM_LIVE_APP_HPP
