#pragma once
#ifndef OCEAN_FFT_LOOM_OCEAN_SETTINGS_HPP
#define OCEAN_FFT_LOOM_OCEAN_SETTINGS_HPP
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
        float CrestModulationStrength{ 1.5f };
        bool UseSpecularAa{ true };
        float SpecularAaStrength{ 1.0f };
        float FoamRoughnessScale{ 1.0f };
        float SeabedRoughnessScale{ 1.0f };
        float UnderwaterFoam{ 1.0f };
        float SunSpecular{ 1.0f };
        float FoamAlbedoGain{ 2.3f };
        float FoamNormalStrength{ 0.5f };
    };

    struct AtmosphereSettings
    {
        float RayleighScale{ 1.0f };
        float MieScale{ 1.0f };
        float OzoneScale{ 1.0f };
        float MieAnisotropy{ 0.8f };
        float GroundAlbedo{ 0.3f };
        float AerialPerspectiveMaxDistanceKm{ 32.0f };
        float SolarIlluminance{ 12.0f };
        float SunDiskMultiplier{ 20.0f };
    };

    struct LightingSettings
    {
        // radians
        float SunElevation{ 0.5f };
        float SunAzimuth{ 2.2f };
        bool UseBrunetonAtmosphere{ true };
        float SkyIntensityScale{ 1.0f };
        float SssStrength{ 0.5f };
        float BodyReflectanceScale{ 1.0f };
        float SsrIntensity{ 1.0f };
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
