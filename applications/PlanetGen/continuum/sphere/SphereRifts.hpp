#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_RIFTS_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_RIFTS_HPP

#include "SphereTypes.hpp"
#include <cstdint>
#include <span>
#include <vector>

namespace continuum::sphere
{
    // Mantle heat under the continents, on a coarse HEALPix grid. The README ("Initial Continents, Trait
    // Field, and Mantle Drive") has the law.
    struct HeatRiftState
    {
        uint32_t CoarseOrder;
        std::vector<math::Double3> CoarseDirs;
        std::vector<double> Heat;
        double LastTimeMy;
        double LastRiftMy;
        std::vector<RiftEvent> Events;
        // The insulation weights of each pair of coarse cells (75 MB). The first UpdateHeatRifts fills both.
        // w(c, o) is at (c & ~3) * cells + o * 4 + (c & 3): four cells lie side by side for each o.
        std::vector<double> InsulationWeights;
        std::vector<double> WeightSums;
    };

    [[nodiscard]] HeatRiftState MakeHeatRiftState(double start_my);

    // Advances the heat field to time_my and places rift sources where it passes the threshold. Returns the number of
    // sources added to out_sources (0: none).
    [[nodiscard]] int32_t UpdateHeatRifts(const SphereMeshData& mesh,
                                          std::span<const float> thickness_km,
                                          std::span<const float> trait_mass,
                                          const HeatRiftSpec& spec,
                                          double time_my,
                                          HeatRiftState& state,
                                          std::vector<MantleSourceSpec>& out_sources);

    /** Mean stiffness (-1 to 1, sea floor -1.2) of the crust on a straight line of length_km from start. */
    [[nodiscard]] double StiffnessAhead(const SphereMeshData& mesh,
                                        std::span<const float> thickness_km,
                                        std::span<const float> trait_mass,
                                        const math::Double3& start,
                                        const math::Double3& heading,
                                        double length_km) noexcept;
    /** The way of a crack from start along the weakest crust ahead, a point each 100 km. It ends at the sea floor. */
    [[nodiscard]] std::vector<math::Double3> TraceWeakLine(const SphereMeshData& mesh,
                                                           std::span<const float> thickness_km,
                                                           std::span<const float> trait_mass,
                                                           const math::Double3& start,
                                                           const math::Double3& heading,
                                                           double length_km);
}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_RIFTS_HPP
