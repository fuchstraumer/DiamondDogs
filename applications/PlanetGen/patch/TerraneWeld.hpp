#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_TERRANE_WELD_HPP
#define DIAMOND_DOGS_PLANET_GEN_TERRANE_WELD_HPP
#include <cstdint>
#include <span>

namespace planet::patch
{
    struct TerraneWeldStats
    {
        int32_t PiecesBefore{ 0 };
        int32_t PiecesAfter{ 0 };
        int32_t ChangedCells{ 0 };
    };

    // Gives every piece of continental crust with fewer than min_cells cells the terrane id of the neighbour piece that it
    // shares the longest border with. Islands keep their id. README, "Small terranes".
    [[nodiscard]] TerraneWeldStats WeldSmallTerranes(uint32_t healpix_order,
                                                     std::span<const float> thickness_km,
                                                     float continental_thick_km,
                                                     int32_t min_cells,
                                                     std::span<float> io_terrane_id);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_TERRANE_WELD_HPP
