#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_MARKER_SPLIT_HPP
#define DIAMOND_DOGS_PLANETGEN_MARKER_SPLIT_HPP

#include "CellSplit.hpp"
#include <cstdint>
#include <span>

namespace continuum::sphere
{

// MarkerRecord of Sphere/Bindings.slang. The history words move as they are.
struct MarkerRecordHost
{
    float Deformation[4];
    float OctPos[2];
    uint32_t LipHalf;
    uint32_t Meta;
    uint32_t TerraneVolc;
    uint32_t VolcHalfs;
    uint32_t CoverHalfs;
    uint32_t TectHalfs;
};

static_assert(sizeof(MarkerRecordHost) == 48u);

struct MarkerTiles
{
    std::span<const MarkerRecordHost> Pool;
    std::span<const uint32_t> PageTable;
    std::span<const uint32_t> TileCount;
    std::span<const int32_t> Allocator;
};

// Pool must be zero: a zero record is a dead marker
struct MarkerTilesOut
{
    std::span<MarkerRecordHost> Pool;
    std::span<uint32_t> PageTable;
    std::span<uint32_t> TileCount;
    std::span<int32_t> Allocator;
};

struct MarkerSplitStats
{
    int64_t Kept;
    int64_t Copied;
    int64_t Lost; // no room in the tile
};

/** Sorts every marker into the tiles of the next order, at its exact place. A child cell with too few markers
 * gets copies of the nearest markers of its parent, so that the marker pass does not take it for new crust.
 */
[[nodiscard]] MarkerSplitStats SplitMarkers(const SplitMeshes& meshes,
                                            std::span<const float> child_thickness,
                                            const MarkerTiles& markers,
                                            const MarkerTilesOut& out_markers);

}

#endif // !DIAMOND_DOGS_PLANETGEN_MARKER_SPLIT_HPP
