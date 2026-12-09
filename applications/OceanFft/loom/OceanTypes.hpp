#pragma once
#ifndef OCEAN_FFT_LOOM_OCEAN_TYPES_HPP
#define OCEAN_FFT_LOOM_OCEAN_TYPES_HPP
#include "math/MathStorage.hpp"
#include <cstddef>
#include <cstdint>

namespace ocean
{

    struct FoamSettingsLoom
    {
        uint32_t Enabled{ 0u };
        int32_t Resolution{ 1024 };
        math::Float2 TexelSizes{ 0.25f, 2.0f };
        /** @brief Seconds for the foam to fall to 1/e of its value */
        float DecayTime{ 3.0f };
        /** @brief The stored foam's steady state over the whitecap coverage: production rate times decay time. At 1
         *  the foam is the coverage averaged over the last decay time, so the levels agree and nothing saturates */
        float PersistenceGain{ 2.0f };
        /** @brief How far old foam raises the breaking threshold, in Jacobian units */
        float ThresholdRaise{ 0.15f };
        /** @brief The residual foam: its amount, how soft its dissolve edge is, and the meters per tile of the foam texture */
        float ResidualAmount{ 1.0f };
        float ResidualSoftness{ 0.2f };
        float TextureTileSize{ 4.0f };
        /** @brief The drift speed as a fraction of the wind speed */
        float WindDrift{ 0.03f };
        /** @brief The steps of one replay, which covers three decay times */
        int32_t ReplaySteps{ 64 };
    };

    using OceanPatchVertex = math::Float2;

    struct CdlodPatch
    {
        math::Float2 WorldOriginXZ;
        float PatchScale{ 0.0f };
        uint32_t LodAndEdgeMask{ 0u };
    };

    static_assert(sizeof(CdlodPatch) == 16u);

    using FrustumPlanesArray = math::Float4[6];

    struct alignas(16) QuadtreeParams
    {
        FrustumPlanesArray FrustumPlanes;

        math::Float3 CameraPosition;
        float WorldExtent;

        math::Float2 RootCenter;
        float MaxWaveheight{ 20.0f };
        float MorphStartRatio{ 0.65f };

        uint32_t MaxLevel{ 13u };
        uint32_t BaseGridCount{ 64u };
        float LodDistanceScale{ 1.4f };
        uint32_t MaxNodes{ 131072u };

        uint32_t MaxSelectedPatches{ 16384u };
        float PlanetRadius{ 6371000.0f };
        float InvPlanetRadius{ 1.0f / 6371000.0f };
        uint32_t Pad{ 0u };
    };

    struct alignas(16) CdlodCameraState
    {
        FrustumPlanesArray FrustumPlanes;
        math::Float3 CameraPosition;
        uint32_t Pad{ 0 };
    };

    struct alignas(16) CdlodSettings
    {
        float WorldExtent{ 131072.0f };
        float MaxWaveHeight{ 20.0f };
        float MorphStartRatio{ 0.65f };
        uint32_t MaxLevel{ 13u };
        uint32_t BaseGridCount{ 64u };
        float LodDistanceScale{ 1.4f };
        uint32_t MaxSelectedPatches{ 16384u };
        uint32_t MaxNodes{ 131072u };
    };

    static_assert(sizeof(math::Float4x4) == 64u);

    /** @brief OceanViewParameters in OceanRenderCommon.slang (std140). The matrices are column-vector matrices that
     *  the shader declares row_major, so each one is copied row by row with no transpose. */
    struct alignas(16) OceanViewParameters
    {
        math::Float4x4 ViewProjection;
        math::Float4x4 InvViewProjection;
        math::Float4x4 PrevViewProjection;
        math::Float4 CameraPositionTime;
        math::Float2 ViewportDims;
        math::Float2 InvViewportDims;
        math::Float4 LengthScales[2];
        math::Float4 CascadeWeights[2];
        math::Float4 FoamWeights[2];
        math::Float4 SunDirectionSeabedDepth;
        math::Float4 LodParameters;
        math::Float4 WhitecapParameters;
        math::Float4 PersistentFoamParameters;
        math::Float4 FoamDrift;
        math::Float4 FoamResidualParameters;
        math::Float4 ShadingParameters;
        math::Float4 FoamTextureParameters;
        math::Float4 FoamTextureTint;
        FrustumPlanesArray FrustumPlanes;
    };

    static_assert(offsetof(OceanViewParameters, CameraPositionTime) == 192u);
    static_assert(offsetof(OceanViewParameters, LengthScales) == 224u);
    static_assert(offsetof(OceanViewParameters, FrustumPlanes) == 464u);
    static_assert(sizeof(OceanViewParameters) == 560u);

    /** @brief FrameConstants in OceanRenderCommon.slang (std140) */
    struct alignas(16) OceanFrameConstants
    {
        math::Float4 SkyShCoeffs[9];
        math::Float3 SunRadianceAp1;
        float FoamRoughnessScale{ 1.0f };
        math::Float3 WaterScatterColorAp1;
        float SssStrength{ 0.5f };
        math::Float3 SeabedTintAp1;
        float SeabedRoughnessScale{ 1.0f };
        uint32_t UseCdlod{ 1u };
        uint32_t UseSkyTexture{ 1u };
        float SkyIntensityScale{ 1.0f };
        float LeadrSlopeVarianceScale{ 1.0f };
        math::Float2 JitterOffsetNdc;
        math::Float2 PrevJitterOffsetNdc;
        uint32_t UseBrunetonAtmosphere{ 0u };
        uint32_t UseDeferredPath{ 1u };
        uint32_t UseSpecularAa{ 1u };
        uint32_t UseTaa{ 1u };
        float SpecularAaStrength{ 1.0f };
        float SsrIntensity{ 1.0f };
        float TaaBlendAlpha{ 0.1f };
        float AutoExposureSpeed{ 1.0f };
        math::Float3 WaterLeavingReflectanceAp1;
        float BodyReflectanceScale{ 1.0f };
        uint32_t UseCrestModulation{ 0u };
        float CrestModulationStrength{ 0.75f };
        math::Float2 CrestModulationPadding;
        float CdlodMinQuadSize{ 0.0f };
        float CdlodQuadSizePerMeter{ 0.0f };
        float CdlodMaxHorizDisplacement{ 0.0f };
        float PlanetRadius{ 6371000.0f };
        float MorphStartPerScale{ 0.0f };
        float InvMorphRangePerScale{ 0.0f };
        math::Float2 MorphPadding;
    };

    static_assert(offsetof(OceanFrameConstants, JitterOffsetNdc) == 208u);
    static_assert(offsetof(OceanFrameConstants, UseCrestModulation) == 272u);
    static_assert(offsetof(OceanFrameConstants, MorphStartPerScale) == 304u);
    static_assert(sizeof(OceanFrameConstants) == 320u);

    /** @brief Returns the per-scale CDLOD morph constants. A patch of size S starts its morph at S * LodDistanceScale *
     *  (1 + MorphStartRatio) and ends it at 2 * S * LodDistanceScale, as the quadtree selects. */
    void WriteMorphConstants(const CdlodSettings& settings, OceanFrameConstants& frame) noexcept;
}

#endif // !OCEAN_FFT_LOOM_OCEAN_TYPES_HPP