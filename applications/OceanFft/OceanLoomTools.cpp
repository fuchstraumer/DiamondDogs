#include "OceanLoomTools.hpp"
#include "ArcballCamera.hpp"
#include "OceanAmbiance.hpp"
#include "OceanAmbiance.reflect.hpp"
#include "CommandBuffer.hpp"
#include "CompiledGraph.hpp"
#include "Declarations.hpp"
#include "SceneDeferredLoom.hpp"
#include "WaterLoom.hpp"
#include "Device.hpp"
#include "AtmosphereLoom.hpp"
#include "FrameCapture.hpp"
#include "FrameTarget.hpp"
#include "GpuTimers.hpp"
#include "GraphBuilder.hpp"
#include "ImageDataFormats.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "OceanClock.hpp"
#include "OceanGraph.hpp"
#include "OceanSettings.hpp"
#include "PassBuilders.hpp"
#include "PassStatements.hpp"
#include "PlatformTypes.hpp"
#include "RecordContext.hpp"
#include "ResourceContext.hpp"
#include "ResourceTypes.hpp"
#include "RhiFlags.hpp"
#include "RhiHandle.hpp"
#include "SurfaceLoom.hpp"
#include "Swapchain.hpp"
#include "TemporalLoom.hpp"
#include "ToolLine.hpp"
#include "ToolRegistry.hpp"
#include "ToolReply.hpp"
#include "ToolServer.hpp"
#include "math/MathStorage.hpp"
#include "reflect/Describe.hpp"
#include "utility/Delegate.hpp"
#include <cstddef>
#include <iterator>
#include <memory>
#include <ratio>
#include <system_error>
#include <vulkan/vulkan_core.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <deque>
#include <expected>
#include <filesystem>
#include <format>
#include <iostream>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include "OceanSettings.reflect.hpp"
#include "SeaState.reflect.hpp"

namespace ocean_loom
{
    namespace
    {
        constexpr loom::PassKey CapturePass{ "Ocean.Capture" };
        constexpr int32_t k_CaptureSlots = 4;
        constexpr int32_t k_DefaultSettleFrames = 2;
        constexpr int32_t k_MaxToolRequestsPerFrame = 32;
        constexpr size_t k_MaxCaptureNameLength = 64u;
        constexpr float k_RadiansToDegrees = 180.0f / std::numbers::pi_v<float>;
        constexpr float k_DegreesToRadians = std::numbers::pi_v<float> / 180.0f;

        constexpr std::string_view k_SettingsObject{ "ocean.settings" };
        constexpr std::string_view k_SeaObject{ "ocean.sea" };
        constexpr std::string_view k_ExposureObject{ "ocean.exposure" };
        constexpr std::string_view k_AudioObject{ "audio.settings" };

#ifdef NDEBUG
        constexpr bool k_OptimizedBuild = true;
#else
        constexpr bool k_OptimizedBuild = false;
#endif

        constexpr std::array<std::string_view, 15> k_SurfaceDebugModes
        {
            "off",
            "normal",
            "slope",
            "stretch",
            "jacobian",
            "leansigma",
            "miplevel",
            "cascades",
            "reflectdir",
            "foamterms",
            "specsplit",
            "slopedir",
            "compression",
            "fineenergy",
            "wireframe",
        };

        constexpr std::array<std::string_view, 10> k_AtmosphereDebugModes
        {
            "off",
            "heighterror",
            "muerror",
            "museam",
            "inscatter",
            "transmittance",
            "constant",
            "lutformula",
            "luttotal",
            "raymarch",
        };

        constexpr std::array<std::string_view, 6> k_SsrDebugModes
        {
            "off",
            "hit",
            "weight",
            "step",
            "thickness",
            "distance",
        };

        enum class TargetId : uint8_t
        {
            Invalid = 0,
            Scene = 1,
            HdrLighting,
            NormalSigma,
            NormalSigmaFiltered,
            FoamSss,
            MotionFoam,
            OpaqueColor,
            OceanDepth,
            OpaqueDepth,
            ExposureState,
            ExposureEv,
            Transmittance,
            MultiScatter,
            SkyView,
        };

        struct CaptureTargetEntry
        {
            std::string_view Name;
            TargetId Id;
            std::string_view Dtype;
            int32_t Channels;
            std::string_view ChannelNames;
            std::array<float, 4> ShowScale;
            std::array<float, 4> ShowBias;
            std::string_view Doc;
        };

        constexpr std::array k_CaptureTargets
        {
            CaptureTargetEntry
            {
                "scene",
                TargetId::Scene,
                "float16",
                4,
                "r,g,b,a",
                { 1.0f, 1.0f, 1.0f, 0.0f },
                { 0.0f, 0.0f, 0.0f, 0.0f },
                "The HDR scene that the composite exposes and tonemaps: scene-linear AP1, after TAA.",
            },
            CaptureTargetEntry
            {
                "hdr_lighting",
                TargetId::HdrLighting,
                "float16",
                4,
                "r,g,b,a",
                { 1.0f, 1.0f, 1.0f, 0.0f },
                { 0.0f, 0.0f, 0.0f, 0.0f },
                "The deferred lighting output before the TAA resolve: scene-linear AP1.",
            },
            CaptureTargetEntry
            {
                "normal_sigma",
                TargetId::NormalSigma,
                "float16",
                4,
                "normal.x,normal.z,sigma2.x,sigma2.y",
                { 0.5f, 0.5f, 10.0f, 0.0f },
                { 0.5f, 0.5f, 0.0f, 0.0f },
                "The surface G-buffer: world normal x and z, and LEADR slope variance x and z.",
            },
            CaptureTargetEntry
            {
                "normal_sigma_filtered",
                TargetId::NormalSigmaFiltered,
                "float16",
                4,
                "normal.x,normal.z,sigma2.x,sigma2.y",
                { 0.5f, 0.5f, 10.0f, 0.0f },
                { 0.5f, 0.5f, 0.0f, 0.0f },
                "normal_sigma after the specular anti-aliasing pass widens the slope variance.",
            },
            CaptureTargetEntry
            {
                "foam_sss",
                TargetId::FoamSss,
                "float16",
                4,
                "whitecaps,underwater_foam,roughness,foam_luminance",
                { 1.0f, 1.0f, 1.0f, 0.0f },
                { 0.0f, 0.0f, 0.0f, 0.0f },
                "Foam coverage, underwater foam, roughness, and foam luminance.",
            },
            CaptureTargetEntry
            {
                "motion_foam",
                TargetId::MotionFoam,
                "float16",
                4,
                "motion.u,motion.v,foam_normal.x,foam_normal.y",
                { 50.0f, 50.0f, 0.5f, 0.0f },
                { 0.5f, 0.5f, 0.5f, 0.0f },
                "Screen motion in UV units and the foam normal map x and y.",
            },
            CaptureTargetEntry
            {
                "opaque_color",
                TargetId::OpaqueColor,
                "float16",
                4,
                "r,g,b,a",
                { 1.0f, 1.0f, 1.0f, 0.0f },
                { 0.0f, 0.0f, 0.0f, 0.0f },
                "The lit opaque scene before the water (SceneDeferred SceneColor): scene-linear AP1.",
            },
            CaptureTargetEntry
            {
                "ocean_depth",
                TargetId::OceanDepth,
                "float32",
                1,
                "depth",
                { 1.0f, 0.0f, 0.0f, 0.0f },
                { 0.0f, 0.0f, 0.0f, 0.0f },
                "The scene depth after the water draw. Reverse Z: 1 is near, 0 is far or nothing drawn.",
            },
            CaptureTargetEntry
            {
                "opaque_depth",
                TargetId::OpaqueDepth,
                "float32",
                1,
                "depth",
                { 1.0f, 0.0f, 0.0f, 0.0f },
                { 0.0f, 0.0f, 0.0f, 0.0f },
                "The opaque depth, copied before the water draw. Reverse Z: 1 is near, 0 is far.",
            },
            CaptureTargetEntry
            {
                "exposure_state",
                TargetId::ExposureState,
                "float32",
                4,
                "adapted_luminance,target_ev100,adapted_ev100,mean_log2_luminance",
                { 0.0f, 0.0f, 0.0f, 0.0f },
                { 0.0f, 0.0f, 0.0f, 0.0f },
                "Auto exposure state: adapted luminance, target EV100, adapted EV100, mean log2 luminance.",
            },
            CaptureTargetEntry
            {
                "exposure_ev",
                TargetId::ExposureEv,
                "float32",
                1,
                "exposure_ev",
                { 0.0f, 0.0f, 0.0f, 0.0f },
                { 0.0f, 0.0f, 0.0f, 0.0f },
                "The exposure in stops that the composite used in this frame.",
            },
            CaptureTargetEntry
            {
                "transmittance",
                TargetId::Transmittance,
                "float16",
                4,
                "r,g,b,a",
                { 1.0f, 1.0f, 1.0f, 0.0f },
                { 0.0f, 0.0f, 0.0f, 0.0f },
                "Hillaire (2020) 256x64 atmospheric transmittance LUT (linear Rec.709).",
            },
            CaptureTargetEntry
            {
                "multi_scatter",
                TargetId::MultiScatter,
                "float16",
                4,
                "r,g,b,a",
                { 1.0f, 1.0f, 1.0f, 0.0f },
                { 0.0f, 0.0f, 0.0f, 0.0f },
                "Hillaire (2020) 32x32 multiple scattering transfer LUT Psi_ms (linear Rec.709).",
            },
            CaptureTargetEntry
            {
                "sky_view",
                TargetId::SkyView,
                "float16",
                4,
                "r,g,b,a",
                { 1.0f, 1.0f, 1.0f, 0.0f },
                { 0.0f, 0.0f, 0.0f, 0.0f },
                "Hillaire (2020) 200x100 Sky-View LUT (scene-linear AP1).",
            },
        };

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

        struct DebugViewParams
        {
            std::string Surface;
            std::string Atmosphere;
            std::string Ssr;
        };

        struct DebugViewReply
        {
            std::string Surface;
            std::string Atmosphere;
            std::string Ssr;
            std::string Choices;
        };

        struct AudioPlayParams
        {
            std::string File;
            float VolumeDb{ -12.0f };
            int32_t FadeInMilliseconds{ 0 };
        };

        struct AudioPlayReply
        {
            double Seconds{ 0.0 };
            int32_t Voice{ -1 };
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
        template<size_t Count>
        [[nodiscard]] int32_t FindModeName(const std::array<std::string_view, Count>& table,
                                           std::string_view name) noexcept;
        template<size_t Count>
        [[nodiscard]] std::string JoinNames(const std::array<std::string_view, Count>& names);
        [[nodiscard]] std::string DebugViewChoices();
        [[nodiscard]] std::optional<int32_t> FindCaptureTarget(std::string_view name) noexcept;
        [[nodiscard]] std::string CaptureTargetChoices();
        [[nodiscard]] bool IsSafeCaptureName(std::string_view name) noexcept;
        [[nodiscard]] std::string_view EncodingName(capture::CaptureEncoding encoding) noexcept;
        [[nodiscard]] std::optional<capture::CaptureEncoding> CaptureEncodingFor(ImageFormat format,
                                                                                 ColorSpace color_space) noexcept;
        [[nodiscard]] GpuTimingStats SummarizeTimings(std::vector<float> samples_us);
    }
}

template<>
struct foundation::reflect::Describe<ocean_loom::ExposureToolSettings>
{
    using T = ocean_loom::ExposureToolSettings;

    static constexpr std::string_view Name{ "ocean.ExposureSettings" };
    static constexpr std::string_view Doc{ "Auto exposure and manual EV override." };
    static constexpr std::tuple Fields
    {
        Field<T, bool>{ "Auto", &T::Auto, { .Doc = "Run auto exposure metering each frame." } },
        Field<T, float>
        {
            "Ev",
            &T::Ev,
            {
                .Unit = "EV",
                .Range = FieldRange{ -16.0, 16.0 },
                .Doc = "Exposure compensation when Auto is true, or fixed exposure when Auto is false.",
            },
        },
        Field<T, float>
        {
            "Speed",
            &T::Speed,
            {
                .Range = FieldRange{ 0.01, 16.0 },
                .Doc = "Eye adaptation rate for auto exposure.",
            },
        },
    };
};

template<>
struct foundation::reflect::Describe<ocean_loom::CameraReply>
{
    using T = ocean_loom::CameraReply;

    static constexpr std::string_view Name{ "ocean.CameraReply" };
    static constexpr std::tuple Fields
    {
        Field<T, float>{ "Yaw", &T::Yaw, { .Unit = "deg" } },
        Field<T, float>{ "Pitch", &T::Pitch, { .Unit = "deg" } },
        Field<T, float>{ "Distance", &T::Distance, { .Unit = "m" } },
        Field<T, std::array<float, 3>>{ "Target", &T::Target, { .Unit = "m" } },
    };
};

template<>
struct foundation::reflect::Describe<ocean_loom::CameraSetParams>
{
    using T = ocean_loom::CameraSetParams;

    static constexpr std::string_view Name{ "ocean.CameraSetParams" };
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
struct foundation::reflect::Describe<ocean_loom::CameraLookAtParams>
{
    using T = ocean_loom::CameraLookAtParams;

    static constexpr std::string_view Name{ "ocean.CameraLookAtParams" };
    static constexpr std::tuple Fields
    {
        Field<T, std::array<float, 3>>{ "Eye", &T::Eye, { .Unit = "m", .Required = true } },
        Field<T, std::array<float, 3>>{ "Target", &T::Target, { .Unit = "m", .Required = true } },
    };
};

template<>
struct foundation::reflect::Describe<ocean_loom::FrameReply>
{
    using T = ocean_loom::FrameReply;

    static constexpr std::string_view Name{ "ocean.FrameReply" };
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
struct foundation::reflect::Describe<ocean_loom::FrameWaitParams>
{
    using T = ocean_loom::FrameWaitParams;

    static constexpr std::string_view Name{ "ocean.FrameWaitParams" };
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
struct foundation::reflect::Describe<ocean_loom::FramePauseParams>
{
    using T = ocean_loom::FramePauseParams;

    static constexpr std::string_view Name{ "ocean.FramePauseParams" };
    static constexpr std::tuple Fields
    {
        Field<T, bool>{ "Paused", &T::Paused, { .Required = true } },
    };
};

template<>
struct foundation::reflect::Describe<ocean_loom::FrameTimeParams>
{
    using T = ocean_loom::FrameTimeParams;

    static constexpr std::string_view Name{ "ocean.FrameTimeParams" };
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
struct foundation::reflect::Describe<ocean_loom::FrameStepParams>
{
    using T = ocean_loom::FrameStepParams;

    static constexpr std::string_view Name{ "ocean.FrameStepParams" };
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
struct foundation::reflect::Describe<ocean_loom::FrameRepeatableParams>
{
    using T = ocean_loom::FrameRepeatableParams;

    static constexpr std::string_view Name{ "ocean.FrameRepeatableParams" };
    static constexpr std::tuple Fields
    {
        Field<T, bool>{ "Enabled", &T::Enabled, { .Required = true } },
    };
};

template<>
struct foundation::reflect::Describe<ocean_loom::CaptureScreenParams>
{
    using T = ocean_loom::CaptureScreenParams;

    static constexpr std::string_view Name{ "ocean.CaptureScreenParams" };
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>{ "Downsample", &T::Downsample, { .Range = FieldRange{ 1.0, 16.0 } } },
        Field<T, bool>{ "HideUi", &T::HideUi },
        Field<T, std::string>{ "Name", &T::Name },
    };
};

template<>
struct foundation::reflect::Describe<ocean_loom::CaptureRegionParams>
{
    using T = ocean_loom::CaptureRegionParams;

    static constexpr std::string_view Name{ "ocean.CaptureRegionParams" };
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
struct foundation::reflect::Describe<ocean_loom::CapturePixelParams>
{
    using T = ocean_loom::CapturePixelParams;

    static constexpr std::string_view Name{ "ocean.CapturePixelParams" };
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>{ "X", &T::X, { .Unit = "px", .Required = true } },
        Field<T, int32_t>{ "Y", &T::Y, { .Unit = "px", .Required = true } },
        Field<T, bool>{ "HideUi", &T::HideUi },
    };
};

template<>
struct foundation::reflect::Describe<ocean_loom::CaptureImageReply>
{
    using T = ocean_loom::CaptureImageReply;

    static constexpr std::string_view Name{ "ocean.CaptureImageReply" };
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
struct foundation::reflect::Describe<ocean_loom::CapturePixelReply>
{
    using T = ocean_loom::CapturePixelReply;

    static constexpr std::string_view Name{ "ocean.CapturePixelReply" };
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
struct foundation::reflect::Describe<ocean_loom::CaptureTargetParams>
{
    using T = ocean_loom::CaptureTargetParams;

    static constexpr std::string_view Name{ "ocean.CaptureTargetParams" };
    static constexpr std::tuple Fields
    {
        Field<T, std::string>{ "Target", &T::Target, { .Required = true } },
        Field<T, std::string>{ "Name", &T::Name },
    };
};

template<>
struct foundation::reflect::Describe<ocean_loom::CaptureTargetReply>
{
    using T = ocean_loom::CaptureTargetReply;

    static constexpr std::string_view Name{ "ocean.CaptureTargetReply" };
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
struct foundation::reflect::Describe<ocean_loom::DebugViewParams>
{
    using T = ocean_loom::DebugViewParams;

    static constexpr std::string_view Name{ "ocean.DebugViewParams" };
    static constexpr std::tuple Fields
    {
        Field<T, std::string>{ "Surface", &T::Surface },
        Field<T, std::string>{ "Atmosphere", &T::Atmosphere },
        Field<T, std::string>{ "Ssr", &T::Ssr },
    };
};

template<>
struct foundation::reflect::Describe<ocean_loom::DebugViewReply>
{
    using T = ocean_loom::DebugViewReply;

    static constexpr std::string_view Name{ "ocean.DebugViewReply" };
    static constexpr std::tuple Fields
    {
        Field<T, std::string>{ "Surface", &T::Surface },
        Field<T, std::string>{ "Atmosphere", &T::Atmosphere },
        Field<T, std::string>{ "Ssr", &T::Ssr },
        Field<T, std::string>{ "Choices", &T::Choices },
    };
};

template<>
struct foundation::reflect::Describe<ocean_loom::AudioPlayParams>
{
    using T = ocean_loom::AudioPlayParams;

    static constexpr std::string_view Name{ "ocean.AudioPlayParams" };
    static constexpr std::tuple Fields
    {
        Field<T, std::string>{ "File", &T::File, { .Doc = "A WAV, FLAC or MP3 file on this machine", .Required = true } },
        Field<T, float>
        {
            "VolumeDb",
            &T::VolumeDb,
            { .Unit = "dB", .Range = FieldRange{ ocean_loom::k_MinVolumeDb, ocean_loom::k_MaxVolumeDb } },
        },
        Field<T, int32_t>
        {
            "FadeInMilliseconds",
            &T::FadeInMilliseconds,
            { .Unit = "ms", .Range = FieldRange{ 0.0, 60000.0 } },
        },
    };
};

template<>
struct foundation::reflect::Describe<ocean_loom::AudioPlayReply>
{
    using T = ocean_loom::AudioPlayReply;

    static constexpr std::string_view Name{ "ocean.AudioPlayReply" };
    static constexpr std::tuple Fields
    {
        Field<T, double>{ "Seconds", &T::Seconds, { .Unit = "s" } },
        Field<T, int32_t>{ "Voice", &T::Voice },
    };
};

template<>
struct foundation::reflect::Describe<ocean_loom::FrameTimingsParams>
{
    using T = ocean_loom::FrameTimingsParams;

    static constexpr std::string_view Name{ "ocean.FrameTimingsParams" };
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
struct foundation::reflect::Describe<ocean_loom::GraphExplainReply>
{
    using T = ocean_loom::GraphExplainReply;

    static constexpr std::string_view Name{ "ocean.GraphExplainReply" };
    static constexpr std::tuple Fields
    {
        Field<T, std::string>{ "Text", &T::Text },
    };
};

template<>
struct foundation::reflect::Describe<ocean_loom::GpuTimingStats>
{
    using T = ocean_loom::GpuTimingStats;

    static constexpr std::string_view Name{ "ocean.GpuTimingStats" };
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
struct foundation::reflect::Describe<ocean_loom::GpuScopeTiming>
{
    using T = ocean_loom::GpuScopeTiming;

    static constexpr std::string_view Name{ "ocean.GpuScopeTiming" };
    static constexpr std::tuple Fields
    {
        Field<T, std::string>{ "Name", &T::Name },
        Field<T, std::string>{ "Queue", &T::Queue },
        Field<T, int32_t>{ "Depth", &T::Depth },
        Field<T, ocean_loom::GpuTimingStats>{ "Time", &T::Time },
    };
};

template<>
struct foundation::reflect::Describe<ocean_loom::FrameTimingsReply>
{
    using T = ocean_loom::FrameTimingsReply;

    static constexpr std::string_view Name{ "ocean.FrameTimingsReply" };
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>{ "Frames", &T::Frames },
        Field<T, uint64_t>{ "FirstFrame", &T::FirstFrame },
        Field<T, uint64_t>{ "LastFrame", &T::LastFrame },
        Field<T, int32_t>{ "AsyncSubmissions", &T::AsyncSubmissions },
        Field<T, double>{ "FrameIntervalUs", &T::FrameIntervalUs, { .Unit = "us" } },
        Field<T, ocean_loom::GpuTimingStats>{ "Busy", &T::Busy },
        Field<T, bool>{ "Optimized", &T::Optimized },
        Field<T, bool>{ "Validation", &T::Validation },
        Field<T, bool>{ "Paused", &T::Paused },
        Field<T, bool>{ "Repeatable", &T::Repeatable },
        Field<T, int32_t>{ "ScreenWidth", &T::ScreenWidth, { .Unit = "px" } },
        Field<T, int32_t>{ "ScreenHeight", &T::ScreenHeight, { .Unit = "px" } },
        Field<T, uint64_t>{ "DroppedScopes", &T::DroppedScopes },
        Field<T, uint64_t>{ "DroppedBlocks", &T::DroppedBlocks },
        Field<T, uint64_t>{ "LostBlocks", &T::LostBlocks },
        Field<T, std::vector<ocean_loom::GpuScopeTiming>>{ "Scopes", &T::Scopes },
    };
};

namespace ocean_loom
{
    struct OceanLoomTools::State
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
                ArcballCamera::State nextState = Host.Camera.Current;
                nextState.Yaw = params.Yaw * k_DegreesToRadians;
                nextState.Pitch = params.Pitch * k_DegreesToRadians;
                nextState.Distance = params.Distance;
                Host.Camera.SetState(nextState);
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
                Host.Camera.LookAt(math::Float3{ params.Eye[0], params.Eye[1], params.Eye[2] },
                                   math::Float3{ params.Target[0], params.Target[1], params.Target[2] });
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
                Host.Clock.SetPaused(params.Paused);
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
                Host.Clock.SetTime(params.Time);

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
                Host.Clock.Step(params.Frames, params.Seconds);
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
                Host.Settings.Temporal.RepeatableFrames = params.Enabled;
                token.Complete(Host.readFrame());
            }

            State& Host;
        };

        struct DebugViewCommand
        {
            static constexpr std::string_view Name{ "debug.view" };
            static constexpr std::string_view Doc{ "Switches the shader debug views by name." };
            using Params = DebugViewParams;
            using Reply = DebugViewReply;

            void Run(const Params& params, agent::ReplyToken<Reply> token)
            {
                const int32_t surface =
                    params.Surface.empty() ? Host.Settings.Debug.SurfaceDebugMode
                                           : FindModeName(k_SurfaceDebugModes, params.Surface);
                const int32_t atmosphere =
                    params.Atmosphere.empty() ? Host.Settings.Debug.AtmosphereDebugMode
                                              : FindModeName(k_AtmosphereDebugModes, params.Atmosphere);
                const int32_t ssr =
                    params.Ssr.empty() ? Host.Settings.Debug.SsrDebugMode
                                       : FindModeName(k_SsrDebugModes, params.Ssr);

                if (surface < 0 || atmosphere < 0 || ssr < 0)
                {
                    token.Fail(std::format("a debug view name is unknown. {}", DebugViewChoices()));
                    return;
                }

                Host.Settings.Debug.SurfaceDebugMode = surface;
                Host.Settings.Debug.AtmosphereDebugMode = atmosphere;
                Host.Settings.Debug.SsrDebugMode = ssr;

                token.Complete(DebugViewReply
                {
                    .Surface = std::string{ k_SurfaceDebugModes[static_cast<size_t>(surface)] },
                    .Atmosphere = std::string{ k_AtmosphereDebugModes[static_cast<size_t>(atmosphere)] },
                    .Ssr = std::string{ k_SsrDebugModes[static_cast<size_t>(ssr)] },
                    .Choices = DebugViewChoices(),
                });
            }

            State& Host;
        };

        struct AudioPlayCommand
        {
            static constexpr std::string_view Name{ "audio.play" };
            static constexpr std::string_view Doc{ "Plays a sound file once over the ambiance layers. The output must run (--ambiance)." };
            using Params = AudioPlayParams;
            using Reply = AudioPlayReply;

            void Run(const Params& params, agent::ReplyToken<Reply> token)
            {
                const std::expected<StartedOneShot, std::string> started = Host.AmbianceOutput.PlayOnce(OneShotRequest
                {
                    .File = std::filesystem::path{ params.File },
                    .VolumeDb = params.VolumeDb,
                    .FadeInMilliseconds = params.FadeInMilliseconds,
                });

                if (!started.has_value())
                {
                    token.Fail(started.error());
                    return;
                }

                token.Complete(AudioPlayReply{ .Seconds = started->Seconds, .Voice = started->Voice.Index });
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
                const std::optional<int32_t> index = FindCaptureTarget(params.Target);

                if (!index.has_value())
                {
                    token.Fail(std::format("the target '{}' is unknown. {}", params.Target, CaptureTargetChoices()));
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

        explicit State(const ToolHostContext& context) :
            Device{ context.Device },
            Resources{ context.Resources },
            TargetSwapchain{ context.TargetSwapchain },
            Settings{ context.Settings },
            Clock{ context.Clock },
            Camera{ context.Camera },
            Exposure{ context.Exposure },
            AmbianceOutput{ context.AmbianceOutput },
            ToolPort{ context.ToolPort },
            Validation{ context.Validation },
            CameraGet{ *this },
            CameraSet{ *this },
            CameraLookAt{ *this },
            FrameInfo{ *this },
            FrameWait{ *this },
            FramePause{ *this },
            FrameTime{ *this },
            FrameStep{ *this },
            FrameRepeatable{ *this },
            DebugView{ *this },
            AudioPlay{ *this },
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
                                                                  context.CaptureDirectory,
                                                                  1u);
            }

            const agent::ObjectChanged settingsChanged =
                agent::ObjectChanged::Create<State, &State::onSettingsChanged>(this);
            const agent::ObjectChanged seaChanged =
                agent::ObjectChanged::Create<State, &State::onSeaStateChanged>(this);
            const agent::ObjectChanged exposureChanged =
                agent::ObjectChanged::Create<State, &State::onExposureChanged>(this);

            const std::array errors
            {
                Registry.AddObject(k_SettingsObject, Settings, settingsChanged),
                Registry.AddObject(k_SeaObject, Settings.Sea.State, seaChanged),
                Registry.AddObject(k_ExposureObject, Exposure, exposureChanged),
                // the frame loop applies the ambiance settings every frame, so a write needs no callback
                Registry.AddObject(k_AudioObject, context.Ambiance),
                Registry.AddCommand(CameraGet),
                Registry.AddCommand(CameraSet),
                Registry.AddCommand(CameraLookAt),
                Registry.AddCommand(FrameInfo),
                Registry.AddCommand(FrameWait),
                Registry.AddCommand(FramePause),
                Registry.AddCommand(FrameTime),
                Registry.AddCommand(FrameStep),
                Registry.AddCommand(FrameRepeatable),
                Registry.AddCommand(DebugView),
                Registry.AddCommand(AudioPlay),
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

            Registry.Freeze();
        }

        void onSettingsChanged(std::string_view field_path) noexcept
        {
            if (field_path.starts_with("Sea.State"))
            {
                SeaStateDirty = true;
            }

            if (field_path.starts_with("Atmosphere"))
            {
                AtmosphereDirty = true;
            }

            if (field_path == "Temporal.AutoExposureSpeed")
            {
                Exposure.Speed = Settings.Temporal.AutoExposureSpeed;
            }
        }

        void onSeaStateChanged(std::string_view field_path) noexcept
        {
            static_cast<void>(field_path);
            SeaStateDirty = true;
        }

        void onExposureChanged(std::string_view field_path) noexcept
        {
            static_cast<void>(field_path);
            Settings.Temporal.AutoExposureSpeed = Exposure.Speed;
        }

        [[nodiscard]] CameraReply readCamera() const noexcept
        {
            return CameraReply
            {
                .Yaw = Camera.Current.Yaw * k_RadiansToDegrees,
                .Pitch = Camera.Current.Pitch * k_RadiansToDegrees,
                .Distance = Camera.Current.Distance,
                .Target = { Camera.Current.Target.x, Camera.Current.Target.y, Camera.Current.Target.z },
            };
        }

        [[nodiscard]] FrameReply readFrame() const noexcept
        {
            return FrameReply
            {
                .Frame = FrameNumber,
                .SimulationTime = static_cast<float>(Clock.Time()),
                .Paused = Clock.Paused(),
                .Repeatable = Settings.Temporal.RepeatableFrames,
                .ScreenWidth = ScreenWidth,
                .ScreenHeight = ScreenHeight,
            };
        }

        void queueCapture(QueuedCapture request)
        {
            const auto failToken = [](CaptureToken& token, std::string message)
            {
                const auto fail = [&message](auto& typed)
                {
                    typed.Fail(std::move(message));
                };

                std::visit(fail, token);
            };

            if (Capture == nullptr)
            {
                failToken(request.Token, "capture is off: the swapchain images cannot be a transfer source");
                return;
            }

            const bool wholeScreen = request.Width == 0 && request.Height == 0 && !request.Pixel;
            const bool inside = request.X >= 0 && request.Y >= 0 && request.Width > 0 && request.Height > 0 &&
                                request.X + request.Width <= ScreenWidth && request.Y + request.Height <= ScreenHeight;

            if (request.TargetIndex < 0 && !wholeScreen && !inside)
            {
                failToken(request.Token, std::format("the area x={} y={} width={} height={} is not inside {}x{}",
                                                     request.X, request.Y, request.Width, request.Height,
                                                     ScreenWidth, ScreenHeight));
                return;
            }

            if (!IsSafeCaptureName(request.Name))
            {
                failToken(request.Token, std::format("the name '{}' is refused: use up to {} letters, digits, '_' and '-'",
                                                     request.Name, k_MaxCaptureNameLength));
                return;
            }

            if (request.Name.empty())
            {
                const std::string_view kind =
                    (request.TargetIndex >= 0) ? k_CaptureTargets[static_cast<size_t>(request.TargetIndex)].Name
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
                const auto matchesTicket = [&result](const CaptureInFlight& flight)
                {
                    return flight.Ticket == result.Ticket;
                };
                const auto found = std::ranges::find_if(CapturesInFlight, matchesTicket);

                if (found == CapturesInFlight.end())
                {
                    continue;
                }

                finishCapture(*found, result);
                CapturesInFlight.erase(found);
            }
        }

        void finishCapture(CaptureInFlight& flight, const capture::CaptureResult& result)
        {
            if (!result.Succeeded)
            {
                const auto fail = [](auto& typed)
                {
                    typed.Fail("the capture could not be read back or written");
                };

                std::visit(fail, flight.Token);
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
                const CaptureTargetEntry& entry = k_CaptureTargets[static_cast<size_t>(flight.TargetIndex)];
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

            const auto isFinished = [](const PendingWait& wait)
            {
                return wait.FramesLeft <= 0;
            };

            std::erase_if(Waits, isFinished);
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
                    const auto matchesTiming = [&timing](const ScopeSamples& samples)
                    {
                        return samples.Hash == timing.Hash;
                    };
                    auto known = std::ranges::find_if(pending.Scopes, matchesTiming);

                    if (known == pending.Scopes.end())
                    {
                        pending.Scopes.push_back(ScopeSamples
                        {
                            .Hash = timing.Hash,
                            .Depth = static_cast<int32_t>(timing.Depth),
                        });
                        known = std::prev(pending.Scopes.end());
                    }

                    const size_t scopeIndex = static_cast<size_t>(std::distance(pending.Scopes.begin(), known));
                    const auto matchesScope = [scopeIndex](const std::pair<size_t, double>& total)
                    {
                        return total.first == scopeIndex;
                    };
                    const auto total = std::ranges::find_if(frameTotals, matchesScope);

                    if (total == frameTotals.end())
                    {
                        frameTotals.emplace_back(scopeIndex, timing.Nanoseconds);
                    }
                    else
                    {
                        total->second += timing.Nanoseconds;
                    }
                }

                for (const auto& [scopeIndex, nanoseconds] : frameTotals)
                {
                    pending.Scopes[scopeIndex].SamplesUs.push_back(static_cast<float>(nanoseconds / 1000.0));
                }
            }

            const auto isFinished = [](const PendingTimings& pending)
            {
                return pending.FramesTaken >= pending.FramesWanted;
            };

            for (PendingTimings& pending : Timings)
            {
                if (isFinished(pending))
                {
                    pending.Token.Complete(buildTimingsReply(pending));
                }
            }

            std::erase_if(Timings, isFinished);
        }

        [[nodiscard]] FrameTimingsReply buildTimingsReply(PendingTimings& pending) const
        {
            const std::chrono::steady_clock::time_point ended = pending.Ended.value_or(std::chrono::steady_clock::now());
            const std::chrono::duration<double, std::micro> elapsed = ended - pending.Started;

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
                .Paused = Clock.Paused(),
                .Repeatable = Settings.Temporal.RepeatableFrames,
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
                                                                 TargetId id) const noexcept
        {
            auto makeImageSource = [&](loom::ResourceKey<loom::Image> key,
                                       ImageFormat format,
                                       rhi::ImageAspect aspect) -> std::optional<TargetSource>
            {
                const GraphicsResource resource = context.ImageOf(key);

                if (!static_cast<bool>(resource))
                {
                    return std::nullopt;
                }

                const ResourceDescription info = context.ImageInfoOf(key);

                if (info.Width <= 0 || info.Height <= 0)
                {
                    return std::nullopt;
                }

                capture::CaptureSource source{};
                source.Image = rhi::ImageHandle{ resource.VkHandle };
                source.Width = static_cast<uint32_t>(info.Width);
                source.Height = static_cast<uint32_t>(info.Height);
                source.Format = format;
                source.Encoding = capture::CaptureEncoding::LinearExtendedSRGB;
                source.CurrentLayout = rhi::ImageLayout::TransferSource;
                source.SrcStages = rhi::PipelineStage::Copy;
                source.SrcAccess = rhi::Access::None;
                source.FinalLayout = rhi::ImageLayout::TransferSource;
                source.DstStages = rhi::PipelineStage::Copy;
                source.DstAccess = rhi::Access::None;
                source.Aspect = aspect;
                return source;
            };

            auto makeBufferSource = [&](loom::ResourceKey<loom::Buffer> key,
                                        uint64_t bytes) -> std::optional<TargetSource>
            {
                const GraphicsResource resource = context.BufferOf(key);

                if (!static_cast<bool>(resource))
                {
                    return std::nullopt;
                }

                return capture::BufferCaptureSource
                {
                    .Buffer = rhi::BufferHandle{ resource.VkHandle },
                    .Offset = 0u,
                    .Bytes = bytes,
                    .SrcStages = rhi::PipelineStage::Copy,
                    .SrcAccess = rhi::Access::None,
                    .DstStages = rhi::PipelineStage::Copy,
                };
            };

            switch (id)
            {
            case TargetId::Invalid:
                return std::nullopt;
            case TargetId::Scene:
                return makeImageSource(ocean::OceanTemporalGraph::HdrResolvedKey(),
                                       CommonFormats::RGBA16_Float,
                                       rhi::ImageAspect::Color);
            case TargetId::HdrLighting:
                return makeImageSource(ocean::OceanWaterGraph::HdrLightingKey(),
                                       CommonFormats::RGBA16_Float,
                                       rhi::ImageAspect::Color);
            case TargetId::NormalSigma:
                return makeImageSource(ocean::OceanSurfaceGraph::GBufferNormalSigmaKey(),
                                       CommonFormats::RGBA16_Float,
                                       rhi::ImageAspect::Color);
            case TargetId::NormalSigmaFiltered:
                return makeImageSource(ocean::OceanWaterGraph::GBufferNormalSigmaFilteredKey(),
                                       CommonFormats::RGBA16_Float,
                                       rhi::ImageAspect::Color);
            case TargetId::FoamSss:
                return makeImageSource(ocean::OceanSurfaceGraph::GBufferFoamSssKey(),
                                       CommonFormats::RGBA16_Float,
                                       rhi::ImageAspect::Color);
            case TargetId::MotionFoam:
                return makeImageSource(ocean::OceanSurfaceGraph::GBufferMotionFoamKey(),
                                       CommonFormats::RGBA16_Float,
                                       rhi::ImageAspect::Color);
            case TargetId::OpaqueColor:
                return makeImageSource(scene::SceneDeferredGraph::SceneColorKey(),
                                       CommonFormats::RGBA16_Float,
                                       rhi::ImageAspect::Color);
            case TargetId::OceanDepth:
                return makeImageSource(scene::SceneDeferredGraph::DepthKey(),
                                       CommonFormats::Depth32,
                                       rhi::ImageAspect::Depth);
            case TargetId::OpaqueDepth:
                return makeImageSource(scene::SceneDeferredGraph::OpaqueDepthKey(),
                                       CommonFormats::R32_Float,
                                       rhi::ImageAspect::Color);
            case TargetId::ExposureState:
                return makeBufferSource(ocean::OceanTemporalGraph::ExposureStateKey(), sizeof(float) * 4u);
            case TargetId::ExposureEv:
                return makeBufferSource(ocean::OceanTemporalGraph::CompositeExposureEvKey(), sizeof(float));
            case TargetId::Transmittance:
                return makeImageSource(ocean::OceanAtmosphereGraph::TransmittanceLutKey(),
                                       CommonFormats::RGBA16_Float,
                                       rhi::ImageAspect::Color);
            case TargetId::MultiScatter:
                return makeImageSource(ocean::OceanAtmosphereGraph::MultiScatterLutKey(),
                                       CommonFormats::RGBA16_Float,
                                       rhi::ImageAspect::Color);
            case TargetId::SkyView:
                return makeImageSource(ocean::OceanAtmosphereGraph::SkyViewLutKey(),
                                       CommonFormats::RGBA16_Float,
                                       rhi::ImageAspect::Color);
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
                const CaptureTargetEntry& entry = k_CaptureTargets[static_cast<size_t>(request.TargetIndex)];
                const std::optional<TargetSource> source = targetSourceOf(context, entry.Id);

                if (!source.has_value())
                {
                    const auto fail = [](auto& typed)
                    {
                        typed.Fail("the requested target is not available in this graph");
                    };

                    std::visit(fail, request.Token);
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
                    const auto fail = [](auto& typed)
                    {
                        typed.Fail("the target could not be copied");
                    };

                    std::visit(fail, request.Token);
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

            const std::optional<loom::AcquiredTarget> acquired = context.TargetOf(k_Screen);

            if (!acquired.has_value())
            {
                const auto fail = [](auto& typed)
                {
                    typed.Fail("the screen target was not acquired");
                };

                std::visit(fail, request.Token);
                return;
            }

            const int32_t screenWidth = acquired->Extent.Width;
            const int32_t screenHeight = acquired->Extent.Height;
            const bool fits = request.X + request.Width <= screenWidth && request.Y + request.Height <= screenHeight;

            if (!fits)
            {
                const auto fail = [](auto& typed)
                {
                    typed.Fail("the screen changed size before the capture ran");
                };

                std::visit(fail, request.Token);
                return;
            }

            const std::optional<capture::CaptureEncoding> encoding =
                CaptureEncodingFor(TargetSwapchain.ImageFormat(), TargetSwapchain.ColorSpace());

            if (!encoding.has_value())
            {
                const auto fail = [](auto& typed)
                {
                    typed.Fail("the swapchain format cannot be captured");
                };

                std::visit(fail, request.Token);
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
                const auto fail = [](auto& typed)
                {
                    typed.Fail("the screen capture could not be recorded");
                };

                std::visit(fail, request.Token);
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

        const rhi::Device& Device;
        ResourceContext& Resources;
        Swapchain& TargetSwapchain;
        loom::Graph* Graph{ nullptr };
        ocean::OceanSettings& Settings;
        ocean::OceanClock& Clock;
        ArcballCamera& Camera;
        ExposureToolSettings& Exposure;
        OceanAmbiance& AmbianceOutput;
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
        bool SeaStateDirty{ false };
        bool AtmosphereDirty{ false };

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
        DebugViewCommand DebugView;
        AudioPlayCommand AudioPlay;
        AppQuitCommand AppQuit;
        CaptureScreenCommand CaptureScreen;
        CaptureRegionCommand CaptureRegion;
        CapturePixelCommand CapturePixel;
        CaptureTargetCommand CaptureTargetCmd;
        FrameTimingsCommand FrameTimings;
        GraphExplainCommand GraphExplain;
    };

    OceanLoomTools::OceanLoomTools(const ToolHostContext& context) :
        state{ std::make_unique<State>(context) }
    {
    }

    OceanLoomTools::~OceanLoomTools()
    {
        StopServer();
        FlushCaptures();
    }

    void OceanLoomTools::AttachGraph(loom::Graph& graph)
    {
        state->Graph = &graph;
        state->ScopeNames.clear();

        for (const loom::KeyRef& passKey : graph.Compiled().PassKeys())
        {
            const uint64_t hash = rhi::HashGpuTimerName(passKey.Name);
            state->ScopeNames.emplace(hash, std::string{ passKey.Name });
        }
    }

    bool OceanLoomTools::StartServer()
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

    void OceanLoomTools::StopServer()
    {
        if (state->ServerRunning)
        {
            state->Server.Stop();
            state->ServerRunning = false;
        }
    }

    void OceanLoomTools::RunLine(std::string_view line, agent::ReplySink& sink, int64_t request_id)
    {
        agent::RunToolLine(state->Registry, line, sink, request_id);
    }

    void OceanLoomTools::FlushCaptures()
    {
        if (state->Capture != nullptr)
        {
            state->Capture->Flush();

            for (const capture::CaptureResult& result : state->Capture->TakeResults())
            {
                const auto matchesTicket = [&result](const State::CaptureInFlight& flight)
                {
                    return flight.Ticket == result.Ticket;
                };
                const auto found = std::ranges::find_if(state->CapturesInFlight, matchesTicket);

                if (found != state->CapturesInFlight.end())
                {
                    state->finishCapture(*found, result);
                    state->CapturesInFlight.erase(found);
                }
            }
        }
    }

    void OceanLoomTools::RegisterCapturePass(loom::GraphBuilder& graph, loom::AnchorKey after_ui)
    {
        const auto build = [this, after_ui](loom::RecordBuilder& pass)
        {
            pass.After(after_ui);
            pass.Uses(k_Screen, loom::ResourceAccess::Read, loom::ImageUse::TransferSource);
            pass.Uses(ocean::OceanTemporalGraph::HdrResolvedKey(),
                      loom::ResourceAccess::Read,
                      loom::ImageUse::TransferSource);
            pass.Uses(ocean::OceanWaterGraph::HdrLightingKey(),
                      loom::ResourceAccess::Read,
                      loom::ImageUse::TransferSource);
            pass.Uses(ocean::OceanSurfaceGraph::GBufferNormalSigmaKey(),
                      loom::ResourceAccess::Read,
                      loom::ImageUse::TransferSource);
            pass.Uses(ocean::OceanWaterGraph::GBufferNormalSigmaFilteredKey(),
                      loom::ResourceAccess::Read,
                      loom::ImageUse::TransferSource);
            pass.Uses(ocean::OceanSurfaceGraph::GBufferFoamSssKey(),
                      loom::ResourceAccess::Read,
                      loom::ImageUse::TransferSource);
            pass.Uses(ocean::OceanSurfaceGraph::GBufferMotionFoamKey(),
                      loom::ResourceAccess::Read,
                      loom::ImageUse::TransferSource);
            pass.Uses(scene::SceneDeferredGraph::SceneColorKey(),
                      loom::ResourceAccess::Read,
                      loom::ImageUse::TransferSource);
            pass.Uses(scene::SceneDeferredGraph::DepthKey(),
                      loom::ResourceAccess::Read,
                      loom::ImageUse::TransferSource);
            pass.Uses(scene::SceneDeferredGraph::OpaqueDepthKey(),
                      loom::ResourceAccess::Read,
                      loom::ImageUse::TransferSource);
            pass.Uses(ocean::OceanTemporalGraph::ExposureStateKey(),
                      loom::ResourceAccess::Read,
                      loom::BufferUse::TransferSource);
            pass.Uses(ocean::OceanTemporalGraph::CompositeExposureEvKey(),
                      loom::ResourceAccess::Read,
                      loom::BufferUse::TransferSource);
            pass.Uses(ocean::OceanAtmosphereGraph::TransmittanceLutKey(),
                      loom::ResourceAccess::Read,
                      loom::ImageUse::TransferSource);
            pass.Uses(ocean::OceanAtmosphereGraph::MultiScatterLutKey(),
                      loom::ResourceAccess::Read,
                      loom::ImageUse::TransferSource);
            pass.Uses(ocean::OceanAtmosphereGraph::SkyViewLutKey(),
                      loom::ResourceAccess::Read,
                      loom::ImageUse::TransferSource);
            pass.Record(Delegate<void(loom::RecordContext&)>::Create<OceanLoomTools, &OceanLoomTools::RecordCapture>(this));
        };

        graph.AddRecord(CapturePass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, build);
    }

    loom::PassKey OceanLoomTools::CapturePassKey() noexcept
    {
        return CapturePass;
    }

    void OceanLoomTools::BeginFrame(uint64_t frame_number, int32_t screen_width, int32_t screen_height)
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

    void OceanLoomTools::OnFrameSubmitted(uint64_t submit_value)
    {
        if (state->RecordedSlot >= 0)
        {
            state->SlotSubmitValues[static_cast<size_t>(state->RecordedSlot)] = submit_value;
            state->RecordedSlot = -1;
        }
    }

    bool OceanLoomTools::HasQueuedCapture() const noexcept
    {
        return !state->CaptureQueue.empty();
    }

    bool OceanLoomTools::CaptureHidesUi() const noexcept
    {
        return !state->CaptureQueue.empty() && state->CaptureQueue.front().HideUi;
    }

    bool OceanLoomTools::QuitRequested() const noexcept
    {
        return state->QuitRequested;
    }

    bool OceanLoomTools::ConsumeSeaStateDirty() noexcept
    {
        const bool dirty = state->SeaStateDirty;
        state->SeaStateDirty = false;
        return dirty;
    }

    bool OceanLoomTools::ConsumeAtmosphereDirty() noexcept
    {
        const bool dirty = state->AtmosphereDirty;
        state->AtmosphereDirty = false;
        return dirty;
    }

    void OceanLoomTools::RecordCapture(loom::RecordContext& context)
    {
        state->recordCapture(context);
    }

    void OceanLoomTools::RecordManualExposure(loom::RecordContext& context)
    {
        if (state->Exposure.Auto)
        {
            return;
        }

        const GraphicsResource buffer = context.BufferOf(ocean::OceanTemporalGraph::CompositeExposureEvKey());

        if (!static_cast<bool>(buffer))
        {
            return;
        }

        const uint32_t bits = std::bit_cast<uint32_t>(state->Exposure.Ev);
        context.CommandBuffer().FillBuffer(rhi::BufferHandle{ buffer.VkHandle }, 0u, sizeof(float), bits);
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

        template<size_t Count>
        int32_t FindModeName(const std::array<std::string_view, Count>& table, std::string_view name) noexcept
        {
            for (size_t index = 0u; index < table.size(); ++index)
            {
                if (EqualsIgnoreCase(table[index], name))
                {
                    return static_cast<int32_t>(index);
                }
            }

            return -1;
        }

        template<size_t Count>
        std::string JoinNames(const std::array<std::string_view, Count>& names)
        {
            std::string joined;

            for (size_t index = 0u; index < names.size(); ++index)
            {
                if (index > 0u)
                {
                    joined += ", ";
                }

                joined += names[index];
            }

            return joined;
        }

        std::string DebugViewChoices()
        {
            return std::format("Surface: {}. Atmosphere: {}. Ssr: {}.",
                               JoinNames(k_SurfaceDebugModes),
                               JoinNames(k_AtmosphereDebugModes),
                               JoinNames(k_SsrDebugModes));
        }

        std::optional<int32_t> FindCaptureTarget(std::string_view name) noexcept
        {
            for (size_t index = 0u; index < k_CaptureTargets.size(); ++index)
            {
                if (EqualsIgnoreCase(k_CaptureTargets[index].Name, name))
                {
                    return static_cast<int32_t>(index);
                }
            }

            return std::nullopt;
        }

        std::string CaptureTargetChoices()
        {
            std::string joined = "Targets: ";

            for (size_t index = 0u; index < k_CaptureTargets.size(); ++index)
            {
                if (index > 0u)
                {
                    joined += ", ";
                }

                joined += k_CaptureTargets[index].Name;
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
    }
}

namespace ocean_loom
{
    std::span<const std::string_view> SurfaceDebugModeNames() noexcept
    {
        return k_SurfaceDebugModes;
    }

    std::span<const std::string_view> AtmosphereDebugModeNames() noexcept
    {
        return k_AtmosphereDebugModes;
    }

    std::span<const std::string_view> SsrDebugModeNames() noexcept
    {
        return k_SsrDebugModes;
    }
}