#pragma once
#ifndef OCEAN_FFT_LOOM_OCEAN_SETTINGS_HPP
#define OCEAN_FFT_LOOM_OCEAN_SETTINGS_HPP
#include "AtmosphereLoom.hpp"
#include "OceanTypes.hpp"
#include "SeaState.hpp"
#include <array>
#include <cstdint>

// The authored knobs of the ocean, one plain struct per subsystem. The UI, the scene commands, the snapshots and
// the agent tools all read and write these through their descriptors (OceanSettings.reflect.hpp). Nothing here is
// a GPU type: the frame data builders (OceanFrameData.hpp) turn them into the shader structs.
namespace ocean
{
    // OCEAN_CASCADE_COUNT in OceanRenderCommon.slang
    inline constexpr int32_t k_SurfaceCascadeCount{ 5 };

    // the large-scale variation of the wind sea's energy (gusts, calm patches). A noise pass writes it today; a
    // weather simulation can write the same texture later
    struct SeaStateMaskSettings
    {
        bool Enabled{ true };
        // the mask's tile, in meters; it repeats at this distance
        float WorldSize{ 8192.0f };
        // the first octave's wavelength, in meters. Keep it well above the 175 m cascade
        float FeatureSize{ 1200.0f };
        int32_t OctaveCount{ 3 };
        float Lacunarity{ 2.0f };
        float Gain{ 0.35f };
        uint32_t Seed{ 7u };
        // billow: rounded calm cells between lanes of wind. Off: fBm, softer and cloudier
        bool UseBillow{ true };
        // the energy scale at the core of a slick and at the core of a cat's-paw patch; 1 is the authored sea state. The
        // mask holds coverage only. The render shader applies these (SeaStateEnergyFromRG)
        float MinEnergy{ 0.05f };
        float MaxEnergy{ 1.45f };
        // how fast the patches travel with the wind, in m/s
        float DriftSpeed{ 3.0f };
        // the along-wind stretch factor (>= 1) of the slicks on a day of perfectly steady wind. WindSteadiness picks a
        // value between 1.5 and this
        float Anisotropy{ 8.0f };
        // 0: gusty wind of low mean speed, short and meandering windrows. 1: steady, united wind, long straight ones
        float WindSteadiness{ 0.5f };
    };

    struct SeaSettings
    {
        SeaState State{};
        // the spectrum fields the sea state does not own: the energy and spreading models and the noise seed
        SpectrumParameters SpectrumBase{};
        float Choppiness{ 1.0f };
        float TimeScale{ 1.0f };
        std::array<bool, k_SurfaceCascadeCount> CascadeEnabled{ true, true, true, true, true };
        std::array<float, k_SurfaceCascadeCount> FoamWeights{ 1.0f, 1.0f, 1.0f, 0.7f, 0.35f };
        bool RotateCascades{ false };
        float SeabedDepth{ 30.0f };
        SeaStateMaskSettings Mask{};
    };

    struct SurfaceSettings
    {
        CdlodSettings Cdlod{};
        bool UseCdlod{ true };
        // the distance, in patch lengths, where a cascade starts to fade out
        float LodScale{ 15.0f };
        float CdlodMinQuadSize{ 0.0f };
        float CdlodQuadSizePerMeter{ 0.0f };
        float CdlodMaxHorizDisplacement{ 0.0f };
        float LeadrSlopeVarianceScale{ 1.0f };
        // on by default: short waves steepen on long-wave crests and flatten in the troughs. It scales the two finest
        // cascades' slope variance in the shading and their amplitude in the vertex stage
        bool UseCrestModulation{ true };
        float CrestModulationStrength{ 2.2f };
        bool UseSpecularAa{ true };
        float SpecularAaStrength{ 1.0f };
        float FoamRoughnessScale{ 1.0f };
        float SeabedRoughnessScale{ 1.0f };
        float UnderwaterFoam{ 1.0f };
        float SunSpecular{ 1.0f };
        float FoamAlbedoGain{ 2.3f };
        float FoamNormalStrength{ 0.5f };
    };

    struct LightingSettings
    {
        // radians
        float SunElevation{ 0.5f };
        float SunAzimuth{ 2.2f };
        bool UseBrunetonAtmosphere{ true };
        float SkyIntensityScale{ 1.0f };
        float SssStrength{ 0.15f };
        float BodyReflectanceScale{ 4.0f };
        float SsrIntensity{ 1.0f };
        float SunGlintStrength{ 0.35f };
    };

    struct TemporalSettings
    {
        bool UseTaa{ true };
        float TaaBlendAlpha{ 0.1f };
        float AutoExposureSpeed{ 1.0f };
        // no jitter and no TAA, so that two runs of a script write the same pixels
        bool RepeatableFrames{ false };
    };

    // the modes are the SURF_DEBUG_*, atmosphere and SSR debug enums of the shaders. 0 is off for each
    struct DebugSettings
    {
        int32_t SurfaceDebugMode{ 0 };
        int32_t AtmosphereDebugMode{ 0 };
        int32_t SsrDebugMode{ 0 };
        bool Wireframe{ false };
        bool FreezeLodAndCulling{ false };
    };

    struct OceanSettings
    {
        SeaSettings Sea{};
        FoamSettingsLoom Foam{};
        SurfaceSettings Surface{};
        AtmosphereSettings Atmosphere{};
        LightingSettings Lighting{};
        TemporalSettings Temporal{};
        DebugSettings Debug{};
    };
}

#endif // !OCEAN_FFT_LOOM_OCEAN_SETTINGS_HPP
