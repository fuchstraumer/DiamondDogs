#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_VOLCANOES_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_VOLCANOES_HPP

#include "SphereTypes.hpp"
#include "math/MathStorage.hpp"
#include <cstdint>
#include <span>
#include <vector>

namespace continuum::sphere
{

inline constexpr int32_t k_ArcVolcano = -1;

// A volcano, or a small group of them, that rides with the crust. Checkpoints store it as it is.
struct Volcano
{
    math::Double3 Direction;
    // Where an arc volcano stands in the pattern of ArcPauses. It keeps that while it rides with the crust.
    math::Double3 Pattern;
    double BornMy;
    double LifeMy;
    double Size;     // lava against the mean volcano of its kind
    int32_t Hotspot; // index in the mantle sources, or k_ArcVolcano
    uint32_t Shape;  // random bits: the long axis, and the row of a hotspot volcano
};

struct VolcanoState
{
    std::vector<Volcano> Volcanoes;
    double LastMy; // time of the last update, negative before the first one
};

struct VolcanoLaw
{
    bool HasArcs;
    bool HasHotspots;
    double ArcDepositRate;
    double ArcBandWidthKm;
    double ArcPauses;
    double HotspotScale;
    double HotspotFrequency;
    double EruptionOceanShare;
    double EruptionLandScale;
    uint32_t Seed;
};

// The fields of the last step, one value or vector per cell, as the shaders have them
struct VolcanoFields
{
    std::span<const float> ThicknessKm;
    std::span<const float> ArcState;   // 4 floats: strength at the coast, distance to it, distance of the arc from it, 0
    std::span<const float> OceanState; // 2 floats: on land, y below 0 marks the forearc
    std::span<const float> VelKmPerMy; // 4 floats
};

struct VolcanoLava
{
    std::vector<float> PerCell;  // 4 floats: arc crust (km/My), hotspot crust (km/My), cone (its height over what rock can carry), hotspot index + 1
    double ArcKmPerMy;           // sums over all cells
    double HotspotKmPerMy;
};

[[nodiscard]] bool HasVolcanoes(const RunOptions& options) noexcept;
[[nodiscard]] VolcanoLaw MakeVolcanoLaw(const RunOptions& options) noexcept;

/** Moves the volcanoes with the crust, ends old ones, starts new ones, and shares the lava out to them. Arcs keep the lava
 * that the even band would have. README, "Volcanoes". */
void UpdateVolcanoes(const SphereMeshData& mesh,
                     std::span<const MantleSourceSpec> sources,
                     const VolcanoLaw& law,
                     const VolcanoFields& fields,
                     double time_my,
                     VolcanoState& io_state,
                     VolcanoLava& out_lava);

}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_VOLCANOES_HPP
