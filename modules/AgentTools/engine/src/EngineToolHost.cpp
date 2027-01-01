#include "EngineToolHost.hpp"
#include "CompiledGraph.hpp"
#include "Declarations.hpp"
#include "Device.hpp"
#include "FrameCapture.hpp"
#include "FrameTarget.hpp"
#include "GpuTimers.hpp"
#include "GpuTiming.hpp"
#include "GraphBuilder.hpp"
#include "ImageDataFormats.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "PassStatements.hpp"
#include "PlatformTypes.hpp"
#include "RecordContext.hpp"
#include "ResourceContext.hpp"
#include "ResourceTypes.hpp"
#include "RhiFlags.hpp"
#include "RhiHandle.hpp"
#include "Swapchain.hpp"
#include "ToolLine.hpp"
#include "ToolRegistry.hpp"
#include "ToolReply.hpp"
#include "ToolResult.hpp"
#include "ToolServer.hpp"
#include "reflect/Describe.hpp"
#include "utility/Delegate.hpp"
#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <format>
#include <iostream>
#include <memory>
#include <optional>
#include <ratio>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>
#include <vulkan/vulkan_core.h>

namespace agent::engine
{
    namespace
    {
        constexpr int32_t k_CaptureSlots = 4;
        constexpr int32_t k_DefaultSettleFrames = 2;
        constexpr int32_t k_MaxToolRequestsPerFrame = 32;
        constexpr size_t k_MaxCaptureNameLength = 64u;

#ifdef NDEBUG
        constexpr bool k_OptimizedBuild = true;
#else
        constexpr bool k_OptimizedBuild = false;
#endif

        struct CameraReply
        {
            float Yaw{ 0.0f };
            float Pitch{ 0.0f };
            float Distance{ 0.0f };
            std::array<float, 3> Target{};
        };

        struct CameraSetParams
        {
            float Yaw{ 0.0f };
            float Pitch{ 0.0f };
            float Distance{ 0.0f };
        };

        struct CameraLookAtParams
        {
            std::array<float, 3> Eye{};
            std::array<float, 3> Target{};
        };

        struct FrameReply
        {
            uint64_t Frame{ 0u };
            float SimulationTime{ 0.0f };
            bool Paused{ false };
            bool Repeatable{ false };
            int32_t ScreenWidth{ 0 };
            int32_t ScreenHeight{ 0 };
        };

        struct FrameWaitParams
        {
            int32_t Frames{ 0 };
        };

        struct FramePauseParams
        {
            bool Paused{ false };
        };

        struct FrameTimeParams
        {
            double Time{ 0.0 };
            int32_t SettleFrames{ k_DefaultSettleFrames };
        };

        struct FrameStepParams
        {
            int32_t Frames{ 0 };
            double Seconds{ 0.0 };
            int32_t SettleFrames{ k_DefaultSettleFrames };
        };

        struct FrameRepeatableParams
        {
            bool Enabled{ false };
        };

        struct CaptureScreenParams
        {
            int32_t Downsample{ 4 };
            bool HideUi{ true };
            std::string Name;
        };

        struct CaptureRegionParams
        {
            int32_t X{ 0 };
            int32_t Y{ 0 };
            int32_t Width{ 0 };
            int32_t Height{ 0 };
            bool HideUi{ true };
            std::string Name;
        };

        struct CapturePixelParams
        {
            int32_t X{ 0 };
            int32_t Y{ 0 };
            bool HideUi{ true };
        };

        struct CaptureImageReply
        {
            std::string Path;
            int32_t Width{ 0 };
            int32_t Height{ 0 };
            int32_t ScreenWidth{ 0 };
            int32_t ScreenHeight{ 0 };
            uint64_t Frame{ 0u };
        };

        struct CapturePixelReply
        {
            uint64_t Frame{ 0u };
            std::array<float, 3> LinearRgb{};
            std::array<int32_t, 3> Srgb8{};
            std::string Raw;
            std::string Encoding;
        };

        struct CaptureTargetParams
        {
            std::string Target;
            std::string Name;
        };

        struct CaptureTargetReply
        {
            std::string Path;
            std::string Target;
            std::string Dtype;
            int32_t Width{ 0 };
            int32_t Height{ 0 };
            int32_t Channels{ 0 };
            std::string ChannelNames;
            uint64_t Bytes{ 0u };
            std::array<float, 4> ShowScale{};
            std::array<float, 4> ShowBias{};
            std::string Doc;
            uint64_t Frame{ 0u };
        };

        struct FrameTimingsParams
        {
            int32_t Frames{ 0 };
        };

        struct GraphExplainReply
        {
            std::string Text;
        };

        struct GpuTimingStats
        {
            int32_t Frames{ 0 };
            double MedianUs{ 0.0 };
            double MeanUs{ 0.0 };
            double MinUs{ 0.0 };
            double MaxUs{ 0.0 };
            std::vector<float> SamplesUs;
        };

        struct GpuScopeTiming
        {
            std::string Name;
            std::string Queue;
            int32_t Depth{ 0 };
            GpuTimingStats Time;
        };

        struct FrameTimingsReply
        {
            int32_t Frames{ 0 };
            uint64_t FirstFrame{ 0u };
            uint64_t LastFrame{ 0u };
            int32_t AsyncSubmissions{ 0 };
            double FrameIntervalUs{ 0.0 };
            GpuTimingStats Busy;
            bool Optimized{ false };
            bool Validation{ false };
            bool Paused{ false };
            bool Repeatable{ false };
            int32_t ScreenWidth{ 0 };
            int32_t ScreenHeight{ 0 };
            uint64_t DroppedScopes{ 0u };
            uint64_t DroppedBlocks{ 0u };
            uint64_t LostBlocks{ 0u };
            std::vector<GpuScopeTiming> Scopes;
        };

        [[nodiscard]] bool EqualsIgnoreCase(std::string_view left, std::string_view right) noexcept;
        [[nodiscard]] std::optional<int32_t> FindCaptureTarget(std::span<const CaptureTargetDesc> targets,
                                                               std::string_view name) noexcept;
        [[nodiscard]] std::string CaptureTargetChoices(std::span<const CaptureTargetDesc> targets);
        [[nodiscard]] bool IsSafeCaptureName(std::string_view name) noexcept;
        [[nodiscard]] std::string_view EncodingName(capture::CaptureEncoding encoding) noexcept;
        [[nodiscard]] std::optional<capture::CaptureEncoding> CaptureEncodingFor(ImageFormat format,
                                                                                 ColorSpace color_space) noexcept;
        [[nodiscard]] GpuTimingStats SummarizeTimings(std::vector<float> samples_us);
        [[nodiscard]] ImageFormat ToImageFormat(CaptureTargetFormat format) noexcept;
        [[nodiscard]] rhi::ImageAspect ToImageAspect(CaptureTargetFormat format) noexcept;
    }
}

template<>
struct foundation::reflect::Describe<agent::engine::CameraReply>
{
    using T = agent::engine::CameraReply;

    static constexpr std::string_view Name{ "engine.CameraReply" };
    static constexpr std::tuple Fields
    {
        Field<T, float>{ "Yaw", &T::Yaw, { .Unit = "deg" } },
        Field<T, float>{ "Pitch", &T::Pitch, { .Unit = "deg" } },
        Field<T, float>{ "Distance", &T::Distance, { .Unit = "m" } },
        Field<T, std::array<float, 3>>{ "Target", &T::Target, { .Unit = "m" } },
    };
};

template<>
struct foundation::reflect::Describe<agent::engine::CameraSetParams>
{
    using T = agent::engine::CameraSetParams;

    static constexpr std::string_view Name{ "engine.CameraSetParams" };
    static constexpr std::tuple Fields
    {
        Field<T, float>{ "Yaw", &T::Yaw, { .Unit = "deg", .Required = true } },
        Field<T, float>
        {
            "Pitch",
            &T::Pitch,
            { .Unit = "deg", .Range = FieldRange{ -90.0, 90.0 }, .Required = true },
        },
        Field<T, float>
        {
            "Distance",
            &T::Distance,
            { .Unit = "m", .Range = FieldRange{ 2.0, 20000.0 }, .Required = true },
        },
    };
};

template<>
struct foundation::reflect::Describe<agent::engine::CameraLookAtParams>
{
    using T = agent::engine::CameraLookAtParams;

    static constexpr std::string_view Name{ "engine.CameraLookAtParams" };
    static constexpr std::tuple Fields
    {
        Field<T, std::array<float, 3>>{ "Eye", &T::Eye, { .Unit = "m", .Required = true } },
        Field<T, std::array<float, 3>>{ "Target", &T::Target, { .Unit = "m", .Required = true } },
    };
};

template<>
struct foundation::reflect::Describe<agent::engine::FrameReply>
{
    using T = agent::engine::FrameReply;

    static constexpr std::string_view Name{ "engine.FrameReply" };
    static constexpr std::tuple Fields
    {
        Field<T, uint64_t>{ "Frame", &T::Frame },
        Field<T, float>{ "SimulationTime", &T::SimulationTime, { .Unit = "s" } },
        Field<T, bool>{ "Paused", &T::Paused },
        Field<T, bool>{ "Repeatable", &T::Repeatable },
        Field<T, int32_t>{ "ScreenWidth", &T::ScreenWidth, { .Unit = "px" } },
        Field<T, int32_t>{ "ScreenHeight", &T::ScreenHeight, { .Unit = "px" } },
    };
};

template<>
struct foundation::reflect::Describe<agent::engine::FrameWaitParams>
{
    using T = agent::engine::FrameWaitParams;

    static constexpr std::string_view Name{ "engine.FrameWaitParams" };
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>
        {
            "Frames",
            &T::Frames,
            { .Range = FieldRange{ 0.0, 100000.0 }, .Required = true },
        },
    };
};

template<>
struct foundation::reflect::Describe<agent::engine::FramePauseParams>
{
    using T = agent::engine::FramePauseParams;

    static constexpr std::string_view Name{ "engine.FramePauseParams" };
    static constexpr std::tuple Fields
    {
        Field<T, bool>{ "Paused", &T::Paused, { .Required = true } },
    };
};

template<>
struct foundation::reflect::Describe<agent::engine::FrameTimeParams>
{
    using T = agent::engine::FrameTimeParams;

    static constexpr std::string_view Name{ "engine.FrameTimeParams" };
    static constexpr std::tuple Fields
    {
        Field<T, double>
        {
            "Time",
            &T::Time,
            { .Unit = "s", .Range = FieldRange{ 0.0, 100000.0 }, .Required = true },
        },
        Field<T, int32_t>
        {
            "SettleFrames",
            &T::SettleFrames,
            { .Range = FieldRange{ 0.0, 1000.0 } },
        },
    };
};

template<>
struct foundation::reflect::Describe<agent::engine::FrameStepParams>
{
    using T = agent::engine::FrameStepParams;

    static constexpr std::string_view Name{ "engine.FrameStepParams" };
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>
        {
            "Frames",
            &T::Frames,
            { .Range = FieldRange{ 1.0, 10000.0 }, .Required = true },
        },
        Field<T, double>
        {
            "Seconds",
            &T::Seconds,
            { .Unit = "s", .Range = FieldRange{ 1.0e-6, 10.0 }, .Required = true },
        },
        Field<T, int32_t>
        {
            "SettleFrames",
            &T::SettleFrames,
            { .Range = FieldRange{ 0.0, 1000.0 } },
        },
    };
};

template<>
struct foundation::reflect::Describe<agent::engine::FrameRepeatableParams>
{
    using T = agent::engine::FrameRepeatableParams;

    static constexpr std::string_view Name{ "engine.FrameRepeatableParams" };
    static constexpr std::tuple Fields
    {
        Field<T, bool>{ "Enabled", &T::Enabled, { .Required = true } },
    };
};

template<>
struct foundation::reflect::Describe<agent::engine::CaptureScreenParams>
{
    using T = agent::engine::CaptureScreenParams;

    static constexpr std::string_view Name{ "engine.CaptureScreenParams" };
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>{ "Downsample", &T::Downsample, { .Range = FieldRange{ 1.0, 16.0 } } },
        Field<T, bool>{ "HideUi", &T::HideUi },
        Field<T, std::string>{ "Name", &T::Name },
    };
};

template<>
struct foundation::reflect::Describe<agent::engine::CaptureRegionParams>
{
    using T = agent::engine::CaptureRegionParams;

    static constexpr std::string_view Name{ "engine.CaptureRegionParams" };
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>{ "X", &T::X, { .Unit = "px", .Required = true } },
        Field<T, int32_t>{ "Y", &T::Y, { .Unit = "px", .Required = true } },
        Field<T, int32_t>{ "Width", &T::Width, { .Unit = "px", .Required = true } },
        Field<T, int32_t>{ "Height", &T::Height, { .Unit = "px", .Required = true } },
        Field<T, bool>{ "HideUi", &T::HideUi },
        Field<T, std::string>{ "Name", &T::Name },
    };
};

template<>
struct foundation::reflect::Describe<agent::engine::CapturePixelParams>
{
    using T = agent::engine::CapturePixelParams;

    static constexpr std::string_view Name{ "engine.CapturePixelParams" };
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>{ "X", &T::X, { .Unit = "px", .Required = true } },
        Field<T, int32_t>{ "Y", &T::Y, { .Unit = "px", .Required = true } },
        Field<T, bool>{ "HideUi", &T::HideUi },
    };
};

template<>
struct foundation::reflect::Describe<agent::engine::CaptureImageReply>
{
    using T = agent::engine::CaptureImageReply;

    static constexpr std::string_view Name{ "engine.CaptureImageReply" };
    static constexpr std::tuple Fields
    {
        Field<T, std::string>{ "Path", &T::Path },
        Field<T, int32_t>{ "Width", &T::Width, { .Unit = "px" } },
        Field<T, int32_t>{ "Height", &T::Height, { .Unit = "px" } },
        Field<T, int32_t>{ "ScreenWidth", &T::ScreenWidth, { .Unit = "px" } },
        Field<T, int32_t>{ "ScreenHeight", &T::ScreenHeight, { .Unit = "px" } },
        Field<T, uint64_t>{ "Frame", &T::Frame },
    };
};

template<>
struct foundation::reflect::Describe<agent::engine::CapturePixelReply>
{
    using T = agent::engine::CapturePixelReply;

    static constexpr std::string_view Name{ "engine.CapturePixelReply" };
    static constexpr std::tuple Fields
    {
        Field<T, uint64_t>{ "Frame", &T::Frame },
        Field<T, std::array<float, 3>>{ "LinearRgb", &T::LinearRgb },
        Field<T, std::array<int32_t, 3>>{ "Srgb8", &T::Srgb8 },
        Field<T, std::string>{ "Raw", &T::Raw },
        Field<T, std::string>{ "Encoding", &T::Encoding },
    };
};

template<>
struct foundation::reflect::Describe<agent::engine::CaptureTargetParams>
{
    using T = agent::engine::CaptureTargetParams;

    static constexpr std::string_view Name{ "engine.CaptureTargetParams" };
    static constexpr std::tuple Fields
    {
        Field<T, std::string>{ "Target", &T::Target, { .Required = true } },
        Field<T, std::string>{ "Name", &T::Name },
    };
};

template<>
struct foundation::reflect::Describe<agent::engine::CaptureTargetReply>
{
    using T = agent::engine::CaptureTargetReply;

    static constexpr std::string_view Name{ "engine.CaptureTargetReply" };
    static constexpr std::tuple Fields
    {
        Field<T, std::string>{ "Path", &T::Path },
        Field<T, std::string>{ "Target", &T::Target },
        Field<T, std::string>{ "Dtype", &T::Dtype },
        Field<T, int32_t>{ "Width", &T::Width, { .Unit = "px" } },
        Field<T, int32_t>{ "Height", &T::Height, { .Unit = "px" } },
        Field<T, int32_t>{ "Channels", &T::Channels },
        Field<T, std::string>{ "ChannelNames", &T::ChannelNames },
        Field<T, uint64_t>{ "Bytes", &T::Bytes },
        Field<T, std::array<float, 4>>{ "ShowScale", &T::ShowScale },
        Field<T, std::array<float, 4>>{ "ShowBias", &T::ShowBias },
        Field<T, std::string>{ "Doc", &T::Doc },
        Field<T, uint64_t>{ "Frame", &T::Frame },
    };
};

template<>
struct foundation::reflect::Describe<agent::engine::FrameTimingsParams>
{
    using T = agent::engine::FrameTimingsParams;

    static constexpr std::string_view Name{ "engine.FrameTimingsParams" };
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>
        {
            "Frames",
            &T::Frames,
            { .Range = FieldRange{ 1.0, 1000.0 }, .Required = true },
        },
    };
};

template<>
struct foundation::reflect::Describe<agent::engine::GraphExplainReply>
{
    using T = agent::engine::GraphExplainReply;

    static constexpr std::string_view Name{ "engine.GraphExplainReply" };
    static constexpr std::tuple Fields
    {
        Field<T, std::string>{ "Text", &T::Text },
    };
};

template<>
struct foundation::reflect::Describe<agent::engine::GpuTimingStats>
{
    using T = agent::engine::GpuTimingStats;

    static constexpr std::string_view Name{ "engine.GpuTimingStats" };
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>{ "Frames", &T::Frames },
        Field<T, double>{ "MedianUs", &T::MedianUs, { .Unit = "us" } },
        Field<T, double>{ "MeanUs", &T::MeanUs, { .Unit = "us" } },
        Field<T, double>{ "MinUs", &T::MinUs, { .Unit = "us" } },
        Field<T, double>{ "MaxUs", &T::MaxUs, { .Unit = "us" } },
        Field<T, std::vector<float>>{ "SamplesUs", &T::SamplesUs, { .Unit = "us" } },
    };
};

template<>
struct foundation::reflect::Describe<agent::engine::GpuScopeTiming>
{
    using T = agent::engine::GpuScopeTiming;

    static constexpr std::string_view Name{ "engine.GpuScopeTiming" };
    static constexpr std::tuple Fields
    {
        Field<T, std::string>{ "Name", &T::Name },
        Field<T, std::string>{ "Queue", &T::Queue },
        Field<T, int32_t>{ "Depth", &T::Depth },
        Field<T, agent::engine::GpuTimingStats>{ "Time", &T::Time },
    };
};

template<>
struct foundation::reflect::Describe<agent::engine::FrameTimingsReply>
{
    using T = agent::engine::FrameTimingsReply;

    static constexpr std::string_view Name{ "engine.FrameTimingsReply" };
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>{ "Frames", &T::Frames },
        Field<T, uint64_t>{ "FirstFrame", &T::FirstFrame },
        Field<T, uint64_t>{ "LastFrame", &T::LastFrame },
        Field<T, int32_t>{ "AsyncSubmissions", &T::AsyncSubmissions },
        Field<T, double>{ "FrameIntervalUs", &T::FrameIntervalUs, { .Unit = "us" } },
        Field<T, agent::engine::GpuTimingStats>{ "Busy", &T::Busy },
        Field<T, bool>{ "Optimized", &T::Optimized },
        Field<T, bool>{ "Validation", &T::Validation },
        Field<T, bool>{ "Paused", &T::Paused },
        Field<T, bool>{ "Repeatable", &T::Repeatable },
        Field<T, int32_t>{ "ScreenWidth", &T::ScreenWidth, { .Unit = "px" } },
        Field<T, int32_t>{ "ScreenHeight", &T::ScreenHeight, { .Unit = "px" } },
        Field<T, uint64_t>{ "DroppedScopes", &T::DroppedScopes },
        Field<T, uint64_t>{ "DroppedBlocks", &T::DroppedBlocks },
        Field<T, uint64_t>{ "LostBlocks", &T::LostBlocks },
        Field<T, std::vector<agent::engine::GpuScopeTiming>>{ "Scopes", &T::Scopes },
    };
};

namespace agent::engine
{
struct EngineToolHost::State
{
    using CaptureToken = std::variant<agent::ReplyToken<CaptureImageReply>,
                                      agent::ReplyToken<CapturePixelReply>,
                                      agent::ReplyToken<CaptureTargetReply>>;
    using TargetSource = std::variant<capture::CaptureSource, capture::BufferCaptureSource>;

    struct PendingWait
    {
        int32_t FramesLeft{ 0 };
        agent::ReplyToken<FrameReply> Token;
    };

    struct QueuedCapture
    {
        int32_t X{ 0 };
        int32_t Y{ 0 };
        int32_t Width{ 0 };
        int32_t Height{ 0 };
        int32_t Downsample{ 1 };
        bool HideUi{ true };
        bool Pixel{ false };
        int32_t TargetIndex{ -1 };
        std::string Name;
        CaptureToken Token;
    };

    struct CaptureInFlight
    {
        uint64_t Ticket{ 0u };
        uint64_t Frame{ 0u };
        int32_t ScreenWidth{ 0 };
        int32_t ScreenHeight{ 0 };
        int32_t TargetIndex{ -1 };
        int32_t TargetWidth{ 0 };
        int32_t TargetHeight{ 0 };
        capture::CaptureEncoding Encoding{ capture::CaptureEncoding::sRGB };
        CaptureToken Token;
    };

    struct ScopeSamples
    {
        uint64_t Hash{ 0u };
        int32_t Depth{ 0 };
        std::vector<float> SamplesUs;
    };

    struct PendingTimings
    {
        int32_t FramesWanted{ 0 };
        uint64_t FirstSubmission{ 0u };
        uint64_t FirstFrame{ 0u };
        uint64_t LastFrame{ 0u };
        int32_t FramesTaken{ 0 };
        uint64_t DroppedScopes{ 0u };
        std::chrono::steady_clock::time_point Started{};
        std::optional<std::chrono::steady_clock::time_point> Ended;
        std::vector<float> BusyUs;
        std::vector<ScopeSamples> Scopes;
        agent::ReplyToken<FrameTimingsReply> Token;
    };

    struct CameraGetCommand
    {
        static constexpr std::string_view Name{ "camera.get" };
        static constexpr std::string_view Doc{ "Returns the orbit camera." };
        using Params = agent::NoParams;
        using Reply = CameraReply;

        void Run(const Params& params, agent::ReplyToken<Reply> token)
        {
            static_cast<void>(params);
            token.Complete(Host.readCamera());
        }

        State& Host;
    };

    struct CameraSetCommand
    {
        static constexpr std::string_view Name{ "camera.set" };
        static constexpr std::string_view Doc{ "Sets the orbit around the current target, and returns the camera." };
        using Params = CameraSetParams;
        using Reply = CameraReply;

        void Run(const Params& params, agent::ReplyToken<Reply> token)
        {
            if (Host.Camera.SetState != nullptr)
            {
                Host.Camera.SetState(Host.Camera.UserData, params.Yaw, params.Pitch, params.Distance);
            }

            token.Complete(Host.readCamera());
        }

        State& Host;
    };

    struct CameraLookAtCommand
    {
        static constexpr std::string_view Name{ "camera.lookat" };
        static constexpr std::string_view Doc{ "Places the camera at Eye, looking at Target, and returns the camera." };
        using Params = CameraLookAtParams;
        using Reply = CameraReply;

        void Run(const Params& params, agent::ReplyToken<Reply> token)
        {
            if (Host.Camera.LookAt != nullptr)
            {
                Host.Camera.LookAt(Host.Camera.UserData, params.Eye, params.Target);
            }

            token.Complete(Host.readCamera());
        }

        State& Host;
    };

    struct FrameInfoCommand
    {
        static constexpr std::string_view Name{ "frame.info" };
        static constexpr std::string_view Doc{ "Returns the frame number and the simulation time." };
        using Params = agent::NoParams;
        using Reply = FrameReply;

        void Run(const Params& params, agent::ReplyToken<Reply> token)
        {
            static_cast<void>(params);
            token.Complete(Host.readFrame());
        }

        State& Host;
    };

    struct FrameWaitCommand
    {
        static constexpr std::string_view Name{ "frame.wait" };
        static constexpr std::string_view Doc{ "Replies after this many frames." };
        using Params = FrameWaitParams;
        using Reply = FrameReply;

        void Run(const Params& params, agent::ReplyToken<Reply> token)
        {
            if (params.Frames == 0)
            {
                token.Complete(Host.readFrame());
                return;
            }

            Host.Waits.push_back(PendingWait{ .FramesLeft = params.Frames, .Token = std::move(token) });
        }

        State& Host;
    };

    struct FramePauseCommand
    {
        static constexpr std::string_view Name{ "frame.pause" };
        static constexpr std::string_view Doc{ "Stops or starts the simulation clock." };
        using Params = FramePauseParams;
        using Reply = FrameReply;

        void Run(const Params& params, agent::ReplyToken<Reply> token)
        {
            if (Host.Clock.SetPaused != nullptr)
            {
                Host.Clock.SetPaused(Host.Clock.UserData, params.Paused);
            }

            token.Complete(Host.readFrame());
        }

        State& Host;
    };

    struct FrameTimeCommand
    {
        static constexpr std::string_view Name{ "frame.time" };
        static constexpr std::string_view Doc{ "Sets the simulation time and replies after SettleFrames frames." };
        using Params = FrameTimeParams;
        using Reply = FrameReply;

        void Run(const Params& params, agent::ReplyToken<Reply> token)
        {
            if (Host.Clock.SetTime != nullptr)
            {
                Host.Clock.SetTime(Host.Clock.UserData, params.Time);
            }

            if (params.SettleFrames == 0)
            {
                token.Complete(Host.readFrame());
                return;
            }

            Host.Waits.push_back(PendingWait{ .FramesLeft = params.SettleFrames, .Token = std::move(token) });
        }

        State& Host;
    };

    struct FrameStepCommand
    {
        static constexpr std::string_view Name{ "frame.step" };
        static constexpr std::string_view Doc{ "Pauses the sea, then advances by Seconds for Frames frames." };
        using Params = FrameStepParams;
        using Reply = FrameReply;

        void Run(const Params& params, agent::ReplyToken<Reply> token)
        {
            if (Host.Clock.Step != nullptr)
            {
                Host.Clock.Step(Host.Clock.UserData, params.Frames, params.Seconds);
            }

            Host.Waits.push_back(PendingWait
            {
                .FramesLeft = params.Frames + params.SettleFrames,
                .Token = std::move(token),
            });
        }

        State& Host;
    };

    struct FrameRepeatableCommand
    {
        static constexpr std::string_view Name{ "frame.repeatable" };
        static constexpr std::string_view Doc{ "Toggles repeatable mode (no TAA jitter/blend, instant auto-exposure)." };
        using Params = FrameRepeatableParams;
        using Reply = FrameReply;

        void Run(const Params& params, agent::ReplyToken<Reply> token)
        {
            if (Host.Clock.SetRepeatable != nullptr)
            {
                Host.Clock.SetRepeatable(Host.Clock.UserData, params.Enabled);
            }

            token.Complete(Host.readFrame());
        }

        State& Host;
    };

    struct AppQuitCommand
    {
        static constexpr std::string_view Name{ "app.quit" };
        static constexpr std::string_view Doc{ "Ends the demo after this frame." };
        using Params = agent::NoParams;
        using Reply = FrameReply;

        void Run(const Params& params, agent::ReplyToken<Reply> token)
        {
            static_cast<void>(params);
            Host.QuitRequested = true;
            token.Complete(Host.readFrame());
        }

        State& Host;
    };

    struct CaptureScreenCommand
    {
        static constexpr std::string_view Name{ "capture.screen" };
        static constexpr std::string_view Doc{ "Captures the final composited screen to a PNG." };
        using Params = CaptureScreenParams;
        using Reply = CaptureImageReply;

        void Run(const Params& params, agent::ReplyToken<Reply> token)
        {
            Host.queueCapture(QueuedCapture
            {
                .Downsample = params.Downsample,
                .HideUi = params.HideUi,
                .Name = params.Name,
                .Token = std::move(token),
            });
        }

        State& Host;
    };

    struct CaptureRegionCommand
    {
        static constexpr std::string_view Name{ "capture.region" };
        static constexpr std::string_view Doc{ "Captures a full-resolution rectangle of the screen to a PNG." };
        using Params = CaptureRegionParams;
        using Reply = CaptureImageReply;

        void Run(const Params& params, agent::ReplyToken<Reply> token)
        {
            Host.queueCapture(QueuedCapture
            {
                .X = params.X,
                .Y = params.Y,
                .Width = params.Width,
                .Height = params.Height,
                .Downsample = 1,
                .HideUi = params.HideUi,
                .Name = params.Name,
                .Token = std::move(token),
            });
        }

        State& Host;
    };

    struct CapturePixelCommand
    {
        static constexpr std::string_view Name{ "capture.pixel" };
        static constexpr std::string_view Doc{ "Reads one pixel from the composited screen." };
        using Params = CapturePixelParams;
        using Reply = CapturePixelReply;

        void Run(const Params& params, agent::ReplyToken<Reply> token)
        {
            Host.queueCapture(QueuedCapture
            {
                .X = params.X,
                .Y = params.Y,
                .Width = 1,
                .Height = 1,
                .Downsample = 1,
                .HideUi = params.HideUi,
                .Pixel = true,
                .Token = std::move(token),
            });
        }

        State& Host;
    };

    struct CaptureTargetCommand
    {
        static constexpr std::string_view Name{ "capture.target" };
        static constexpr std::string_view Doc{ "Copies one intermediate render target or buffer unchanged." };
        using Params = CaptureTargetParams;
        using Reply = CaptureTargetReply;

        void Run(const Params& params, agent::ReplyToken<Reply> token)
        {
            const std::optional<int32_t> index = FindCaptureTarget(Host.CaptureTargets, params.Target);

            if (!index.has_value())
            {
                token.Fail(std::format("the target '{}' is unknown. {}",
                                       params.Target,
                                       CaptureTargetChoices(Host.CaptureTargets)));
                return;
            }

            Host.queueCapture(QueuedCapture
            {
                .HideUi = false,
                .TargetIndex = *index,
                .Name = params.Name,
                .Token = std::move(token),
            });
        }

        State& Host;
    };

    struct FrameTimingsCommand
    {
        static constexpr std::string_view Name{ "frame.timings" };
        static constexpr std::string_view Doc{ "Measures per-pass GPU timings over the next Frames frames." };
        using Params = FrameTimingsParams;
        using Reply = FrameTimingsReply;

        void Run(const Params& params, agent::ReplyToken<Reply> token)
        {
#if !RHI_GPU_TIMERS_ENABLED
            static_cast<void>(params);
            token.Fail("GPU timers are not compiled into Release builds");
            return;
#else
            if (Host.Graph == nullptr)
            {
                token.Fail("graph is not attached");
                return;
            }

            Host.Timings.push_back(PendingTimings
            {
                .FramesWanted = params.Frames,
                .FirstSubmission = Host.Graph->PendingValue(),
                .FirstFrame = Host.FrameNumber,
                .LastFrame = Host.FrameNumber,
                .Started = std::chrono::steady_clock::now(),
                .Token = std::move(token),
            });
#endif
        }

        State& Host;
    };

    struct GraphExplainCommand
    {
        static constexpr std::string_view Name{ "graph.explain" };
        static constexpr std::string_view Doc{ "Returns Loom's ExplainLastTick output." };
        using Params = agent::NoParams;
        using Reply = GraphExplainReply;

        void Run(const Params& params, agent::ReplyToken<Reply> token)
        {
            static_cast<void>(params);

            if (Host.Graph == nullptr)
            {
                token.Fail("graph is not attached");
                return;
            }

            token.Complete(GraphExplainReply{ .Text = Host.Graph->ExplainLastTick() });
        }

        State& Host;
    };

    explicit State(const EngineToolHostConfig& config) :
        Device{ config.Device },
        Resources{ config.Resources },
        TargetSwapchain{ config.TargetSwapchain },
        ScreenTarget{ config.ScreenTarget },
        CapturePass{ config.CapturePass },
        Camera{ config.Camera },
        Clock{ config.Clock },
        CaptureTargets{ config.CaptureTargets },
        ToolPort{ config.ToolPort },
        Validation{ config.Validation },
        CameraGet{ *this },
        CameraSet{ *this },
        CameraLookAt{ *this },
        FrameInfo{ *this },
        FrameWait{ *this },
        FramePause{ *this },
        FrameTime{ *this },
        FrameStep{ *this },
        FrameRepeatable{ *this },
        AppQuit{ *this },
        CaptureScreen{ *this },
        CaptureRegion{ *this },
        CapturePixel{ *this },
        CaptureTargetCmd{ *this },
        FrameTimings{ *this },
        GraphExplain{ *this }
    {
        if (TargetSwapchain.SupportsTransferSource())
        {
            Capture = std::make_unique<capture::FrameCapture>(Resources,
                                                              static_cast<uint32_t>(k_CaptureSlots),
                                                              config.CaptureDirectory,
                                                              1u);
        }

        const std::array errors
        {
            Registry.AddCommand(CameraGet),
            Registry.AddCommand(CameraSet),
            Registry.AddCommand(CameraLookAt),
            Registry.AddCommand(FrameInfo),
            Registry.AddCommand(FrameWait),
            Registry.AddCommand(FramePause),
            Registry.AddCommand(FrameTime),
            Registry.AddCommand(FrameStep),
            Registry.AddCommand(FrameRepeatable),
            Registry.AddCommand(AppQuit),
            Registry.AddCommand(CaptureScreen),
            Registry.AddCommand(CaptureRegion),
            Registry.AddCommand(CapturePixel),
            Registry.AddCommand(CaptureTargetCmd),
            Registry.AddCommand(FrameTimings),
            Registry.AddCommand(GraphExplain),
        };

        for (const agent::ToolResultCode error : errors)
        {
            if (error != agent::ToolResultCode::Success)
            {
                std::cerr << std::format("tools: registration failed: {}\n", agent::ToString(error));
            }
        }
    }

    [[nodiscard]] CameraReply readCamera() const noexcept
    {
        if (Camera.GetState == nullptr)
        {
            return CameraReply{};
        }

        const CameraState current = Camera.GetState(Camera.UserData);
        return CameraReply
        {
            .Yaw = current.YawDeg,
            .Pitch = current.PitchDeg,
            .Distance = current.Distance,
            .Target = current.Target,
        };
    }

    [[nodiscard]] FrameReply readFrame() const noexcept
    {
        const ClockState current = (Clock.GetState != nullptr) ? Clock.GetState(Clock.UserData) : ClockState{};
        return FrameReply
        {
            .Frame = FrameNumber,
            .SimulationTime = static_cast<float>(current.Time),
            .Paused = current.Paused,
            .Repeatable = current.Repeatable,
            .ScreenWidth = ScreenWidth,
            .ScreenHeight = ScreenHeight,
        };
    }

    static void failCaptureToken(CaptureToken& token, std::string message)
    {
        if (auto* image = std::get_if<agent::ReplyToken<CaptureImageReply>>(&token))
        {
            image->Fail(std::move(message));
            return;
        }

        if (auto* pixel = std::get_if<agent::ReplyToken<CapturePixelReply>>(&token))
        {
            pixel->Fail(std::move(message));
            return;
        }

        std::get<agent::ReplyToken<CaptureTargetReply>>(token).Fail(std::move(message));
    }

    void queueCapture(QueuedCapture request)
    {
        if (Capture == nullptr)
        {
            failCaptureToken(request.Token, "capture is off: the swapchain images cannot be a transfer source");
            return;
        }

        const bool wholeScreen = request.Width == 0 && request.Height == 0 && !request.Pixel;
        const bool inside = request.X >= 0 && request.Y >= 0 && request.Width > 0 && request.Height > 0 &&
                            request.X + request.Width <= ScreenWidth && request.Y + request.Height <= ScreenHeight;

        if (request.TargetIndex < 0 && !wholeScreen && !inside)
        {
            failCaptureToken(request.Token,
                             std::format("the area x={} y={} width={} height={} is not inside {}x{}",
                                         request.X,
                                         request.Y,
                                         request.Width,
                                         request.Height,
                                         ScreenWidth,
                                         ScreenHeight));
            return;
        }

        if (!IsSafeCaptureName(request.Name))
        {
            failCaptureToken(request.Token,
                             std::format("the name '{}' is refused: use up to {} letters, digits, '_' and '-'",
                                         request.Name,
                                         k_MaxCaptureNameLength));
            return;
        }

        if (request.Name.empty())
        {
            const std::string_view kind =
                (request.TargetIndex >= 0) ? CaptureTargets[static_cast<size_t>(request.TargetIndex)].Name
                                           : (request.Pixel ? "pixel" : "capture");
            request.Name = std::format("tool_{}_{}", kind, NextCaptureNumber);
            ++NextCaptureNumber;
        }

        CaptureQueue.push_back(std::move(request));
    }

    [[nodiscard]] int32_t findFreeCaptureSlot() const noexcept
    {
        for (int32_t slot = 0; slot < k_CaptureSlots; ++slot)
        {
            if (SlotSubmitValues[static_cast<size_t>(slot)] == 0u)
            {
                return slot;
            }
        }

        return -1;
    }

    void collectCompletedCaptures()
    {
        if (Capture == nullptr || Graph == nullptr)
        {
            return;
        }

        uint64_t completedValue = 0u;
        const VkDevice vkDevice = Device.Handle().As<VkDevice>();
        const VkSemaphore vkSemaphore = Graph->Timeline().As<VkSemaphore>();

        if (vkGetSemaphoreCounterValue(vkDevice, vkSemaphore, &completedValue) == VK_SUCCESS)
        {
            for (int32_t slot = 0; slot < k_CaptureSlots; ++slot)
            {
                uint64_t& slotSubmit = SlotSubmitValues[static_cast<size_t>(slot)];

                if (slotSubmit != 0u && completedValue >= slotSubmit)
                {
                    Capture->Collect(static_cast<uint32_t>(slot));
                    slotSubmit = 0u;
                }
            }
        }

        if (CapturesInFlight.empty())
        {
            return;
        }

        for (const capture::CaptureResult& result : Capture->TakeResults())
        {
            for (auto it = CapturesInFlight.begin(); it != CapturesInFlight.end(); ++it)
            {
                if (it->Ticket == result.Ticket)
                {
                    finishCapture(*it, result);
                    CapturesInFlight.erase(it);
                    break;
                }
            }
        }
    }

    void finishCapture(CaptureInFlight& flight, const capture::CaptureResult& result)
    {
        if (!result.Succeeded)
        {
            failCaptureToken(flight.Token, "the capture could not be read back or written");
            return;
        }

        if (auto* image = std::get_if<agent::ReplyToken<CaptureImageReply>>(&flight.Token))
        {
            std::error_code error;
            const std::filesystem::path absolute = std::filesystem::absolute(result.Path, error);

            image->Complete(CaptureImageReply
            {
                .Path = (error ? result.Path : absolute).string(),
                .Width = static_cast<int32_t>(result.Width),
                .Height = static_cast<int32_t>(result.Height),
                .ScreenWidth = flight.ScreenWidth,
                .ScreenHeight = flight.ScreenHeight,
                .Frame = flight.Frame,
            });
            return;
        }

        if (auto* target = std::get_if<agent::ReplyToken<CaptureTargetReply>>(&flight.Token))
        {
            const CaptureTargetDesc& entry = CaptureTargets[static_cast<size_t>(flight.TargetIndex)];
            std::error_code error;
            const std::filesystem::path absolute = std::filesystem::absolute(result.Path, error);

            target->Complete(CaptureTargetReply
            {
                .Path = (error ? result.Path : absolute).string(),
                .Target = std::string{ entry.Name },
                .Dtype = std::string{ entry.Dtype },
                .Width = flight.TargetWidth,
                .Height = flight.TargetHeight,
                .Channels = entry.Channels,
                .ChannelNames = std::string{ entry.ChannelNames },
                .Bytes = result.Bytes,
                .ShowScale = entry.ShowScale,
                .ShowBias = entry.ShowBias,
                .Doc = std::string{ entry.Doc },
                .Frame = flight.Frame,
            });
            return;
        }

        auto& pixel = std::get<agent::ReplyToken<CapturePixelReply>>(flight.Token);
        pixel.Complete(CapturePixelReply
        {
            .Frame = flight.Frame,
            .LinearRgb = result.LinearRgb,
            .Srgb8 = { result.Srgb8[0], result.Srgb8[1], result.Srgb8[2] },
            .Raw = result.RawHex,
            .Encoding = std::string{ EncodingName(flight.Encoding) },
        });
    }

    void tickWaits()
    {
        for (PendingWait& wait : Waits)
        {
            --wait.FramesLeft;

            if (wait.FramesLeft <= 0)
            {
                wait.Token.Complete(readFrame());
            }
        }

        std::erase_if(Waits, &State::isWaitFinished);
    }

    static bool isWaitFinished(const PendingWait& wait) noexcept
    {
        return wait.FramesLeft <= 0;
    }

    static bool isTimingsFinished(const PendingTimings& pending) noexcept
    {
        return pending.FramesTaken >= pending.FramesWanted;
    }

    void tickTimings()
    {
        if (Graph == nullptr)
        {
            return;
        }

        for (PendingTimings& pending : Timings)
        {
            const uint64_t frameAfterLast = pending.FirstFrame + static_cast<uint64_t>(pending.FramesWanted);

            if (!pending.Ended.has_value() && FrameNumber >= frameAfterLast)
            {
                pending.Ended = std::chrono::steady_clock::now();
            }
        }

        const std::optional<rhi::GpuTimingBlock> latest = Graph->LatestTimings();

        if (!latest.has_value() || latest->Submission <= LastTimingSubmission)
        {
            return;
        }

        LastTimingSubmission = latest->Submission;
        const rhi::GpuTimingBlock& block = *latest;

        for (PendingTimings& pending : Timings)
        {
            if (block.Submission < pending.FirstSubmission || pending.FramesTaken >= pending.FramesWanted)
            {
                continue;
            }

            ++pending.FramesTaken;
            pending.LastFrame = pending.FirstFrame + static_cast<uint64_t>(pending.FramesTaken - 1);
            pending.DroppedScopes += block.DroppedScopes;
            pending.BusyUs.push_back(static_cast<float>(block.TopLevelNanoseconds / 1000.0));

            std::vector<std::pair<size_t, double>> frameTotals;

            for (const rhi::GpuTiming& timing : block.Timings)
            {
                size_t scopeIndex = pending.Scopes.size();

                for (size_t index = 0u; index < pending.Scopes.size(); ++index)
                {
                    if (pending.Scopes[index].Hash == timing.Hash)
                    {
                        scopeIndex = index;
                        break;
                    }
                }

                if (scopeIndex == pending.Scopes.size())
                {
                    pending.Scopes.push_back(ScopeSamples
                    {
                        .Hash = timing.Hash,
                        .Depth = static_cast<int32_t>(timing.Depth),
                    });
                }

                bool foundTotal = false;

                for (std::pair<size_t, double>& total : frameTotals)
                {
                    if (total.first == scopeIndex)
                    {
                        total.second += timing.Nanoseconds;
                        foundTotal = true;
                        break;
                    }
                }

                if (!foundTotal)
                {
                    frameTotals.emplace_back(scopeIndex, timing.Nanoseconds);
                }
            }

            for (const auto& [scopeIndex, nanoseconds] : frameTotals)
            {
                pending.Scopes[scopeIndex].SamplesUs.push_back(static_cast<float>(nanoseconds / 1000.0));
            }
        }

        for (PendingTimings& pending : Timings)
        {
            if (isTimingsFinished(pending))
            {
                pending.Token.Complete(buildTimingsReply(pending));
            }
        }

        std::erase_if(Timings, &State::isTimingsFinished);
    }

    [[nodiscard]] FrameTimingsReply buildTimingsReply(PendingTimings& pending) const
    {
        const std::chrono::steady_clock::time_point ended = pending.Ended.value_or(std::chrono::steady_clock::now());
        const std::chrono::duration<double, std::micro> elapsed = ended - pending.Started;
        const ClockState current = (Clock.GetState != nullptr) ? Clock.GetState(Clock.UserData) : ClockState{};

        FrameTimingsReply reply
        {
            .Frames = pending.FramesTaken,
            .FirstFrame = pending.FirstFrame,
            .LastFrame = pending.LastFrame,
            .AsyncSubmissions = 0,
            .FrameIntervalUs = elapsed.count() / static_cast<double>(pending.FramesWanted),
            .Busy = SummarizeTimings(std::move(pending.BusyUs)),
            .Optimized = k_OptimizedBuild,
            .Validation = (Validation == ValidationMode::Enabled),
            .Paused = current.Paused,
            .Repeatable = current.Repeatable,
            .ScreenWidth = ScreenWidth,
            .ScreenHeight = ScreenHeight,
            .DroppedScopes = pending.DroppedScopes,
            .DroppedBlocks = 0u,
            .LostBlocks = 0u,
        };

        reply.Scopes.reserve(pending.Scopes.size());

        for (ScopeSamples& samples : pending.Scopes)
        {
            const auto foundName = ScopeNames.find(samples.Hash);
            const std::string name =
                (foundName != ScopeNames.end()) ? foundName->second : std::format("scope {:016x}", samples.Hash);

            reply.Scopes.push_back(GpuScopeTiming
            {
                .Name = name,
                .Queue = "graphics",
                .Depth = samples.Depth,
                .Time = SummarizeTimings(std::move(samples.SamplesUs)),
            });
        }

        return reply;
    }

    [[nodiscard]] std::optional<TargetSource> targetSourceOf(const loom::RecordContext& context,
                                                             const CaptureTargetDesc& desc) const noexcept
    {
        if (desc.Kind == CaptureTargetKind::Image)
        {
            if (!desc.ImageKey.has_value())
            {
                return std::nullopt;
            }

            const GraphicsResource resource = context.ImageOf(*desc.ImageKey);

            if (!static_cast<bool>(resource))
            {
                return std::nullopt;
            }

            const ResourceDescription info = context.ImageInfoOf(*desc.ImageKey);

            if (info.Width <= 0 || info.Height <= 0)
            {
                return std::nullopt;
            }

            capture::CaptureSource source{};
            source.Image = rhi::ImageHandle{ resource.VkHandle };
            source.Width = static_cast<uint32_t>(info.Width);
            source.Height = static_cast<uint32_t>(info.Height);
            source.Format = ToImageFormat(desc.Format);
            source.Encoding = capture::CaptureEncoding::LinearExtendedSRGB;
            source.CurrentLayout = rhi::ImageLayout::TransferSource;
            source.SrcStages = rhi::PipelineStage::Copy;
            source.SrcAccess = rhi::Access::None;
            source.FinalLayout = rhi::ImageLayout::TransferSource;
            source.DstStages = rhi::PipelineStage::Copy;
            source.DstAccess = rhi::Access::None;
            source.Aspect = ToImageAspect(desc.Format);
            return source;
        }

        if (desc.Kind == CaptureTargetKind::Buffer)
        {
            if (!desc.BufferKey.has_value())
            {
                return std::nullopt;
            }

            const GraphicsResource resource = context.BufferOf(*desc.BufferKey);

            if (!static_cast<bool>(resource))
            {
                return std::nullopt;
            }

            return capture::BufferCaptureSource
            {
                .Buffer = rhi::BufferHandle{ resource.VkHandle },
                .Offset = 0u,
                .Bytes = desc.BufferBytes,
                .SrcStages = rhi::PipelineStage::Copy,
                .SrcAccess = rhi::Access::None,
                .DstStages = rhi::PipelineStage::Copy,
            };
        }

        return std::nullopt;
    }

    void recordCapture(loom::RecordContext& context)
    {
        if (Capture == nullptr || CaptureQueue.empty())
        {
            return;
        }

        const int32_t slot = findFreeCaptureSlot();

        if (slot < 0)
        {
            return;
        }

        QueuedCapture request = std::move(CaptureQueue.front());
        CaptureQueue.pop_front();

        if (request.TargetIndex >= 0)
        {
            const CaptureTargetDesc& entry = CaptureTargets[static_cast<size_t>(request.TargetIndex)];
            const std::optional<TargetSource> source = targetSourceOf(context, entry);

            if (!source.has_value())
            {
                failCaptureToken(request.Token, "the requested target is not available in this graph");
                return;
            }

            std::optional<uint64_t> ticket;
            int32_t width = 1;
            int32_t height = 1;

            if (const capture::CaptureSource* image = std::get_if<capture::CaptureSource>(&*source))
            {
                ticket = Capture->RecordTrackedCopy(context.CommandBuffer(),
                                                    static_cast<uint32_t>(slot),
                                                    *image,
                                                    request.Name,
                                                    capture::CaptureOutput::Raw);
                width = static_cast<int32_t>(image->Width);
                height = static_cast<int32_t>(image->Height);
            }
            else
            {
                const auto& buffer = std::get<capture::BufferCaptureSource>(*source);
                ticket = Capture->RecordTrackedBufferCopy(context.CommandBuffer(),
                                                          static_cast<uint32_t>(slot),
                                                          buffer,
                                                          request.Name);
            }

            if (!ticket.has_value())
            {
                failCaptureToken(request.Token, "the target could not be copied");
                return;
            }

            RecordedSlot = slot;
            CapturesInFlight.push_back(CaptureInFlight
            {
                .Ticket = *ticket,
                .Frame = FrameNumber,
                .TargetIndex = request.TargetIndex,
                .TargetWidth = width,
                .TargetHeight = height,
                .Token = std::move(request.Token),
            });
            return;
        }

        const std::optional<loom::AcquiredTarget> acquired = context.TargetOf(ScreenTarget);

        if (!acquired.has_value())
        {
            failCaptureToken(request.Token, "the screen target was not acquired");
            return;
        }

        const int32_t screenWidth = acquired->Extent.Width;
        const int32_t screenHeight = acquired->Extent.Height;
        const bool fits = request.X + request.Width <= screenWidth && request.Y + request.Height <= screenHeight;

        if (!fits)
        {
            failCaptureToken(request.Token, "the screen changed size before the capture ran");
            return;
        }

        const std::optional<capture::CaptureEncoding> encoding =
            CaptureEncodingFor(TargetSwapchain.ImageFormat(), TargetSwapchain.ColorSpace());

        if (!encoding.has_value())
        {
            failCaptureToken(request.Token, "the swapchain format cannot be captured");
            return;
        }

        capture::CaptureSource source{};
        source.Image = acquired->Image;
        source.Width = static_cast<uint32_t>(request.Width > 0 ? request.Width : screenWidth);
        source.Height = static_cast<uint32_t>(request.Height > 0 ? request.Height : screenHeight);
        source.OffsetX = request.Width > 0 ? request.X : 0;
        source.OffsetY = request.Height > 0 ? request.Y : 0;
        source.Format = TargetSwapchain.ImageFormat();
        source.Encoding = *encoding;
        source.CurrentLayout = rhi::ImageLayout::TransferSource;
        source.SrcStages = rhi::PipelineStage::Copy;
        source.SrcAccess = rhi::Access::None;
        source.FinalLayout = rhi::ImageLayout::TransferSource;
        source.DstStages = rhi::PipelineStage::Copy;
        source.DstAccess = rhi::Access::None;
        source.Downsample = static_cast<uint32_t>(request.Downsample);

        const capture::CaptureOutput output =
            request.Pixel ? capture::CaptureOutput::PixelValues : capture::CaptureOutput::Png;
        const std::optional<uint64_t> ticket =
            Capture->RecordTrackedCopy(context.CommandBuffer(),
                                       static_cast<uint32_t>(slot),
                                       source,
                                       request.Name,
                                       output);

        if (!ticket.has_value())
        {
            failCaptureToken(request.Token, "the screen capture could not be recorded");
            return;
        }

        RecordedSlot = slot;
        CapturesInFlight.push_back(CaptureInFlight
        {
            .Ticket = *ticket,
            .Frame = FrameNumber,
            .ScreenWidth = screenWidth,
            .ScreenHeight = screenHeight,
            .Encoding = source.Encoding,
            .Token = std::move(request.Token),
        });
    }

    void buildCapturePass(loom::RecordBuilder& pass)
    {
        if (PendingAfterUi.has_value())
        {
            pass.After(*PendingAfterUi);
        }

        pass.Uses(ScreenTarget, loom::ResourceAccess::Read, loom::ImageUse::TransferSource);

        for (const CaptureTargetDesc& desc : CaptureTargets)
        {
            if (desc.Kind == CaptureTargetKind::Image && desc.ImageKey.has_value())
            {
                pass.Uses(*desc.ImageKey, loom::ResourceAccess::Read, loom::ImageUse::TransferSource);
            }
            else if (desc.Kind == CaptureTargetKind::Buffer && desc.BufferKey.has_value())
            {
                pass.Uses(*desc.BufferKey, loom::ResourceAccess::Read, loom::BufferUse::TransferSource);
            }
        }

        pass.Record(Delegate<void(loom::RecordContext&)>::Create<State, &State::recordCapture>(this));
    }

    const rhi::Device& Device;
    ResourceContext& Resources;
    Swapchain& TargetSwapchain;
    loom::FrameTargetKey ScreenTarget;
    loom::PassKey CapturePass;
    std::optional<loom::AnchorKey> PendingAfterUi{};
    loom::Graph* Graph{ nullptr };
    CameraAdapter Camera{};
    ClockAdapter Clock{};
    std::span<const CaptureTargetDesc> CaptureTargets;
    std::optional<int32_t> ToolPort;
    ValidationMode Validation{ ValidationMode::Enabled };

    agent::ToolServer Server;
    agent::ToolRegistry Registry;
    std::unique_ptr<capture::FrameCapture> Capture;
    std::array<uint64_t, k_CaptureSlots> SlotSubmitValues{};
    int32_t RecordedSlot{ -1 };
    uint64_t FrameNumber{ 0u };
    int32_t ScreenWidth{ 0 };
    int32_t ScreenHeight{ 0 };
    uint64_t LastTimingSubmission{ 0u };
    int64_t NextCaptureNumber{ 1 };
    bool ServerRunning{ false };
    bool QuitRequested{ false };

    std::unordered_map<uint64_t, std::string> ScopeNames;
    std::vector<PendingWait> Waits;
    std::deque<QueuedCapture> CaptureQueue;
    std::vector<CaptureInFlight> CapturesInFlight;
    std::vector<PendingTimings> Timings;

    CameraGetCommand CameraGet;
    CameraSetCommand CameraSet;
    CameraLookAtCommand CameraLookAt;
    FrameInfoCommand FrameInfo;
    FrameWaitCommand FrameWait;
    FramePauseCommand FramePause;
    FrameTimeCommand FrameTime;
    FrameStepCommand FrameStep;
    FrameRepeatableCommand FrameRepeatable;
    AppQuitCommand AppQuit;
    CaptureScreenCommand CaptureScreen;
    CaptureRegionCommand CaptureRegion;
    CapturePixelCommand CapturePixel;
    CaptureTargetCommand CaptureTargetCmd;
    FrameTimingsCommand FrameTimings;
    GraphExplainCommand GraphExplain;
};

EngineToolHost::EngineToolHost(const EngineToolHostConfig& config) :
    state{ std::make_unique<State>(config) }
{
}

EngineToolHost::~EngineToolHost()
{
    StopServer();
    FlushCaptures();
}

agent::ToolRegistry& EngineToolHost::Registry() noexcept
{
    return state->Registry;
}

void EngineToolHost::FreezeRegistry()
{
    state->Registry.Freeze();
}

void EngineToolHost::AttachGraph(loom::Graph& graph)
{
    state->Graph = &graph;
    state->ScopeNames.clear();

    for (const loom::KeyRef& passKey : graph.Compiled().PassKeys())
    {
        const uint64_t hash = rhi::HashGpuTimerName(passKey.Name);
        state->ScopeNames.emplace(hash, std::string{ passKey.Name });
    }
}

bool EngineToolHost::StartServer()
{
    if (!state->ToolPort.has_value())
    {
        return true;
    }

    const agent::ToolServerResult started = state->Server.Start(*state->ToolPort);

    if (started != agent::ToolServerResult::Success)
    {
        std::cerr << std::format("tool server failed to start on port {}: {}\n",
                                 *state->ToolPort,
                                 agent::ToString(started));
        return false;
    }

    state->ServerRunning = true;
    std::cout << std::format("tool server listening on 127.0.0.1:{}\n", state->Server.Port()) << std::flush;
    return true;
}

void EngineToolHost::StopServer()
{
    if (state->ServerRunning)
    {
        state->Server.Stop();
        state->ServerRunning = false;
    }
}

void EngineToolHost::RunLine(std::string_view line, agent::ReplySink& sink, int64_t request_id)
{
    agent::RunToolLine(state->Registry, line, sink, request_id);
}

void EngineToolHost::FlushCaptures()
{
    if (state->Capture == nullptr)
    {
        return;
    }

    state->Capture->Flush();

    for (const capture::CaptureResult& result : state->Capture->TakeResults())
    {
        for (auto it = state->CapturesInFlight.begin(); it != state->CapturesInFlight.end(); ++it)
        {
            if (it->Ticket == result.Ticket)
            {
                state->finishCapture(*it, result);
                state->CapturesInFlight.erase(it);
                break;
            }
        }
    }
}

void EngineToolHost::RegisterCapturePass(loom::GraphBuilder& graph, loom::AnchorKey after_ui)
{
    state->PendingAfterUi = after_ui;
    const auto build = [this](loom::RecordBuilder& pass)
    {
        state->buildCapturePass(pass);
    };
    graph.AddRecord(state->CapturePass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, build);
}

loom::PassKey EngineToolHost::CapturePassKey() const noexcept
{
    return state->CapturePass;
}

void EngineToolHost::BeginFrame(uint64_t frame_number, int32_t screen_width, int32_t screen_height)
{
    state->FrameNumber = frame_number;
    state->ScreenWidth = screen_width;
    state->ScreenHeight = screen_height;

    state->collectCompletedCaptures();
    state->tickWaits();
    state->tickTimings();

    if (state->ServerRunning)
    {
        state->Server.Pump(state->Registry, k_MaxToolRequestsPerFrame);
    }
}

void EngineToolHost::OnFrameSubmitted(uint64_t submit_value)
{
    if (state->RecordedSlot >= 0)
    {
        state->SlotSubmitValues[static_cast<size_t>(state->RecordedSlot)] = submit_value;
        state->RecordedSlot = -1;
    }
}

bool EngineToolHost::HasQueuedCapture() const noexcept
{
    return !state->CaptureQueue.empty();
}

bool EngineToolHost::CaptureHidesUi() const noexcept
{
    return !state->CaptureQueue.empty() && state->CaptureQueue.front().HideUi;
}

bool EngineToolHost::QuitRequested() const noexcept
{
    return state->QuitRequested;
}

void EngineToolHost::RecordCapture(loom::RecordContext& context)
{
    state->recordCapture(context);
}

namespace
{
    bool EqualsIgnoreCase(std::string_view left, std::string_view right) noexcept
    {
        if (left.size() != right.size())
        {
            return false;
        }

        for (size_t index = 0u; index < left.size(); ++index)
        {
            const unsigned char a = static_cast<unsigned char>(left[index]);
            const unsigned char b = static_cast<unsigned char>(right[index]);

            if (std::tolower(a) != std::tolower(b))
            {
                return false;
            }
        }

        return true;
    }

    std::optional<int32_t> FindCaptureTarget(std::span<const CaptureTargetDesc> targets,
                                             std::string_view name) noexcept
    {
        for (size_t index = 0u; index < targets.size(); ++index)
        {
            if (EqualsIgnoreCase(targets[index].Name, name))
            {
                return static_cast<int32_t>(index);
            }
        }

        return std::nullopt;
    }

    std::string CaptureTargetChoices(std::span<const CaptureTargetDesc> targets)
    {
        std::string joined = "Targets: ";

        for (size_t index = 0u; index < targets.size(); ++index)
        {
            if (index > 0u)
            {
                joined += ", ";
            }

            joined += targets[index].Name;
        }

        return joined;
    }

    bool IsSafeCaptureName(std::string_view name) noexcept
    {
        if (name.size() > k_MaxCaptureNameLength)
        {
            return false;
        }

        for (const char ch : name)
        {
            const unsigned char code = static_cast<unsigned char>(ch);
            const bool allowed = std::isalnum(code) != 0 || ch == '_' || ch == '-';

            if (!allowed)
            {
                return false;
            }
        }

        return true;
    }

    std::string_view EncodingName(capture::CaptureEncoding encoding) noexcept
    {
        switch (encoding)
        {
        case capture::CaptureEncoding::sRGB:
            return "sRGB";
        case capture::CaptureEncoding::LinearExtendedSRGB:
            return "LinearExtendedSRGB";
        case capture::CaptureEncoding::HDR10_PQ:
            return "HDR10_PQ";
        }

        return "Unknown";
    }

    std::optional<capture::CaptureEncoding> CaptureEncodingFor(ImageFormat format, ColorSpace color_space) noexcept
    {
        switch (color_space)
        {
        case ColorSpace::sRGB_Nonlinear:
            return (format.ComponentFormat == ImageComponentFormats::RGBA16)
                       ? capture::CaptureEncoding::LinearExtendedSRGB
                       : capture::CaptureEncoding::sRGB;
        case ColorSpace::Extended_sRGB_Linear:
            return capture::CaptureEncoding::LinearExtendedSRGB;
        case ColorSpace::HDR10_ST2084:
            return capture::CaptureEncoding::HDR10_PQ;
        case ColorSpace::PassThrough:
        default:
            return (format.ComponentFormat == ImageComponentFormats::RGBA16)
                       ? capture::CaptureEncoding::LinearExtendedSRGB
                       : capture::CaptureEncoding::sRGB;
        }
    }

    GpuTimingStats SummarizeTimings(std::vector<float> samples_us)
    {
        if (samples_us.empty())
        {
            return GpuTimingStats{};
        }

        std::vector<float> sorted = samples_us;
        std::ranges::sort(sorted);

        const size_t count = sorted.size();
        const double median = ((count % 2u) == 1u)
                                  ? static_cast<double>(sorted[count / 2u])
                                  : 0.5 * (static_cast<double>(sorted[count / 2u - 1u]) +
                                           static_cast<double>(sorted[count / 2u]));

        double sum = 0.0;

        for (const float sample : samples_us)
        {
            sum += static_cast<double>(sample);
        }

        return GpuTimingStats
        {
            .Frames = static_cast<int32_t>(count),
            .MedianUs = median,
            .MeanUs = sum / static_cast<double>(count),
            .MinUs = static_cast<double>(sorted.front()),
            .MaxUs = static_cast<double>(sorted.back()),
            .SamplesUs = std::move(samples_us),
        };
    }

    ImageFormat ToImageFormat(CaptureTargetFormat format) noexcept
    {
        switch (format)
        {
        case CaptureTargetFormat::Rgba16Float:
            return CommonFormats::RGBA16_Float;
        case CaptureTargetFormat::R32Float:
            return CommonFormats::R32_Float;
        case CaptureTargetFormat::Depth32:
            return CommonFormats::Depth32;
        case CaptureTargetFormat::Invalid:
            return CommonFormats::RGBA16_Float;
        }

        return CommonFormats::RGBA16_Float;
    }

    rhi::ImageAspect ToImageAspect(CaptureTargetFormat format) noexcept
    {
        switch (format)
        {
        case CaptureTargetFormat::Depth32:
            return rhi::ImageAspect::Depth;
        case CaptureTargetFormat::Rgba16Float:
        case CaptureTargetFormat::R32Float:
        case CaptureTargetFormat::Invalid:
            return rhi::ImageAspect::Color;
        }

        return rhi::ImageAspect::Color;
    }
}
}
