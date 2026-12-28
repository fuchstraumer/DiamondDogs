#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEO_STRATA_HPP
#define DIAMOND_DOGS_PLANET_GEO_STRATA_HPP
#include "math/BatchDouble.hpp"
#include "math/MathDouble.hpp"
#include <array>
#include <cstdint>
#include <span>

// The stratigraphy function s(p) (README.md, "Stratigraphy"): which rock layer is at a 3D point. The double reference
// for ddStrata.slang; the two must give the same result. No state: the same inputs give the same layer anywhere.
namespace geo
{
    constexpr uint32_t k_StrataMaxLayers = 8u;

    enum class RockFamily : uint32_t
    {
        MaficVolcanic = 0,
        FelsicVolcanic = 1,
        Granitic = 2,
        Sandstone = 3,
        ShaleSlate = 4,
        Limestone = 5,
        Metamorphic = 6,
        ImpactBreccia = 7,
        Regolith = 8,
        IceRich = 9,
    };

    struct StrataLayer
    {
        double Thickness_m;
        // the stream-power K multiplier of the rock: below 1 is harder than the reference rock
        double Erodibility;
        double TalusAngle_deg;
        RockFamily Family;
        // linear RGB, for previews
        std::array<float, 3> Color;
        // hillslope diffusivity multiplier relative to the reference rock
        double Diffusivity = 1.0;
        // repose angle of loose scree detached from this rock (degrees)
        double ScreeAngle_deg = 35.0;
        // thin beds inside the layer: their thickness (0 = none), and how far ln(erodibility) goes up and down in them
        double BedThickness_m = 0.0;
        double BedContrast = 0.0;
    };

    // The geometry of the folded datum, in a local frame that the caller chooses: u is the horizontal position (m),
    // z the elevation (m). Every length is in metres.
    struct StrataParams
    {
        // the fold axis: unit, horizontal. The folds repeat across it. LD1's fold_strike
        std::array<double, 2> FoldAxis;
        // the regional tilt of the whole stack: the datum rises by Dip . u
        std::array<double, 2> Dip;
        // the datum elevation at u = 0, before folds and faults
        double Datum_m;
        // lambda_min of the deformation gradient, (0, 1]. The limb dip is acos(Shortening); 1 gives no folds
        double Shortening;
        double Wavelength_m;
        // 0 gives sine folds, 1 chevron folds (straight limbs, sharp hinges)
        double Sharpness;
        double Phase_rad;
        // a noise warp of u, so that fold axes and faults meander; 0 turns it off
        double WarpAmplitude_m;
        double WarpWavelength_m;
        // the fold amplitude varies along the axis by up to this fraction (0 to 1): plunging folds
        double PlungeVariation;
        double PlungeWavelength_m;
        // vertical faults, parallel to each other: unit normal, spacing (0 turns them off), largest throw
        std::array<double, 2> FaultNormal;
        double FaultSpacing_m;
        double FaultThrow_m;
        uint32_t Seed;
        // erodibility at a fault plane is 1 + this times that of the rock beside it
        double FaultSoftness = 0.0;
    };

    // A second rock in the basement, where a noise of the caller is under Threshold.
    struct StrataBands
    {
        bool IsPresent = false;
        double Threshold = 0.0;
        StrataLayer Rock{};
    };

    // Layers 0 to LayerCount - 1 repeat downward from the datum (and upward above it). Below BasementDepth_m, when
    // HasBasement is set, every point is the Basement layer. LayerCount is 1 to k_StrataMaxLayers,
    // or one less with bands, whose rock takes the slot after the basement.
    struct StrataStack
    {
        std::array<StrataLayer, k_StrataMaxLayers> Layers;
        uint32_t LayerCount;
        bool HasBasement;
        double BasementDepth_m;
        StrataLayer Basement;
        StrataBands Bands{};
    };

    struct StrataSample
    {
        // the folded, tilted and faulted datum elevation at u
        double DatumElevation_m;
        // DatumElevation_m - z: the depth of the point below the datum (negative above it)
        double Depth_m;
        // 0 to LayerCount - 1, or LayerCount for the basement
        uint32_t Layer;
        // the distance in depth to the nearest layer contact (m)
        double ContactDistance_m;
        // the distance across the faults to the nearest fault plane (m); infinity with no faults
        double FaultDistance_m;
        // the unit normal of the bedding plane at the point, pointing up: x and y along u, z up. Exact (from the
        // derivatives of the warp, the folds, the plunge and the dip); faults move blocks and do not tilt them
        std::array<double, 3> BeddingNormal;
    };

    // The 32-bit integer hash that ddStrata uses (lowbias32, Chris Wellons).
    [[nodiscard]] uint32_t StrataHash(uint32_t value) noexcept;
    [[nodiscard]] math::Batch<int32_t, 4> StrataHash(math::Batch<int32_t, 4> value) noexcept;

    // Gradient noise in 2D, in [-1, 1], with the lattice at integer points. The same noise as ddStrata.
    [[nodiscard]] double StrataNoise(double x, double y, uint32_t seed) noexcept;

    // Four points at once, one per lane: the same bits as for one point while each x and y is in [-2^31, 2^31).
    [[nodiscard]] math::Batch<double, 4> StrataNoise(math::Batch<double, 4> x,
                                                     math::Batch<double, 4> y,
                                                     uint32_t seed) noexcept;

    // The weighted sum of StrataNoise along four paths, one path per lane: path[i] is { x of each path, y of each
    // path } at point i, and scale multiplies both. One weight per point. Each step is a MultiplyAdd, in path order.
    [[nodiscard]] math::Batch<double, 4> StrataNoisePath(std::span<const std::array<math::Batch<double, 4>, 2>> path,
                                                         std::span<const double> weights,
                                                         double scale,
                                                         uint32_t seed) noexcept;

    // The older forms of the two functions above. New code uses Batch.
    [[nodiscard]] math::DoubleVector StrataNoise4(math::DoubleVector x,
                                                  math::DoubleVector y,
                                                  uint32_t seed) noexcept;
    [[nodiscard]] math::DoubleVector StrataNoisePath4(std::span<const std::array<math::DoubleVector, 2>> path,
                                                      std::span<const double> weights,
                                                      double scale,
                                                      uint32_t seed) noexcept;

    // The noise and its derivatives by x and by y: { value, d/dx, d/dy }.
    [[nodiscard]] std::array<double, 3> StrataNoiseGradient(double x, double y, uint32_t seed) noexcept;

    // Moves a point by noise with wavelengths from finest_m (not included) up to coarsest_m, so that the straight edges of a
    // coarse cell map become natural lines. Levels that split the range between them add up to the whole.
    [[nodiscard]] std::array<double, 2> BendStrataEdge(std::array<double, 2> u, double coarsest_m, double finest_m) noexcept;

    // Four points at once: u is { x of each point, y of each point }. The same bits, while each coordinate divided
    // by the finest wavelength used is in [-2^31, 2^31).
    [[nodiscard]] std::array<math::Batch<double, 4>, 2> BendStrataEdge(const std::array<math::Batch<double, 4>, 2>& u,
                                                                       double coarsest_m,
                                                                       double finest_m) noexcept;

    // The older form. New code uses Batch.
    [[nodiscard]] std::array<math::DoubleVector, 2> BendStrataEdge4(
        const std::array<math::DoubleVector, 2>& u, double coarsest_m, double finest_m) noexcept;

    [[nodiscard]] StrataSample EvaluateStrata(const StrataParams& params, const StrataStack& stack, std::array<double, 2> u, double z) noexcept;

    [[nodiscard]] const StrataLayer& StrataLayerAt(const StrataStack& stack, uint32_t layer) noexcept;

    // The record that ddStrata reads (StrataModel in ddStrata.slang), as floats and uints, in its order.
    struct StrataGpuLayer
    {
        // thickness_m, erodibility, talus_deg, diffusivity
        std::array<float, 4> Rock;
        // linear RGB, scree_deg
        std::array<float, 4> Color;
        // family, 0, 0, 0
        std::array<uint32_t, 4> Info;
        // bed thickness_m, bed contrast, 0, 0
        std::array<float, 4> Beds;
    };

    struct StrataGpuModel
    {
        // fold axis xy, dip xy
        std::array<float, 4> AxisDip;
        // datum_m, shortening, wavelength_m, sharpness
        std::array<float, 4> Fold;
        // phase_rad, warp amplitude_m, warp wavelength_m, plunge variation
        std::array<float, 4> Warp;
        // fault normal xy, fault spacing_m, fault throw_m
        std::array<float, 4> Faults;
        // plunge wavelength_m, basement depth_m, 0, 0
        std::array<float, 4> Plunge;
        // band threshold, 0, 0, fault softness
        std::array<float, 4> Bands;
        // seed, layer count, has basement, has bands
        std::array<uint32_t, 4> Counts;
        // the repeating layers, then the basement at index LayerCount, then the rock of its bands
        std::array<StrataGpuLayer, k_StrataMaxLayers + 1u> Layers;
    };

    static_assert(sizeof(StrataGpuModel) == (7u * 16u) + ((k_StrataMaxLayers + 1u) * 64u));

    [[nodiscard]] StrataGpuModel PackStrataGpu(const StrataParams& params, const StrataStack& stack) noexcept;
}

#endif // !DIAMOND_DOGS_PLANET_GEO_STRATA_HPP
