#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_VOLCANO_SITES_HPP
#define DIAMOND_DOGS_PLANET_GEN_VOLCANO_SITES_HPP
#include "math/MathDouble.hpp"
#include <cstdint>
#include <string_view>
#include <vector>

// Where volcanoes erupt during the erosion run, when, and how much. README, "Basement Cracks and Volcanoes".
namespace planet::patch
{
    struct ContinuumFrameData;

    // The planet's volc_source channel
    enum class VolcanoSource : uint8_t
    {
        Invalid = 0,
        Arc = 1,
        HotSpot = 2,
        Rift = 3,
        Province = 4,
    };

    enum class EruptionKind : uint8_t
    {
        Invalid = 0,
        // a steep cone of andesite flows and rubble
        Stratovolcano,
        // a wide, gentle cone of basalt
        Shield,
        // a flood of hot ash; the ground over the emptied magma chamber sinks
        AshFlow,
        // thick flows of rhyolite, on the floor of a caldera
        Dome,
        // small basalt cones along a rift
        Fissure,
    };

    [[nodiscard]] std::string_view ToString(EruptionKind kind) noexcept;

    // One time of activity at one vent. Times count from the frame of the patch.
    struct Eruption
    {
        int32_t SiteId{ 0 };
        EruptionKind Kind{ EruptionKind::Invalid };
        VolcanoSource Source{ VolcanoSource::Invalid };
        math::Double3 Direction;
        double StartMy{ 0.0 };
        double EndMy{ 0.0 };
        double VolumeKm3{ 0.0 };
        // the ground sinks by this much inside this radius (ash flows only)
        double SinkM{ 0.0 };
        double SinkRadiusKm{ 0.0 };
    };

    // The same eruption in the plane of a patch: x east, y south, in metres from the centre of the patch.
    struct PatchEruption
    {
        Eruption Event;
        double XM{ 0.0 };
        double YM{ 0.0 };
    };

    // All eruptions of the planet for the next span_my, from the places that erupt now. The same for every patch of a planet.
    [[nodiscard]] std::vector<Eruption> PlanEruptions(const ContinuumFrameData& frame, double span_my);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_VOLCANO_SITES_HPP
