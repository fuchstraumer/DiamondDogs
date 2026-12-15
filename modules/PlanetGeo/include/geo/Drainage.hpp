#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEO_DRAINAGE_HPP
#define DIAMOND_DOGS_PLANET_GEO_DRAINAGE_HPP
#include <cstdint>
#include <span>
#include <vector>

// Global drainage classification on the HEALPix cells of one height field (README.md, "Drainage"). It changes no height.
namespace geo
{
    // One closed depression on land: the cells whose filled level is above their elevation, joined by neighbours
    struct SinkBasin
    {
        // the level the depression fills to before it spills (m above sea level)
        float SpillElevation_m;
        // the first cell on the flow path out of the depression that is not in it
        uint64_t SpillCell;
        uint64_t CellCount;
        float MaxDepth_m;
    };

    struct DrainageField
    {
        uint32_t Order;
        double CellArea_km2;
        // the cell that each land cell drains to; -1 for ocean cells, and for the one terminal cell of a planet with
        // no ocean
        std::vector<int64_t> Receiver;
        // land: the area that drains through the cell, its own included (km^2); ocean: 0
        std::vector<float> Area_km2;
        // the filled level minus the elevation (m): above 0 inside a closed depression
        std::vector<float> PondDepth_m;
        // the last land cell on the cell's flow path (where the water reaches the ocean); -1 for ocean cells
        std::vector<int64_t> Outlet;
        // land: the length of the flow path from the cell to its outlet, along the receivers (km); 0 at the outlet
        // and for ocean cells
        std::vector<float> DistanceToOutlet_km;
        // land: the mean flow-path length from each cell upstream of this one (the cell itself included, at 0) to this
        // one (km). Every upstream cell has the same weight. It is the mean transport distance of the material that
        // passes through the cell; ocean: 0
        std::vector<float> MeanTransport_km;
        // index into Sinks; -1 outside every depression
        std::vector<int32_t> Sink;
        std::vector<SinkBasin> Sinks;
    };

    // Ocean cells are the cells below sea level. Every land cell gets a flow path to the ocean: steepest descent on
    // the filled surface, and across flats and depressions the priority-flood order (Barnes, Lehman and Mulla 2014).
    // elevation_m: one value per nested HEALPix cell at healpix_order, in metres above sea level
    [[nodiscard]] DrainageField ClassifyDrainage(uint32_t healpix_order, std::span<const float> elevation_m, double planet_radius_m);
}

#endif // !DIAMOND_DOGS_PLANET_GEO_DRAINAGE_HPP
