#pragma once
#ifndef DIAMOND_DOGS_OCEAN_SEA_STATE_DATA_HPP
#define DIAMOND_DOGS_OCEAN_SEA_STATE_DATA_HPP

// Pure data header for ocean::SeaState with zero RHI dependencies so tools and Verity can register
// and serialize sea-state assets without pulling in Vulkan or GPU headers.
namespace ocean
{
    // SeaState.reflect.hpp describes these fields. A new field goes there too.
    /** @brief The editor domain. Every value is in units an artist can judge by eye */
    struct SeaState
    {
        /** @brief Beaufort force, 0 (calm) to 12 (hurricane), continuous */
        float WindForce{ 5.0f };
        /** @brief 0: sheltered water, the wind has 5 km to work with. 1: open ocean, a fully developed sea */
        float Openness{ 0.6f };
        /** @brief Where the wind sea travels towards, in degrees */
        float WindDirection{ 0.0f };
        /** @brief 0: waves line up with the wind. 1: a confused sea, waves from many directions */
        float Spread{ 0.2f };
        /** @brief 0: a confused, broad-banded sea. 1: clean, regular wave groups (JONSWAP gamma 1 to 7, the measured range) */
        float Regularity{ 0.4f };
        /** @brief 0: the short ripples are smoothed away. 1: every ripple down to the finest cascade */
        float RippleDetail{ 0.9f };
        /** @brief Water depth in meters. Shallow water slows and steepens the long waves */
        float Depth{ 50.0f };

        /** @brief Significant height of the swell alone, in meters. 0 turns the swell off */
        float SwellHeight{ 1.0f };
        /** @brief Peak period of the swell, in seconds (8: short swell, 16: long ocean swell) */
        float SwellPeriod{ 11.0f };
        /** @brief Where the swell travels towards, in degrees */
        float SwellDirection{ 40.0f };
        /** @brief 0: a loose swell, mixed directions and periods. 1: long, parallel, regular crests */
        float SwellOrder{ 0.5f };

        /** @brief The artist's multiplier on every wave height. 1 is physical */
        float HeightScale{ 1.0f };
        /** @brief User-defined threshold for whitecap formation, in the range 0-1. Maps to [-0.2, 0.2] in shader */
        float WhitecapThreshold{ 0.5f };
        /** @brief Linear foam coverage multiplier. 0: none, 1: physical reference, 2+: heavy foam */
        float FoamAmount{ 1.0f };
        /** @brief Shape of the whitecap coverage, in the range 0-1. 0: Dupuy's Jacobian determinant (blobs). 1: the smaller
         *  eigenvalue of the Jacobian tensor (crests as sharp lines). 0.2 keeps the determinant's varied foam and
         *  pulls it onto the crest (the author's lookdev, 0.1 to 0.5 reads well) */
        float CrestSharpness{ 0.2f };
    };
}

#endif // !DIAMOND_DOGS_OCEAN_SEA_STATE_DATA_HPP
