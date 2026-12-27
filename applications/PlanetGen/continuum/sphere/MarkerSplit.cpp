#include "MarkerSplit.hpp"
#include "CellSplit.hpp"
#include "SphereConstants.hpp"
#include "SphereTypes.hpp"
#include "geo/Healpix.hpp"
#include "math/MathDouble.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace continuum::sphere
{

namespace
{
    using math::Double3;

    // Markers/Common.slang has the same numbers
    constexpr uint32_t k_NoTile = 0xFFFFFFFFu;
    constexpr uint32_t k_AliveBit = 0x10u;
    constexpr float k_AliveThickKm = 0.25f;
    constexpr size_t k_FewestPerCell = 3u;
    constexpr size_t k_FreeTopSlot = 0u;

    struct TangentFrame
    {
        Double3 First;
        Double3 Second;
    };

    // The markers of all fine cells, one cell after the other. Those of a parent lie side by side.
    struct MarkersByCell
    {
        std::vector<uint32_t> Start; // per fine cell, and the end
        std::vector<uint32_t> Slots; // places in the pool
    };

    [[nodiscard]] uint32_t HashUint(uint32_t value) noexcept;
    [[nodiscard]] Double3 OctDecode(const float (&oct_pos)[2]) noexcept;
    void OctEncode(const Double3& dir, float (&out_oct_pos)[2]) noexcept;
    [[nodiscard]] TangentFrame CubeTangentFrame(const Double3& dir) noexcept;
    [[nodiscard]] Double3 JitteredPlace(const SphereMeshData& mesh, uint32_t cell, uint32_t seed) noexcept;
    [[nodiscard]] MarkersByCell SortByCell(const SphereMeshData& fine, const MarkerTiles& markers);
    [[nodiscard]] std::span<const uint32_t> MarkersOfParent(const MarkersByCell& sorted,
                                                            size_t parent) noexcept;
    // The markers of the parent, or of a neighbour when the parent has none
    [[nodiscard]] std::span<const uint32_t> MarkersToCopy(const SphereMeshData& coarse,
                                                          const MarkersByCell& sorted,
                                                          size_t parent) noexcept;
    void SortByDistance(std::span<const MarkerRecordHost> pool,
                        const Double3& place,
                        std::span<uint32_t> slots);
    // Moves a copy, and turns its deformation into the axes of the new place
    [[nodiscard]] MarkerRecordHost CopyAt(const MarkerRecordHost& marker, const Double3& place) noexcept;
}

MarkerSplitStats SplitMarkers(const SplitMeshes& meshes,
                              std::span<const float> child_thickness,
                              const MarkerTiles& markers,
                              const MarkerTilesOut& out_markers)
{
    const MarkersByCell sorted = SortByCell(meshes.Fine, markers);
    const size_t poolTiles = out_markers.PageTable.size();
    MarkerSplitStats stats{ .Kept = 0, .Copied = 0, .Lost = 0 };
    uint32_t usedTiles = 0u;
    std::vector<uint32_t> nearest;

    for (size_t tile = 0u; tile < poolTiles; ++tile)
    {
        const std::span<MarkerRecordHost> slots =
            out_markers.Pool.subspan(size_t{ usedTiles } * k_MarkerTileCapacity, k_MarkerTileCapacity);
        size_t used = 0u;

        for (size_t cell = tile << k_MarkerTileShift; cell < (tile + 1u) << k_MarkerTileShift; ++cell)
        {
            const std::span<const uint32_t> own =
                std::span{ sorted.Slots }.subspan(sorted.Start[cell],
                                                  sorted.Start[cell + 1u] - sorted.Start[cell]);
            const size_t fits = std::min(own.size(), slots.size() - used);

            for (const uint32_t slot : own.first(fits))
            {
                slots[used] = markers.Pool[slot];
                ++used;
            }

            stats.Kept += static_cast<int64_t>(fits);
            stats.Lost += static_cast<int64_t>(own.size() - fits);

            if (own.size() >= k_FewestPerCell || child_thickness[cell] <= k_AliveThickKm)
            {
                continue;
            }

            const std::span<const uint32_t> toCopy = MarkersToCopy(meshes.Coarse, sorted, cell >> 2u);
            nearest.assign(toCopy.begin(), toCopy.end());
            std::erase_if(nearest, [&own](uint32_t slot) { return std::ranges::contains(own, slot); });

            if (nearest.empty())
            {
                nearest.assign(own.begin(), own.end());
            }

            SortByDistance(markers.Pool, meshes.Fine.CellDirs[cell], nearest);

            for (size_t k = own.size(); k < k_FewestPerCell && !nearest.empty() && used < slots.size(); ++k)
            {
                const uint32_t slot = nearest[(k - own.size()) % nearest.size()];
                const Double3 place =
                    JitteredPlace(meshes.Fine, static_cast<uint32_t>(cell), static_cast<uint32_t>(k));
                slots[used] = CopyAt(markers.Pool[slot], place);
                ++used;
                ++stats.Copied;
            }
        }

        out_markers.PageTable[tile] = (used > 0u) ? usedTiles : k_NoTile;
        out_markers.TileCount[tile] = static_cast<uint32_t>(used);
        usedTiles += (used > 0u) ? 1u : 0u;
    }

    // The stack of free tiles, as MarkerInitPoolCS writes it and the tiles above take from its top
    const size_t freeTiles = poolTiles - usedTiles;
    std::ranges::copy(markers.Allocator.first(k_MarkerAllocHeaderInts), out_markers.Allocator.begin());
    out_markers.Allocator[k_FreeTopSlot] = static_cast<int32_t>(freeTiles);

    for (size_t i = 0u; i < poolTiles; ++i)
    {
        out_markers.Allocator[k_MarkerAllocHeaderInts + i] = static_cast<int32_t>(poolTiles - 1u - i);
    }

    return stats;
}

namespace
{
    uint32_t HashUint(uint32_t value) noexcept
    {
        value ^= value >> 16u;
        value *= 0x7FEB352Du;
        value ^= value >> 15u;
        value *= 0x846CA68Bu;
        value ^= value >> 16u;
        return value;
    }

    Double3 OctDecode(const float (&oct_pos)[2]) noexcept
    {
        const double octX = static_cast<double>(oct_pos[0]);
        const double octY = static_cast<double>(oct_pos[1]);
        const double height = 1.0 - std::abs(octX) - std::abs(octY);
        Double3 dir{ octX, octY, height };

        if (height < 0.0)
        {
            dir.x = std::copysign(1.0 - std::abs(octY), octX);
            dir.y = std::copysign(1.0 - std::abs(octX), octY);
        }

        return dir * (1.0 / dir.Length());
    }

    void OctEncode(const Double3& dir, float (&out_oct_pos)[2]) noexcept
    {
        const double scale = 1.0 / (std::abs(dir.x) + std::abs(dir.y) + std::abs(dir.z));
        double octX = dir.x * scale;
        double octY = dir.y * scale;

        if (dir.z < 0.0)
        {
            const double foldedX = std::copysign(1.0 - std::abs(octY), octX);
            const double foldedY = std::copysign(1.0 - std::abs(octX), octY);
            octX = foldedX;
            octY = foldedY;
        }

        out_oct_pos[0] = static_cast<float>(octX);
        out_oct_pos[1] = static_cast<float>(octY);
    }

    // CubeTangentBasis of Markers/Common.slang: a marker keeps its deformation in these axes
    TangentFrame CubeTangentFrame(const Double3& dir) noexcept
    {
        const bool alongY = std::abs(dir.y) >= std::abs(dir.x) && std::abs(dir.y) >= std::abs(dir.z);
        const Double3 up = alongY ? Double3{ 0.0, 0.0, 1.0 } : Double3{ 0.0, 1.0, 0.0 };
        const Double3 across = up.Cross(dir);
        const Double3 first = across * (1.0 / across.Length());
        return TangentFrame{ .First = first, .Second = dir.Cross(first) };
    }

    Double3 JitteredPlace(const SphereMeshData& mesh, uint32_t cell, uint32_t seed) noexcept
    {
        // JitterCellPosition spreads the markers over this part of a cell
        constexpr double k_Spread = 0.55;
        constexpr double k_ToUnit = 1.0 / 65535.0;
        const uint32_t hashA = HashUint((cell * 747796405u) + (seed * 2891336453u) + 1u);
        const uint32_t hashB = HashUint(hashA ^ 0x9E3779B9u);
        const double alongA = ((static_cast<double>(hashA & 0xFFFFu) * k_ToUnit) - 0.5) * k_Spread;
        const double alongB = ((static_cast<double>(hashB & 0xFFFFu) * k_ToUnit) - 0.5) * k_Spread;
        // On the face of the cell, so that the place is in the cell also where cells are skewed
        const geo::HealpixFacePixel pixel = geo::HealpixToFacePixel(cell, mesh.Order);
        const double cellWidth = 1.0 / static_cast<double>(uint32_t{ 1u } << mesh.Order);
        return geo::HealpixFaceToDirection(geo::HealpixFacePoint
        {
            .Face = pixel.Face,
            .X = (static_cast<double>(pixel.X) + 0.5 + alongA) * cellWidth,
            .Y = (static_cast<double>(pixel.Y) + 0.5 + alongB) * cellWidth,
        });
    }

    MarkersByCell SortByCell(const SphereMeshData& fine, const MarkerTiles& markers)
    {
        std::vector<uint32_t> slots;
        std::vector<uint32_t> cells;
        MarkersByCell sorted{};
        sorted.Start.assign(fine.CellDirs.size() + 1u, 0u);

        for (size_t tile = 0u; tile < markers.PageTable.size(); ++tile)
        {
            const uint32_t poolTile = markers.PageTable[tile];

            if (poolTile == k_NoTile)
            {
                continue;
            }

            const uint32_t firstSlot = poolTile * static_cast<uint32_t>(k_MarkerTileCapacity);

            for (uint32_t slot = firstSlot; slot < firstSlot + markers.TileCount[tile]; ++slot)
            {
                const MarkerRecordHost& marker = markers.Pool[slot];

                if ((marker.Meta & k_AliveBit) == 0u)
                {
                    continue;
                }

                const uint64_t cell = geo::HealpixNestedIndex(OctDecode(marker.OctPos), fine.Order);
                slots.push_back(slot);
                cells.push_back(static_cast<uint32_t>(cell));
                ++sorted.Start[cell + 1u];
            }
        }

        for (size_t cell = 1u; cell < sorted.Start.size(); ++cell)
        {
            sorted.Start[cell] += sorted.Start[cell - 1u];
        }

        std::vector<uint32_t> next = sorted.Start;
        sorted.Slots.resize(slots.size());

        for (size_t i = 0u; i < slots.size(); ++i)
        {
            sorted.Slots[next[cells[i]]] = slots[i];
            ++next[cells[i]];
        }

        return sorted;
    }

    std::span<const uint32_t> MarkersOfParent(const MarkersByCell& sorted, size_t parent) noexcept
    {
        const uint32_t first = sorted.Start[parent * 4u];
        const uint32_t end = sorted.Start[(parent * 4u) + 4u];
        return std::span{ sorted.Slots }.subspan(first, end - first);
    }

    std::span<const uint32_t> MarkersToCopy(const SphereMeshData& coarse,
                                            const MarkersByCell& sorted,
                                            size_t parent) noexcept
    {
        std::span<const uint32_t> found = MarkersOfParent(sorted, parent);

        for (size_t k = 0u; k < 4u && found.empty(); ++k)
        {
            found = MarkersOfParent(sorted, coarse.CellNbrs[(parent * 4u) + k]);
        }

        return found;
    }

    void SortByDistance(std::span<const MarkerRecordHost> pool,
                        const Double3& place,
                        std::span<uint32_t> slots)
    {
        const auto distance = [&pool, &place](uint32_t slot)
        {
            const Double3 apart = OctDecode(pool[slot].OctPos) - place;
            return std::pair{ apart.Dot(apart), slot };
        };
        std::ranges::sort(slots, {}, distance);
    }

    MarkerRecordHost CopyAt(const MarkerRecordHost& marker, const Double3& place) noexcept
    {
        const Double3 oldPlace = OctDecode(marker.OctPos);
        const TangentFrame oldFrame = CubeTangentFrame(oldPlace);
        const TangentFrame newFrame = CubeTangentFrame(place);
        MarkerRecordHost copy = marker;
        OctEncode(place, copy.OctPos);

        // each column of the deformation is a direction on the ground
        for (size_t column = 0u; column < 2u; ++column)
        {
            const Double3 old = oldFrame.First * static_cast<double>(marker.Deformation[column])
                + oldFrame.Second * static_cast<double>(marker.Deformation[column + 2u]);
            const Double3 moved = old - ((oldPlace + place) * (old.Dot(place) / (1.0 + oldPlace.Dot(place))));
            copy.Deformation[column] = static_cast<float>(moved.Dot(newFrame.First));
            copy.Deformation[column + 2u] = static_cast<float>(moved.Dot(newFrame.Second));
        }

        return copy;
    }
}

}
