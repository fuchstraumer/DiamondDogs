#pragma once
#ifndef DIAMOND_DOGS_OCEAN_SEA_STATE_HPP
#define DIAMOND_DOGS_OCEAN_SEA_STATE_HPP
#include "OceanSimulation.hpp"
#include "SeaStateData.hpp"
#include <array>
#include <cstdint>
#include <string_view>

// The editor's domain for the ocean, and the pipe of transforms that turns it into the physics domain
// (SpectrumParameters). An artist sets what they see: how windy it is, how open the water is, how high and long the
// swell is. The pipe works out the wind speeds, fetches and peaking factors the spectrum needs, and measures what came
// out (wave heights, periods, lengths), so the editor can show the result in units the artist can check.
//
//   SeaState -> ResolveWind -> ResolveSwell -> ResolveSpreading -> BuildSpectrum -> MeasureSpectrum
//
// Each stage is a small pure function on plain structs, so each one can be tested and replaced on its own.
namespace ocean
{
    /** @brief ResolveWind's output: the wind sea in the physics domain */
    struct WindSeaPhysics
    {
        float WindSpeed{ 0.0f };      // m/s, 10 m above the water
        float Fetch{ 0.0f };          // km
        float PeakingFactor{ 3.3f };  // JONSWAP gamma
        float FadeLength{ 0.0f };     // m
    };

    /** @brief ResolveSwell's output: the swell as a second JONSWAP, from a distant wind that would raise this period */
    struct SwellPhysics
    {
        float WindSpeed{ 0.0f };      // m/s
        float Fetch{ 0.0f };          // km
        float PeakingFactor{ 7.0f };
        float Spread{ 2.0f };
        float FadeLength{ 1.0f };     // m
        float TargetHeight{ 0.0f };   // m, significant height; BuildSpectrum scales the swell's energy to it
    };

    /** @brief ResolveSpreading's output */
    struct SpreadingPhysics
    {
        float Alignment{ 1.0f };
        float WindSeaNarrowness{ 0.2f };
    };

    /** @brief MeasureSpectrum's output: what the spectrum will look like, for the editor to show */
    struct SeaStateReadout
    {
        float SignificantHeight{ 0.0f };  // m, wind sea and swell together, with HeightScale
        float WindSeaHeight{ 0.0f };      // m
        float SwellHeight{ 0.0f };        // m
        float PeakPeriod{ 0.0f };         // s, of the wind sea
        float PeakWavelength{ 0.0f };     // m, of the wind sea (deep water)
        float SwellWavelength{ 0.0f };    // m (deep water)
        float WindSpeed{ 0.0f };          // m/s
        std::string_view BeaufortName;
    };

    [[nodiscard]] WindSeaPhysics ResolveWind(const SeaState& state) noexcept;
    [[nodiscard]] SwellPhysics ResolveSwell(const SeaState& state) noexcept;
    [[nodiscard]] SpreadingPhysics ResolveSpreading(const SeaState& state) noexcept;
    /** @brief Combines the stages into SpectrumParameters. Keeps the fields the sea state doesn't own (seed, spreading
     *  model) from base. Sets SwellScale so the swell's measured height is SwellPhysics::TargetHeight */
    [[nodiscard]] SpectrumParameters BuildSpectrum(const SpectrumParameters& base, const WindSeaPhysics& wind, const SwellPhysics& swell,
                                                   const SpreadingPhysics& spreading, float height_scale, float depth) noexcept;
    /** @brief Integrates the spectrum's frequency part on the CPU, the same way SpectrumInitCS evaluates it (the
     *  spreading integrates to 1). Cascade band limits are ignored, so it reads slightly high for very long waves */
    [[nodiscard]] SeaStateReadout MeasureSpectrum(const SpectrumParameters& spectrum) noexcept;

    /** @brief The wind sea's slope variance (both axes together) at wavenumbers above k_cutoff, rad/m: the ripples the
     *  cascades do not simulate, for the shading roughness. With HeightScale. 0 for JONSWAP, which models no short waves */
    [[nodiscard]] float UnresolvedSlopeVariance(const SpectrumParameters& spectrum, float k_cutoff) noexcept;

    /** @brief The whole pipe: the sea state to the spectrum, plus what it measures */
    struct SeaStateResult
    {
        SpectrumParameters Spectrum{};
        SeaStateReadout Readout{};
    };

    [[nodiscard]] SeaStateResult ApplySeaState(const SeaState& state, const SpectrumParameters& base) noexcept;

    /** @brief Named starting points for the editor */
    struct SeaStatePreset
    {
        std::string_view Name;
        SeaState State;
    };

    [[nodiscard]] const std::array<SeaStatePreset, 6>& SeaStatePresets() noexcept;
}

#endif //!DIAMOND_DOGS_OCEAN_SEA_STATE_HPP
