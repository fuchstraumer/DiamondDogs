#include "OceanLoomTools.hpp"
#include "ArcballCamera.hpp"
#include "AtmosphereLoom.hpp"
#include "CommandBuffer.hpp"
#include "EngineToolHost.hpp"
#include "LoomKeys.hpp"
#include "OceanAmbiance.hpp"
#include "OceanAmbiance.reflect.hpp"
#include "OceanClock.hpp"
#include "OceanGraph.hpp"
#include "OceanSettings.hpp"
#include "OceanSettings.reflect.hpp"
#include "RecordContext.hpp"
#include "ResourceTypes.hpp"
#include "RhiHandle.hpp"
#include "SceneDeferredLoom.hpp"
#include "SeaState.reflect.hpp"
#include "SurfaceLoom.hpp"
#include "TemporalLoom.hpp"
#include "ToolRegistry.hpp"
#include "ToolReply.hpp"
#include "ToolResult.hpp"
#include "WaterLoom.hpp"
#include "math/MathStorage.hpp"
#include "reflect/Describe.hpp"
#include <array>
#include <bit>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <iostream>
#include <memory>
#include <numbers>
#include <span>
#include <string>
#include <string_view>
#include <tuple>

namespace ocean_loom
{
    namespace
    {
        constexpr loom::PassKey k_CapturePass{ "Ocean.Capture" };
        constexpr float k_RadiansToDegrees = 180.0f / std::numbers::pi_v<float>;
        constexpr float k_DegreesToRadians = std::numbers::pi_v<float> / 180.0f;

        constexpr std::string_view k_SettingsObject{ "ocean.settings" };
        constexpr std::string_view k_SeaObject{ "ocean.sea" };
        constexpr std::string_view k_ExposureObject{ "ocean.exposure" };
        constexpr std::string_view k_AudioObject{ "audio.settings" };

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

        using agent::engine::CaptureTargetDesc;
        using agent::engine::CaptureTargetFormat;
        using agent::engine::CaptureTargetKind;

        const std::array k_CaptureTargets
        {
            CaptureTargetDesc
            {
                .Name = "scene",
                .Kind = CaptureTargetKind::Image,
                .ImageKey = ocean::OceanTemporalGraph::HdrResolvedKey(),
                .Format = CaptureTargetFormat::Rgba16Float,
                .Dtype = "float16",
                .Channels = 4,
                .ChannelNames = "r,g,b,a",
                .ShowScale = { 1.0f, 1.0f, 1.0f, 0.0f },
                .ShowBias = { 0.0f, 0.0f, 0.0f, 0.0f },
                .Doc = "The HDR scene that the composite exposes and tonemaps: scene-linear AP1, after TAA.",
            },
            CaptureTargetDesc
            {
                .Name = "hdr_lighting",
                .Kind = CaptureTargetKind::Image,
                .ImageKey = ocean::OceanWaterGraph::HdrLightingKey(),
                .Format = CaptureTargetFormat::Rgba16Float,
                .Dtype = "float16",
                .Channels = 4,
                .ChannelNames = "r,g,b,a",
                .ShowScale = { 1.0f, 1.0f, 1.0f, 0.0f },
                .ShowBias = { 0.0f, 0.0f, 0.0f, 0.0f },
                .Doc = "The deferred lighting output before the TAA resolve: scene-linear AP1.",
            },
            CaptureTargetDesc
            {
                .Name = "normal_sigma",
                .Kind = CaptureTargetKind::Image,
                .ImageKey = ocean::OceanSurfaceGraph::GBufferNormalSigmaKey(),
                .Format = CaptureTargetFormat::Rgba16Float,
                .Dtype = "float16",
                .Channels = 4,
                .ChannelNames = "normal.x,normal.z,sigma2.x,sigma2.y",
                .ShowScale = { 0.5f, 0.5f, 10.0f, 0.0f },
                .ShowBias = { 0.5f, 0.5f, 0.0f, 0.0f },
                .Doc = "The surface G-buffer: world normal x and z, and LEADR slope variance x and z.",
            },
            CaptureTargetDesc
            {
                .Name = "normal_sigma_filtered",
                .Kind = CaptureTargetKind::Image,
                .ImageKey = ocean::OceanWaterGraph::GBufferNormalSigmaFilteredKey(),
                .Format = CaptureTargetFormat::Rgba16Float,
                .Dtype = "float16",
                .Channels = 4,
                .ChannelNames = "normal.x,normal.z,sigma2.x,sigma2.y",
                .ShowScale = { 0.5f, 0.5f, 10.0f, 0.0f },
                .ShowBias = { 0.5f, 0.5f, 0.0f, 0.0f },
                .Doc = "normal_sigma after the specular anti-aliasing pass widens the slope variance.",
            },
            CaptureTargetDesc
            {
                .Name = "foam_sss",
                .Kind = CaptureTargetKind::Image,
                .ImageKey = ocean::OceanSurfaceGraph::GBufferFoamSssKey(),
                .Format = CaptureTargetFormat::Rgba16Float,
                .Dtype = "float16",
                .Channels = 4,
                .ChannelNames = "whitecaps,underwater_foam,roughness,foam_luminance",
                .ShowScale = { 1.0f, 1.0f, 1.0f, 0.0f },
                .ShowBias = { 0.0f, 0.0f, 0.0f, 0.0f },
                .Doc = "Foam coverage, underwater foam, roughness, and foam luminance.",
            },
            CaptureTargetDesc
            {
                .Name = "motion_foam",
                .Kind = CaptureTargetKind::Image,
                .ImageKey = ocean::OceanSurfaceGraph::GBufferMotionFoamKey(),
                .Format = CaptureTargetFormat::Rgba16Float,
                .Dtype = "float16",
                .Channels = 4,
                .ChannelNames = "motion.u,motion.v,foam_normal.x,foam_normal.y",
                .ShowScale = { 50.0f, 50.0f, 0.5f, 0.0f },
                .ShowBias = { 0.5f, 0.5f, 0.5f, 0.0f },
                .Doc = "Screen motion in UV units and the foam normal map x and y.",
            },
            CaptureTargetDesc
            {
                .Name = "opaque_color",
                .Kind = CaptureTargetKind::Image,
                .ImageKey = scene::SceneDeferredGraph::SceneColorKey(),
                .Format = CaptureTargetFormat::Rgba16Float,
                .Dtype = "float16",
                .Channels = 4,
                .ChannelNames = "r,g,b,a",
                .ShowScale = { 1.0f, 1.0f, 1.0f, 0.0f },
                .ShowBias = { 0.0f, 0.0f, 0.0f, 0.0f },
                .Doc = "The lit opaque scene before the water (SceneDeferred SceneColor): scene-linear AP1.",
            },
            CaptureTargetDesc
            {
                .Name = "ocean_depth",
                .Kind = CaptureTargetKind::Image,
                .ImageKey = scene::SceneDeferredGraph::DepthKey(),
                .Format = CaptureTargetFormat::Depth32,
                .Dtype = "float32",
                .Channels = 1,
                .ChannelNames = "depth",
                .ShowScale = { 1.0f, 0.0f, 0.0f, 0.0f },
                .ShowBias = { 0.0f, 0.0f, 0.0f, 0.0f },
                .Doc = "The scene depth after the water draw. Reverse Z: 1 is near, 0 is far or nothing drawn.",
            },
            CaptureTargetDesc
            {
                .Name = "opaque_depth",
                .Kind = CaptureTargetKind::Image,
                .ImageKey = scene::SceneDeferredGraph::OpaqueDepthKey(),
                .Format = CaptureTargetFormat::R32Float,
                .Dtype = "float32",
                .Channels = 1,
                .ChannelNames = "depth",
                .ShowScale = { 1.0f, 0.0f, 0.0f, 0.0f },
                .ShowBias = { 0.0f, 0.0f, 0.0f, 0.0f },
                .Doc = "The opaque depth, copied before the water draw. Reverse Z: 1 is near, 0 is far.",
            },
            CaptureTargetDesc
            {
                .Name = "exposure_state",
                .Kind = CaptureTargetKind::Buffer,
                .BufferKey = ocean::OceanTemporalGraph::ExposureStateKey(),
                .BufferBytes = sizeof(float) * 4u,
                .Dtype = "float32",
                .Channels = 4,
                .ChannelNames = "adapted_luminance,target_ev100,adapted_ev100,mean_log2_luminance",
                .ShowScale = { 0.0f, 0.0f, 0.0f, 0.0f },
                .ShowBias = { 0.0f, 0.0f, 0.0f, 0.0f },
                .Doc = "Auto exposure state: adapted luminance, target EV100, adapted EV100, mean log2 luminance.",
            },
            CaptureTargetDesc
            {
                .Name = "exposure_ev",
                .Kind = CaptureTargetKind::Buffer,
                .BufferKey = ocean::OceanTemporalGraph::CompositeExposureEvKey(),
                .BufferBytes = sizeof(float),
                .Dtype = "float32",
                .Channels = 1,
                .ChannelNames = "exposure_ev",
                .ShowScale = { 0.0f, 0.0f, 0.0f, 0.0f },
                .ShowBias = { 0.0f, 0.0f, 0.0f, 0.0f },
                .Doc = "The exposure in stops that the composite used in this frame.",
            },
            CaptureTargetDesc
            {
                .Name = "transmittance",
                .Kind = CaptureTargetKind::Image,
                .ImageKey = ocean::OceanAtmosphereGraph::TransmittanceLutKey(),
                .Format = CaptureTargetFormat::Rgba16Float,
                .Dtype = "float16",
                .Channels = 4,
                .ChannelNames = "r,g,b,a",
                .ShowScale = { 1.0f, 1.0f, 1.0f, 0.0f },
                .ShowBias = { 0.0f, 0.0f, 0.0f, 0.0f },
                .Doc = "Hillaire (2020) 256x64 atmospheric transmittance LUT (linear Rec.709).",
            },
            CaptureTargetDesc
            {
                .Name = "multi_scatter",
                .Kind = CaptureTargetKind::Image,
                .ImageKey = ocean::OceanAtmosphereGraph::MultiScatterLutKey(),
                .Format = CaptureTargetFormat::Rgba16Float,
                .Dtype = "float16",
                .Channels = 4,
                .ChannelNames = "r,g,b,a",
                .ShowScale = { 1.0f, 1.0f, 1.0f, 0.0f },
                .ShowBias = { 0.0f, 0.0f, 0.0f, 0.0f },
                .Doc = "Hillaire (2020) 32x32 multiple scattering transfer LUT Psi_ms (linear Rec.709).",
            },
            CaptureTargetDesc
            {
                .Name = "sky_view",
                .Kind = CaptureTargetKind::Image,
                .ImageKey = ocean::OceanAtmosphereGraph::SkyViewLutKey(),
                .Format = CaptureTargetFormat::Rgba16Float,
                .Dtype = "float16",
                .Channels = 4,
                .ChannelNames = "r,g,b,a",
                .ShowScale = { 1.0f, 1.0f, 1.0f, 0.0f },
                .ShowBias = { 0.0f, 0.0f, 0.0f, 0.0f },
                .Doc = "Hillaire (2020) 200x100 Sky-View LUT (scene-linear AP1).",
            },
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

        [[nodiscard]] bool EqualsIgnoreCase(std::string_view left, std::string_view right) noexcept;
        template<size_t Count>
        [[nodiscard]] int32_t FindModeName(const std::array<std::string_view, Count>& table,
                                           std::string_view name) noexcept;
        template<size_t Count>
        [[nodiscard]] std::string JoinNames(const std::array<std::string_view, Count>& names);
        [[nodiscard]] std::string DebugViewChoices();
        [[nodiscard]] agent::engine::ValidationMode ToEngineValidation(ValidationMode mode) noexcept;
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

namespace ocean_loom
{
    struct OceanLoomTools::State
    {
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
            static constexpr std::string_view Doc{
                "Plays a sound file once over the ambiance layers. The output must run (--ambiance)."
            };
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

        static agent::engine::CameraState getCamera(void* user_data) noexcept
        {
            const State& self = *static_cast<const State*>(user_data);
            return agent::engine::CameraState
            {
                .YawDeg = self.Camera.Current.Yaw * k_RadiansToDegrees,
                .PitchDeg = self.Camera.Current.Pitch * k_RadiansToDegrees,
                .Distance = self.Camera.Current.Distance,
                .Target = { self.Camera.Current.Target.x, self.Camera.Current.Target.y, self.Camera.Current.Target.z },
            };
        }

        static void setCamera(void* user_data, float yaw_deg, float pitch_deg, float distance) noexcept
        {
            State& self = *static_cast<State*>(user_data);
            ArcballCamera::State nextState = self.Camera.Current;
            nextState.Yaw = yaw_deg * k_DegreesToRadians;
            nextState.Pitch = pitch_deg * k_DegreesToRadians;
            nextState.Distance = distance;
            self.Camera.SetState(nextState);
        }

        static void lookAtCamera(void* user_data,
                                 const std::array<float, 3>& eye,
                                 const std::array<float, 3>& target) noexcept
        {
            State& self = *static_cast<State*>(user_data);
            self.Camera.LookAt(math::Float3{ eye[0], eye[1], eye[2] },
                               math::Float3{ target[0], target[1], target[2] });
        }

        static agent::engine::ClockState getClock(void* user_data) noexcept
        {
            const State& self = *static_cast<const State*>(user_data);
            return agent::engine::ClockState
            {
                .Time = self.Clock.Time(),
                .Paused = self.Clock.Paused(),
                .Repeatable = self.Settings.Temporal.RepeatableFrames,
            };
        }

        static void setPaused(void* user_data, bool paused) noexcept
        {
            State& self = *static_cast<State*>(user_data);
            self.Clock.SetPaused(paused);
        }

        static void setTime(void* user_data, double time_seconds) noexcept
        {
            State& self = *static_cast<State*>(user_data);
            self.Clock.SetTime(time_seconds);
        }

        static void stepClock(void* user_data, int32_t frames, double seconds) noexcept
        {
            State& self = *static_cast<State*>(user_data);
            self.Clock.Step(frames, seconds);
        }

        static void setRepeatable(void* user_data, bool enabled) noexcept
        {
            State& self = *static_cast<State*>(user_data);
            self.Settings.Temporal.RepeatableFrames = enabled;
        }

        explicit State(const ToolHostContext& context) :
            Settings{ context.Settings },
            Clock{ context.Clock },
            Camera{ context.Camera },
            Exposure{ context.Exposure },
            AmbianceOutput{ context.AmbianceOutput },
            EngineHost{ agent::engine::EngineToolHostConfig
            {
                .Device = context.Device,
                .Resources = context.Resources,
                .TargetSwapchain = context.TargetSwapchain,
                .ScreenTarget = k_Screen,
                .CapturePass = k_CapturePass,
                .Camera = agent::engine::CameraAdapter
                {
                    .GetState = &State::getCamera,
                    .SetState = &State::setCamera,
                    .LookAt = &State::lookAtCamera,
                    .UserData = this,
                },
                .Clock = agent::engine::ClockAdapter
                {
                    .GetState = &State::getClock,
                    .SetPaused = &State::setPaused,
                    .SetTime = &State::setTime,
                    .Step = &State::stepClock,
                    .SetRepeatable = &State::setRepeatable,
                    .UserData = this,
                },
                .CaptureTargets = k_CaptureTargets,
                .CaptureDirectory = context.CaptureDirectory,
                .ToolPort = context.ToolPort,
                .Validation = ToEngineValidation(context.Validation),
            } },
            DebugView{ *this },
            AudioPlay{ *this }
        {
            agent::ToolRegistry& registry = EngineHost.Registry();
            const agent::ObjectChanged settingsChanged =
                agent::ObjectChanged::Create<State, &State::onSettingsChanged>(this);
            const agent::ObjectChanged seaChanged =
                agent::ObjectChanged::Create<State, &State::onSeaStateChanged>(this);
            const agent::ObjectChanged exposureChanged =
                agent::ObjectChanged::Create<State, &State::onExposureChanged>(this);

            const std::array errors
            {
                registry.AddObject(k_SettingsObject, Settings, settingsChanged),
                registry.AddObject(k_SeaObject, Settings.Sea.State, seaChanged),
                registry.AddObject(k_ExposureObject, Exposure, exposureChanged),
                // The frame loop applies the ambiance settings every frame, so a write needs no callback.
                registry.AddObject(k_AudioObject, context.Ambiance),
                registry.AddCommand(DebugView),
                registry.AddCommand(AudioPlay),
            };

            for (const agent::ToolResultCode error : errors)
            {
                if (error != agent::ToolResultCode::Success)
                {
                    std::cerr << std::format("tools: registration failed: {}\n", agent::ToString(error));
                }
            }

            EngineHost.FreezeRegistry();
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

        ocean::OceanSettings& Settings;
        ocean::OceanClock& Clock;
        ArcballCamera& Camera;
        ExposureToolSettings& Exposure;
        OceanAmbiance& AmbianceOutput;
        agent::engine::EngineToolHost EngineHost;
        bool SeaStateDirty{ false };
        bool AtmosphereDirty{ false };

        DebugViewCommand DebugView;
        AudioPlayCommand AudioPlay;
    };

    OceanLoomTools::OceanLoomTools(const ToolHostContext& context) :
        state{ std::make_unique<State>(context) }
    {
    }

    OceanLoomTools::~OceanLoomTools() = default;

    void OceanLoomTools::AttachGraph(loom::Graph& graph)
    {
        state->EngineHost.AttachGraph(graph);
    }

    bool OceanLoomTools::StartServer()
    {
        return state->EngineHost.StartServer();
    }

    void OceanLoomTools::StopServer()
    {
        state->EngineHost.StopServer();
    }

    void OceanLoomTools::RunLine(std::string_view line, agent::ReplySink& sink, int64_t request_id)
    {
        state->EngineHost.RunLine(line, sink, request_id);
    }

    void OceanLoomTools::FlushCaptures()
    {
        state->EngineHost.FlushCaptures();
    }

    void OceanLoomTools::RegisterCapturePass(loom::GraphBuilder& graph, loom::AnchorKey after_ui)
    {
        state->EngineHost.RegisterCapturePass(graph, after_ui);
    }

    loom::PassKey OceanLoomTools::CapturePassKey() noexcept
    {
        return k_CapturePass;
    }

    void OceanLoomTools::BeginFrame(uint64_t frame_number, int32_t screen_width, int32_t screen_height)
    {
        state->EngineHost.BeginFrame(frame_number, screen_width, screen_height);
    }

    void OceanLoomTools::OnFrameSubmitted(uint64_t submit_value)
    {
        state->EngineHost.OnFrameSubmitted(submit_value);
    }

    bool OceanLoomTools::HasQueuedCapture() const noexcept
    {
        return state->EngineHost.HasQueuedCapture();
    }

    bool OceanLoomTools::CaptureHidesUi() const noexcept
    {
        return state->EngineHost.CaptureHidesUi();
    }

    bool OceanLoomTools::QuitRequested() const noexcept
    {
        return state->EngineHost.QuitRequested();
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
        state->EngineHost.RecordCapture(context);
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

        agent::engine::ValidationMode ToEngineValidation(ValidationMode mode) noexcept
        {
            switch (mode)
            {
            case ValidationMode::Disabled:
                return agent::engine::ValidationMode::Disabled;
            case ValidationMode::Enabled:
                return agent::engine::ValidationMode::Enabled;
            case ValidationMode::Invalid:
                return agent::engine::ValidationMode::Invalid;
            }

            return agent::engine::ValidationMode::Enabled;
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
