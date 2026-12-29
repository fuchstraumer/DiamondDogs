#pragma once
#ifndef DIAMOND_DOGS_OCEAN_SIMULATION_HPP
#define DIAMOND_DOGS_OCEAN_SIMULATION_HPP
#include <array>
#include <cstdint>

namespace rhi
{
    class Device;
}

// The parameters of the ocean compute chain (assets/shaders/compute/Ocean). The Loom passes that run it are in
// OceanSimulationLoom.hpp.
namespace ocean
{
    /** @brief SpectrumParameters in OceanFftCommon.slang, std140 */
    struct SpectrumParameters
    {
        uint32_t NoiseSeed{ 1u };
        uint32_t DirectionalSpreadingMode{ 5u }; // 0 Mitsuyasu, 1 Hasselman, 2 Donelan-Banner, 3 Elfouhaily, 4 Hybrid, 5 Ewans
        float WindSpeed{ 10.0f };                // m/s
        float Fetch{ 100.0f };                   // km
        float Depth{ 50.0f };                    // m
        float SwellAmount{ 0.2f };
        float Alignment{ 1.0f };
        float LocalWindDirection{ 0.0f };        // radians
        float SwellDirection{ 0.0f };            // radians
        float FadeLength{ 0.01f };               // m
        float PeakingFactor{ 3.3f };
        /** @brief Multiplies every wave amplitude. 1 is the physical spectrum; GodotOceanWaves and Ocean-URP both run
         *  at about 2.8 (docs/ocean-reference-comparison.md, section 1) */
        float WaveHeightScale{ 1.0f };
        /** @brief The swell's energy relative to its physical spectrum. 0 turns the swell off. The swell's direction is
         *  SwellDirection, and it comes from distant wind: SwellWindSpeed over SwellFetch */
        float SwellScale{ 0.25f };
        float SwellWindSpeed{ 12.0f };           // m/s
        float SwellFetch{ 600.0f };              // km: about 11.6 s, 210 m waves at 12 m/s
        float SwellPeakingFactor{ 7.0f };        // a swell is narrow-banded
        float SwellSpread{ 2.0f };               // narrows the swell's spreading lobe, like SwellAmount for the wind sea
        float SwellFadeLength{ 1.0f };           // m: a swell has no short waves
        uint32_t EnergySpectrumModel{ 2u };      // 0 JONSWAP, 1 Elfouhaily, 2 Bringer
        uint32_t Pad0{0u};
    };

    /** @brief CascadeParameters in OceanFftCommon.slang, std140. Each per-cascade array is float4[2] in the shader, so
     *  it holds eight cascades: cascade c is element c, and the elements past k_CascadeCount stay 0 */
    struct CascadeParameters
    {
        std::array<float, 8> LengthScales{};
        std::array<float, 8> CutoffsHigh{};
        std::array<float, 8> CutoffsLow{};
        std::array<uint32_t, 2> Dimensions{};
        std::array<float, 2> Pad0{};
    };
    static_assert(sizeof(CascadeParameters) == 112u);
    // 19 fields of 4 bytes, and Pad0 to the 16-byte std140 block size (OceanGraph bit_casts it to the cooked type)
    static_assert(sizeof(SpectrumParameters) == 80u);

    constexpr uint32_t k_CascadeCount = 5u;
    static_assert(k_CascadeCount <= 8u);

    struct OceanSimulationSettings
    {
        /** @brief One of the IFFT_SIZE axis values: 128, 256, 512 */
        uint32_t Size{ 512u };
        /** @brief 0 selects the variant without wave ops. Otherwise the IFFT_WAVE_SIZE of the wave-op variant, and
         *  the subgroup size the IFFT shaders are created with (full subgroups required). See PickWaveSize. */
        uint32_t WaveSize{ 0u };
        /** @brief The patch size of each cascade, in meters, largest first */
        std::array<float, k_CascadeCount> LengthScales{ 900.0f, 675.0f, 175.271218f, 28.4843925f, 4.67714396f };
        SpectrumParameters Spectrum{};
        float Choppiness{ 1.0f };
    };

    /** @brief Returns the device's subgroup size when the wave-op variants can run with it (an IFFT_WAVE_SIZE axis
     *  value, subgroupSizeControl, computeFullSubgroups, shaderSubgroupExtendedTypes, required-size control for compute,
     *  and subgroup shuffles), and 0 otherwise. 32 on NVIDIA. */
    [[nodiscard]] uint32_t PickWaveSize(const rhi::Device& device) noexcept;

    /** @brief Returns the generated log-band cascade parameters for `size` from OceanFftCascades.hpp. */
    [[nodiscard]] CascadeParameters MakeCascadeParameters(uint32_t size) noexcept;
}

#endif //!DIAMOND_DOGS_OCEAN_SIMULATION_HPP
