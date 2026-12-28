#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_FOLD_FIELDS_HPP
#define DIAMOND_DOGS_PLANET_GEN_FOLD_FIELDS_HPP
#include "TerraneStrata.hpp"
#include <array>
#include <cstdint>
#include <span>
#include <vector>

// Rock bands, old faults and folds of the cover that curve with the planet's own fold direction. README,
// "Fold-Aligned Fields and Growing Folds".
namespace planet::patch
{
    // The fold direction of a patch as a doubled angle, because an axis has no sign: strength x (cos 2a, sin 2a), a from east to south.
    struct FoldDirections
    {
        int32_t Width{ 0 };
        int32_t Height{ 0 };
        double DxM{ 1000.0 };
        std::array<double, 2> OriginM{ 0.0, 0.0 };
        std::vector<float> Cos2;
        std::vector<float> Sin2;
    };

    // The points of a path along the folds, evenly spaced, with the start in the middle.
    constexpr int32_t k_FoldPathSide{ 15 };
    using FoldPath = std::array<std::array<double, 2>, (2 * k_FoldPathSide) + 1>;

    // Follows the local direction both ways from start. Where the planet has no folds, the path follows the terrane's own axis.
    [[nodiscard]] FoldPath FollowFolds(const FoldDirections& directions, const std::array<double, 2>& terrane_axis, std::array<double, 2> start) noexcept;

    struct FoldFields
    {
        // noise with a spread of 1: the second rock of the basement is where this is under the terrane's threshold
        std::vector<float> Band;
        // metres to the nearest old fault
        std::vector<float> FaultM;
        // how far folds and faults lift the layers of the cover, in metres
        std::vector<float> LiftM;
        // how fast the folds rise and sink while the crust is squeezed, if all of the squeeze went into folds
        std::vector<float> GrowthMPerYr;
    };

    // Also sets the band threshold of every stack, from its share. terrane_id must hold only ids that stacks has (sorted by id).
    [[nodiscard]] FoldFields BuildFoldFields(const FoldDirections& directions,
                                             std::span<const float> fold_shortening,
                                             std::span<const float> squeeze_per_my,
                                             std::span<const float> terrane_id,
                                             std::span<TerraneStack> io_stacks);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_FOLD_FIELDS_HPP
