#pragma once
#ifndef OCEAN_FFT_LOOM_OCEAN_SETTINGS_REFLECT_HPP
#define OCEAN_FFT_LOOM_OCEAN_SETTINGS_REFLECT_HPP
#include "OceanSettings.hpp"
#include "SeaState.reflect.hpp"
#include "reflect/Describe.hpp"
#include <string_view>
#include <tuple>

// The one list of every ocean knob. Scene commands set a knob by its path ("Surface.LodScale"), snapshots write every
// path, and the agent tools list them. A field that is not described here cannot be set by any of those.

template<>
struct foundation::reflect::Describe<ocean::CdlodSettings>
{
    using T = ocean::CdlodSettings;

    static constexpr std::string_view Name{ "ocean.CdlodSettings" };
    static constexpr std::string_view Doc{ "The quadtree that selects the surface patches" };
    // FrustumPlanes, CameraPosition, RootCenter, PlanetRadius, and Pad are runtime/alignment fields
    static constexpr size_t UndescribedMembers{ 5 };

    static constexpr std::tuple Fields
    {
        Field<T, float>{ "WorldExtent", &T::WorldExtent, { .Unit = "m", .Range = FieldRange{ 1.0, 1.0e7 } } },
        Field<T, float>{ "MaxWaveHeight", &T::MaxWaveHeight, { .Unit = "m", .Range = FieldRange{ 0.0, 100.0 } } },
        Field<T, float>
        {
            "MorphStartRatio",
            &T::MorphStartRatio,
            {
                .Range = FieldRange{ 0.0, 0.99 },
                .Doc = "Where the morph to the parent level starts, between this level's range and the parent's",
            },
        },
        Field<T, uint32_t>{ "MaxLevel", &T::MaxLevel, { .Range = FieldRange{ 1.0, 15.0 } } },
        Field<T, uint32_t>{ "BaseGridCount", &T::BaseGridCount, { .Range = FieldRange{ 1.0, 1024.0 } } },
        Field<T, float>{ "LodDistanceScale", &T::LodDistanceScale, { .Range = FieldRange{ 0.1, 16.0 } } },
        Field<T, uint32_t>{ "MaxSelectedPatches", &T::MaxSelectedPatches, { .ReadOnly = true } },
        Field<T, uint32_t>{ "MaxNodes", &T::MaxNodes, { .ReadOnly = true } },
    };
};

// TexelSizes (a Float2) has no reflected value type yet, so the graph sets it and tools cannot
template<>
struct foundation::reflect::Describe<ocean::FoamSettingsLoom>
{
    using T = ocean::FoamSettingsLoom;

    static constexpr std::string_view Name{ "ocean.FoamSettings" };
    static constexpr std::string_view Doc{ "The persistent foam, stepped with the simulation" };
    // TexelSizes (math::Float2) is set by the graph and not exposed here
    static constexpr size_t UndescribedMembers{ 1 };

    static constexpr std::tuple Fields
    {
        Field<T, uint32_t>{ "Enabled", &T::Enabled, { .Range = FieldRange{ 0.0, 1.0 } } },
        Field<T, int32_t>{ "Resolution", &T::Resolution, { .ReadOnly = true } },
        Field<T, float>{ "DecayTime", &T::DecayTime, { .Unit = "s", .Range = FieldRange{ 0.01, 120.0 } } },
        Field<T, float>{ "PersistenceGain", &T::PersistenceGain, { .Range = FieldRange{ 0.0, 16.0 } } },
        Field<T, float>{ "ThresholdRaise", &T::ThresholdRaise, { .Range = FieldRange{ 0.0, 2.0 } } },
        Field<T, float>{ "ResidualAmount", &T::ResidualAmount, { .Range = FieldRange{ 0.0, 4.0 } } },
        Field<T, float>{ "ResidualSoftness", &T::ResidualSoftness, { .Range = FieldRange{ 0.0, 1.0 } } },
        Field<T, float>{ "TextureTileSize", &T::TextureTileSize, { .Unit = "m", .Range = FieldRange{ 0.1, 64.0 } } },
        Field<T, float>{ "WindDrift", &T::WindDrift, { .Range = FieldRange{ 0.0, 0.2 } } },
        Field<T, int32_t>{ "ReplaySteps", &T::ReplaySteps, { .Range = FieldRange{ 1.0, 1024.0 } } },
    };
};

template<>
struct foundation::reflect::Describe<ocean::SeaStateMaskSettings>
{
    using T = ocean::SeaStateMaskSettings;

    static constexpr std::string_view Name{ "ocean.SeaStateMaskSettings" };
    static constexpr std::string_view Doc{ "Large-scale variation of the wind sea's energy: gusts and calm patches" };

    static constexpr std::tuple Fields
    {
        Field<T, bool>{ "Enabled", &T::Enabled },
        Field<T, float>
        {
            "WorldSize",
            &T::WorldSize,
            { .Unit = "m", .Range = FieldRange{ 1024.0, 65536.0 }, .Doc = "The mask's tile; it repeats at this distance" },
        },
        Field<T, float>
        {
            "FeatureSize",
            &T::FeatureSize,
            {
                .Unit = "m",
                .Range = FieldRange{ 300.0, 8192.0 },
                .Doc = "The first octave's wavelength. Keep it well above the 175 m cascade",
            },
        },
        Field<T, int32_t>{ "OctaveCount", &T::OctaveCount, { .Range = FieldRange{ 1.0, 8.0 } } },
        Field<T, float>{ "Lacunarity", &T::Lacunarity, { .Range = FieldRange{ 1.5, 3.0 } } },
        Field<T, float>{ "Gain", &T::Gain, { .Range = FieldRange{ 0.1, 0.9 } } },
        Field<T, uint32_t>{ "Seed", &T::Seed },
        Field<T, bool>
        {
            "UseBillow",
            &T::UseBillow,
            { .Doc = "Billow: rounded calm cells between lanes of wind. Off: fBm, softer and cloudier" },
        },
        Field<T, float>
        {
            "MinEnergy",
            &T::MinEnergy,
            { .Range = FieldRange{ 0.0, 2.0 }, .Doc = "The energy scale at the calmest point; 1 is the authored sea" },
        },
        Field<T, float>
        {
            "MaxEnergy",
            &T::MaxEnergy,
            { .Range = FieldRange{ 0.0, 2.0 }, .Doc = "The energy scale at the gustiest point; 1 is the authored sea" },
        },
        Field<T, float>{ "DriftSpeed", &T::DriftSpeed, { .Unit = "m/s", .Range = FieldRange{ 0.0, 30.0 } } },
        Field<T, float>
        {
            "Anisotropy",
            &T::Anisotropy,
            { .Range = FieldRange{ 1.0, 16.0 }, .Doc = "The along-wind stretch factor (>= 1) of the slicks in perfectly steady wind" },
        },
        Field<T, float>
        {
            "WindSteadiness",
            &T::WindSteadiness,
            { .Range = FieldRange{ 0.0, 1.0 }, .Doc = "0: gusty wind, short meandering windrows. 1: steady wind, long straight windrows" },
        },
    };
};

template<>
struct foundation::reflect::Describe<ocean::SeaSettings>
{
    using T = ocean::SeaSettings;

    static constexpr std::string_view Name{ "ocean.SeaSettings" };
    static constexpr std::string_view Doc{ "The sea state and how the cascades show it" };
    // SpectrumBase holds the spectrum fields not owned by SeaState
    static constexpr size_t UndescribedMembers{ 1 };

    static constexpr std::tuple Fields
    {
        Field<T, ocean::SeaState>{ "State", &T::State },
        Field<T, float>{ "Choppiness", &T::Choppiness, { .Range = FieldRange{ 0.0, 3.0 } } },
        Field<T, float>{ "TimeScale", &T::TimeScale, { .Range = FieldRange{ 0.0, 16.0 } } },
        Field<T, std::array<bool, ocean::k_SurfaceCascadeCount>>{ "CascadeEnabled", &T::CascadeEnabled },
        Field<T, std::array<float, ocean::k_SurfaceCascadeCount>>
        {
            "FoamWeights",
            &T::FoamWeights,
            { .Range = FieldRange{ 0.0, 2.0 } },
        },
        Field<T, bool>
        {
            "RotateCascades",
            &T::RotateCascades,
            { .Doc = "Rotates each cascade's lattice. Also rotates its wave directions: wrong for a wind sea" },
        },
        Field<T, float>{ "SeabedDepth", &T::SeabedDepth, { .Unit = "m", .Range = FieldRange{ 0.1, 1000.0 } } },
        Field<T, ocean::SeaStateMaskSettings>{ "Mask", &T::Mask },
    };
};

template<>
struct foundation::reflect::Describe<ocean::SurfaceSettings>
{
    using T = ocean::SurfaceSettings;

    static constexpr std::string_view Name{ "ocean.SurfaceSettings" };
    static constexpr std::string_view Doc{ "The surface mesh, its LOD, and the G-buffer material terms" };

    static constexpr std::tuple Fields
    {
        Field<T, ocean::CdlodSettings>{ "Cdlod", &T::Cdlod },
        Field<T, bool>{ "UseCdlod", &T::UseCdlod },
        Field<T, float>{ "LodScale", &T::LodScale, { .Range = FieldRange{ 1.0, 200.0 } } },
        Field<T, float>{ "CdlodMinQuadSize", &T::CdlodMinQuadSize, { .Unit = "m", .Range = FieldRange{ 0.0, 64.0 } } },
        Field<T, float>{ "CdlodQuadSizePerMeter", &T::CdlodQuadSizePerMeter, { .Range = FieldRange{ 0.0, 1.0 } } },
        Field<T, float>
        {
            "CdlodMaxHorizDisplacement",
            &T::CdlodMaxHorizDisplacement,
            { .Unit = "m", .Range = FieldRange{ 0.0, 100.0 } },
        },
        Field<T, float>{ "LeadrSlopeVarianceScale", &T::LeadrSlopeVarianceScale, { .Range = FieldRange{ 0.0, 4.0 } } },
        Field<T, bool>{ "UseCrestModulation", &T::UseCrestModulation },
        Field<T, float>{ "CrestModulationStrength", &T::CrestModulationStrength, { .Range = FieldRange{ 0.0, 3.0 } } },
        Field<T, bool>{ "UseSpecularAa", &T::UseSpecularAa },
        Field<T, float>{ "SpecularAaStrength", &T::SpecularAaStrength, { .Range = FieldRange{ 0.0, 4.0 } } },
        Field<T, float>{ "FoamRoughnessScale", &T::FoamRoughnessScale, { .Range = FieldRange{ 0.0, 4.0 } } },
        Field<T, float>{ "SeabedRoughnessScale", &T::SeabedRoughnessScale, { .Range = FieldRange{ 0.0, 4.0 } } },
        Field<T, float>{ "UnderwaterFoam", &T::UnderwaterFoam, { .Range = FieldRange{ 0.0, 4.0 } } },
        Field<T, float>{ "SunSpecular", &T::SunSpecular, { .Range = FieldRange{ 0.0, 4.0 } } },
        Field<T, float>{ "FoamAlbedoGain", &T::FoamAlbedoGain, { .Range = FieldRange{ 0.0, 8.0 } } },
        Field<T, float>{ "FoamNormalStrength", &T::FoamNormalStrength, { .Range = FieldRange{ 0.0, 4.0 } } },
    };
};

template<>
struct foundation::reflect::Describe<ocean::AtmosphereSettings>
{
    using T = ocean::AtmosphereSettings;

    static constexpr std::string_view Name{ "ocean.AtmosphereSettings" };
    static constexpr std::string_view Doc{ "Hillaire (2020) atmospheric medium and aerial perspective parameters" };

    static constexpr std::tuple Fields
    {
        Field<T, float>{ "RayleighScale", &T::RayleighScale, { .Range = FieldRange{ 0.0, 10.0 } } },
        Field<T, float>{ "MieScale", &T::MieScale, { .Range = FieldRange{ 0.0, 20.0 } } },
        Field<T, float>{ "OzoneScale", &T::OzoneScale, { .Range = FieldRange{ 0.0, 10.0 } } },
        Field<T, float>{ "MieAnisotropy", &T::MieAnisotropy, { .Range = FieldRange{ -0.95, 0.99 } } },
        Field<T, float>{ "GroundAlbedo", &T::GroundAlbedo, { .Range = FieldRange{ 0.0, 1.0 } } },
        Field<T, float>
        {
            "AerialPerspectiveMaxDistanceKm",
            &T::AerialPerspectiveMaxDistanceKm,
            { .Unit = "km", .Range = FieldRange{ 1.0, 200.0 } },
        },
        Field<T, float>{ "SolarIlluminance", &T::SolarIlluminance, { .Range = FieldRange{ 0.0, 200.0 } } },
        Field<T, float>{ "SunDiskMultiplier", &T::SunDiskMultiplier, { .Range = FieldRange{ 0.0, 500.0 } } },
    };
};

template<>
struct foundation::reflect::Describe<ocean::LightingSettings>
{
    using T = ocean::LightingSettings;

    static constexpr std::string_view Name{ "ocean.LightingSettings" };
    static constexpr std::string_view Doc{ "The sun, the sky and the water body terms" };

    static constexpr std::tuple Fields
    {
        Field<T, float>{ "SunElevation", &T::SunElevation, { .Unit = "rad", .Range = FieldRange{ -0.2, 1.5708 } } },
        Field<T, float>{ "SunAzimuth", &T::SunAzimuth, { .Unit = "rad" } },
        Field<T, bool>{ "UseBrunetonAtmosphere", &T::UseBrunetonAtmosphere },
        Field<T, float>{ "SkyIntensityScale", &T::SkyIntensityScale, { .Range = FieldRange{ 0.0, 16.0 } } },
        Field<T, float>{ "SssStrength", &T::SssStrength, { .Range = FieldRange{ 0.0, 4.0 } } },
        Field<T, float>{ "BodyReflectanceScale", &T::BodyReflectanceScale, { .Range = FieldRange{ 0.0, 8.0 } } },
        Field<T, float>{ "SsrIntensity", &T::SsrIntensity, { .Range = FieldRange{ 0.0, 4.0 } } },
        Field<T, float>{ "SunGlintStrength", &T::SunGlintStrength, { .Range = FieldRange{ 0.0, 2.0 } } },
    };
};

template<>
struct foundation::reflect::Describe<ocean::TemporalSettings>
{
    using T = ocean::TemporalSettings;

    static constexpr std::string_view Name{ "ocean.TemporalSettings" };
    static constexpr std::string_view Doc{ "TAA, its jitter, and the eye adaptation" };

    static constexpr std::tuple Fields
    {
        Field<T, bool>{ "UseTaa", &T::UseTaa },
        Field<T, float>{ "TaaBlendAlpha", &T::TaaBlendAlpha, { .Range = FieldRange{ 0.0, 1.0 } } },
        Field<T, float>{ "AutoExposureSpeed", &T::AutoExposureSpeed, { .Range = FieldRange{ 0.0, 16.0 } } },
        Field<T, bool>
        {
            "RepeatableFrames",
            &T::RepeatableFrames,
            { .Doc = "Turns the jitter and TAA off, so that two runs of a script write the same pixels" },
        },
    };
};

template<>
struct foundation::reflect::Describe<ocean::DebugSettings>
{
    using T = ocean::DebugSettings;

    static constexpr std::string_view Name{ "ocean.DebugSettings" };
    static constexpr std::string_view Doc{ "The debug views. 0 turns each one off" };

    static constexpr std::tuple Fields
    {
        Field<T, int32_t>{ "SurfaceDebugMode", &T::SurfaceDebugMode, { .Range = FieldRange{ 0.0, 15.0 } } },
        Field<T, int32_t>{ "AtmosphereDebugMode", &T::AtmosphereDebugMode, { .Range = FieldRange{ 0.0, 15.0 } } },
        Field<T, int32_t>{ "SsrDebugMode", &T::SsrDebugMode, { .Range = FieldRange{ 0.0, 15.0 } } },
        Field<T, bool>{ "Wireframe", &T::Wireframe },
        Field<T, bool>{ "FreezeLodAndCulling", &T::FreezeLodAndCulling },
    };
};

template<>
struct foundation::reflect::Describe<ocean::OceanSettings>
{
    using T = ocean::OceanSettings;

    static constexpr std::string_view Name{ "ocean.OceanSettings" };
    static constexpr std::string_view Doc{ "Every authored knob of the ocean" };

    static constexpr std::tuple Fields
    {
        Field<T, ocean::SeaSettings>{ "Sea", &T::Sea },
        Field<T, ocean::FoamSettingsLoom>{ "Foam", &T::Foam },
        Field<T, ocean::SurfaceSettings>{ "Surface", &T::Surface },
        Field<T, ocean::AtmosphereSettings>{ "Atmosphere", &T::Atmosphere },
        Field<T, ocean::LightingSettings>{ "Lighting", &T::Lighting },
        Field<T, ocean::TemporalSettings>{ "Temporal", &T::Temporal },
        Field<T, ocean::DebugSettings>{ "Debug", &T::Debug },
    };
};

static_assert(foundation::reflect::FirstDefaultOutsideRange<ocean::CdlodSettings>().empty());
static_assert(foundation::reflect::FirstDefaultOutsideRange<ocean::FoamSettingsLoom>().empty());
static_assert(foundation::reflect::FirstDefaultOutsideRange<ocean::SeaStateMaskSettings>().empty());
static_assert(foundation::reflect::FirstDefaultOutsideRange<ocean::SeaSettings>().empty());
static_assert(foundation::reflect::FirstDefaultOutsideRange<ocean::SurfaceSettings>().empty());
static_assert(foundation::reflect::FirstDefaultOutsideRange<ocean::AtmosphereSettings>().empty());
static_assert(foundation::reflect::FirstDefaultOutsideRange<ocean::LightingSettings>().empty());
static_assert(foundation::reflect::FirstDefaultOutsideRange<ocean::TemporalSettings>().empty());
static_assert(foundation::reflect::FirstDefaultOutsideRange<ocean::DebugSettings>().empty());
static_assert(foundation::reflect::FirstDefaultOutsideRange<ocean::OceanSettings>().empty());

#endif // !OCEAN_FFT_LOOM_OCEAN_SETTINGS_REFLECT_HPP
