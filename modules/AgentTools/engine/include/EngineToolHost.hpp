#pragma once
#ifndef DIAMOND_DOGS_AGENT_TOOLS_ENGINE_TOOL_HOST_HPP
#define DIAMOND_DOGS_AGENT_TOOLS_ENGINE_TOOL_HOST_HPP
#include "LoomKeys.hpp"
#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string_view>

class ResourceContext;
class Swapchain;

namespace rhi
{
    class Device;
}

namespace agent
{
    class ReplySink;
    class ToolRegistry;
}

namespace loom
{
    class Graph;
    class GraphBuilder;
    class RecordContext;
}

namespace agent::engine
{
enum class ValidationMode : uint8_t
{
    Invalid = 0,
    Disabled = 1,
    Enabled = 2,
};

enum class CaptureTargetKind : uint8_t
{
    Invalid = 0,
    Image = 1,
    Buffer = 2,
};

enum class CaptureTargetFormat : uint8_t
{
    Invalid = 0,
    Rgba16Float = 1,
    R32Float = 2,
    Depth32 = 3,
};

struct CameraState
{
    float YawDeg{ 0.0f };
    float PitchDeg{ 0.0f };
    float Distance{ 0.0f };
    std::array<float, 3> Target{};
};

struct CameraAdapter
{
    CameraState (*GetState)(void* user_data){ nullptr };
    void (*SetState)(void* user_data, float yaw_deg, float pitch_deg, float distance){ nullptr };
    void (*LookAt)(void* user_data,
                   const std::array<float, 3>& eye,
                   const std::array<float, 3>& target){ nullptr };
    void* UserData{ nullptr };
};

struct ClockState
{
    double Time{ 0.0 };
    bool Paused{ false };
    bool Repeatable{ false };
};

struct ClockAdapter
{
    ClockState (*GetState)(void* user_data){ nullptr };
    void (*SetPaused)(void* user_data, bool paused){ nullptr };
    void (*SetTime)(void* user_data, double time_seconds){ nullptr };
    void (*Step)(void* user_data, int32_t frames, double seconds){ nullptr };
    void (*SetRepeatable)(void* user_data, bool enabled){ nullptr };
    void* UserData{ nullptr };
};

struct CaptureTargetDesc
{
    std::string_view Name;
    CaptureTargetKind Kind{ CaptureTargetKind::Invalid };
    std::optional<loom::ResourceKey<loom::Image>> ImageKey{};
    std::optional<loom::ResourceKey<loom::Buffer>> BufferKey{};
    CaptureTargetFormat Format{ CaptureTargetFormat::Invalid };
    uint64_t BufferBytes{ 0u };
    std::string_view Dtype;
    int32_t Channels{ 0 };
    std::string_view ChannelNames;
    std::array<float, 4> ShowScale{};
    std::array<float, 4> ShowBias{};
    std::string_view Doc;
};

struct EngineToolHostConfig
{
    const rhi::Device& Device;
    ResourceContext& Resources;
    Swapchain& TargetSwapchain;
    loom::FrameTargetKey ScreenTarget;
    loom::PassKey CapturePass;
    CameraAdapter Camera{};
    ClockAdapter Clock{};
    std::span<const CaptureTargetDesc> CaptureTargets;
    std::filesystem::path CaptureDirectory;
    std::optional<int32_t> ToolPort;
    ValidationMode Validation{ ValidationMode::Enabled };
};

/** @brief Owns ToolRegistry, ToolServer, FrameCapture, and generic camera/frame/capture/graph/app commands.
 *  All calls run on the frame thread. */
class EngineToolHost
{
public:
    explicit EngineToolHost(const EngineToolHostConfig& config);
    ~EngineToolHost();

    EngineToolHost(const EngineToolHost&) = delete;
    EngineToolHost& operator=(const EngineToolHost&) = delete;

    /** @brief Mutable registry for registering application-specific objects and commands before FreezeRegistry(). */
    [[nodiscard]] agent::ToolRegistry& Registry() noexcept;
    void FreezeRegistry();

    void AttachGraph(loom::Graph& graph);
    [[nodiscard]] bool StartServer();
    void StopServer();
    void FlushCaptures();
    void RunLine(std::string_view line, agent::ReplySink& sink, int64_t request_id);

    void RegisterCapturePass(loom::GraphBuilder& graph, loom::AnchorKey after_ui);
    [[nodiscard]] loom::PassKey CapturePassKey() const noexcept;

    void BeginFrame(uint64_t frame_number, int32_t screen_width, int32_t screen_height);
    void OnFrameSubmitted(uint64_t submit_value);

    [[nodiscard]] bool HasQueuedCapture() const noexcept;
    [[nodiscard]] bool CaptureHidesUi() const noexcept;
    [[nodiscard]] bool QuitRequested() const noexcept;

    void RecordCapture(loom::RecordContext& context);

private:
    struct State;

    std::unique_ptr<State> state;
};
}

#endif // !DIAMOND_DOGS_AGENT_TOOLS_ENGINE_TOOL_HOST_HPP
