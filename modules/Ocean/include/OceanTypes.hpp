#pragma once
#ifndef OCEAN_FFT_LOOM_OCEAN_TYPES_HPP
#define OCEAN_FFT_LOOM_OCEAN_TYPES_HPP
#include "math/MathStorage.hpp"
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

    using FrustumPlanesArray = math::Float4[6];

    struct alignas(16) CdlodSettings
    {
        FrustumPlanesArray FrustumPlanes;
        math::Float3 CameraPosition;
        float WorldExtent{ 1048576.0f };
        math::Float2 RootCenter;
        float MaxWaveHeight{ 20.0f };
        float MorphStartRatio{ 0.65f };
        uint32_t MaxLevel{ 14u };
        uint32_t BaseGridCount{ 64u };
        float LodDistanceScale{ 1.4f };
        uint32_t MaxNodes{ 131072u };
        uint32_t MaxSelectedPatches{ 16384u };
        float PlanetRadius{ 6371000.0f };
        uint32_t Pad{ 0u };
    };

    /** @brief The CDLOD morph of a patch of size S runs from S * StartPerScale to S * (StartPerScale + 1 /
     *  InvRangePerScale). These are the MorphStartPerScale and InvMorphRangePerScale of FrameConstants. */
    struct MorphConstants
    {
        float StartPerScale{ 0.0f };
        float InvRangePerScale{ 0.0f };
    };

    /** @brief Returns the morph constants of the quadtree's selection: a patch of size S starts its morph at
     *  S * LodDistanceScale * (1 + MorphStartRatio) and ends it at 2 * S * LodDistanceScale. */
    [[nodiscard]] MorphConstants ComputeMorphConstants(const CdlodSettings& settings) noexcept;
}

#endif // !OCEAN_FFT_LOOM_OCEAN_TYPES_HPP