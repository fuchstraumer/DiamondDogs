#pragma once
#ifndef DIAMOND_DOGS_OCEAN_LOOM_TOOLS_HPP
#define DIAMOND_DOGS_OCEAN_LOOM_TOOLS_HPP
#include "LoomKeys.hpp"
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string_view>

class ArcballCamera;
class ResourceContext;
class Swapchain;

namespace rhi
{
    class Device;
}

namespace agent
{
    class ReplySink;
}

namespace loom
{
    class Graph;
    class GraphBuilder;
    class RecordContext;
}

namespace ocean
{
    class OceanClock;
    struct OceanSettings;
}

namespace ocean_loom
{
    class OceanAmbiance;
    struct AmbianceSettings;

    enum class ValidationMode : uint8_t
    {
        Invalid = 0,
        Disabled = 1,
        Enabled = 2,
    };

    struct ExposureToolSettings
    {
        bool Auto{ true };
        float Ev{ 0.0f };
        float Speed{ 1.0f };
    };

    struct ToolHostContext
    {
        const rhi::Device& Device;
        ResourceContext& Resources;
        Swapchain& TargetSwapchain;
        ocean::OceanSettings& Settings;
        ocean::OceanClock& Clock;
        ArcballCamera& Camera;
        ExposureToolSettings& Exposure;
        AmbianceSettings& Ambiance;
        OceanAmbiance& AmbianceOutput;
        std::filesystem::path CaptureDirectory;
        std::optional<int32_t> ToolPort;
        ValidationMode Validation{ ValidationMode::Enabled };
    };

    // The names of the SURF_DEBUG_*, atmosphere and SSR debug modes, by index. The tools and the panel share them
    [[nodiscard]] std::span<const std::string_view> SurfaceDebugModeNames() noexcept;
    [[nodiscard]] std::span<const std::string_view> AtmosphereDebugModeNames() noexcept;
    [[nodiscard]] std::span<const std::string_view> SsrDebugModeNames() noexcept;

    // Owns the AgentTools server/registry and FrameCapture state for OceanFftLoom. All calls run on the frame thread.
    class OceanLoomTools
    {
    public:
        explicit OceanLoomTools(const ToolHostContext& context);
        ~OceanLoomTools();
        OceanLoomTools(const OceanLoomTools&) = delete;
        OceanLoomTools& operator=(const OceanLoomTools&) = delete;

        void AttachGraph(loom::Graph& graph);
        [[nodiscard]] bool StartServer();
        void StopServer();
        void FlushCaptures();
        // Runs one tool line (describe, get, set, call) against the registry; the answer goes to sink. Frame thread
        void RunLine(std::string_view line, agent::ReplySink& sink, int64_t request_id);

        void RegisterCapturePass(loom::GraphBuilder& graph, loom::AnchorKey after_ui);
        [[nodiscard]] static loom::PassKey CapturePassKey() noexcept;

        // Runs once per frame before graph.Tick: collects completed capture slots, advances waits/timings, and pumps
        // queued JSON-RPC requests.
        void BeginFrame(uint64_t frame_number, int32_t screen_width, int32_t screen_height);
        // Stamps the timeline value for any capture recorded during the frame that just submitted.
        void OnFrameSubmitted(uint64_t submit_value);

        [[nodiscard]] bool HasQueuedCapture() const noexcept;
        [[nodiscard]] bool CaptureHidesUi() const noexcept;
        [[nodiscard]] bool QuitRequested() const noexcept;
        [[nodiscard]] bool ConsumeSeaStateDirty() noexcept;
        [[nodiscard]] bool ConsumeAtmosphereDirty() noexcept;

        void RecordCapture(loom::RecordContext& context);
        void RecordManualExposure(loom::RecordContext& context);

    private:
        struct State;

        std::unique_ptr<State> state;
    };
}

#endif // !DIAMOND_DOGS_OCEAN_LOOM_TOOLS_HPP
