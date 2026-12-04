#pragma once
#include "math/MathStorage.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace planet
{
    inline constexpr uint32_t k_TileCellShift = 6u;
    inline constexpr uint32_t k_TileCells = 64u;
    inline constexpr uint32_t k_NoTile = 0xFFFFFFFFu;
    inline constexpr uint32_t k_TileAllocatorWords = 4u;
    inline constexpr uint32_t k_TileFreeBase = 4u;
    inline constexpr uint32_t k_TileSlotTop = 0u;
    inline constexpr uint32_t k_TileSlotOverflow = 1u;
    inline constexpr uint32_t k_TileSlotReturned = 2u;

    // Prep 2 measured a peak of 1.22 N cells in 8x8 tiles plus 0.20 N new in one step at order 8 (1.43 N + 0.20 N at
    // order 7). Below order 7 (< 196,608 points), 8x8 tiles are coarse enough that perimeter overlap exceeds 1.6 N
    // while the dense pool is <= 22 MiB, so low orders keep poolTiles = pageEntries (still running full alloc/release).
    inline constexpr uint32_t k_MinSparsePoolPoints = 196608u; // HEALPix order 7
    inline constexpr uint32_t k_Order8Points = 786432u;
    inline constexpr double k_PoolCellsPerPointOrder7 = 1.8;
    inline constexpr double k_PoolCellsPerPoint = 1.6;

    struct TilePoolSize
    {
        uint32_t PageEntries{ 0u };
        uint32_t PoolTiles{ 0u };
    };

    [[nodiscard]] inline TilePoolSize ComputeTilePoolSize(uint32_t point_count, uint32_t plate_count, bool sparse_pool) noexcept
    {
        const uint32_t tilesPerPlate = std::max(1u, point_count / k_TileCells);
        const uint32_t pageEntries = tilesPerPlate * plate_count;

        if (!sparse_pool || point_count < k_MinSparsePoolPoints)
        {
            return TilePoolSize{ .PageEntries = pageEntries, .PoolTiles = pageEntries };
        }

        const double cellsPerPoint = (point_count < k_Order8Points) ? k_PoolCellsPerPointOrder7 : k_PoolCellsPerPoint;
        const uint32_t sparseTiles = static_cast<uint32_t>(
            std::ceil(cellsPerPoint * static_cast<double>(point_count) / static_cast<double>(k_TileCells)));
        return TilePoolSize{ .PageEntries = pageEntries, .PoolTiles = std::min(pageEntries, std::max(1u, sparseTiles)) };
    }

    struct PackedCrustTiles
    {
        std::vector<std::byte> CrustFlags;
        std::vector<math::Float4> CrustState;
        std::vector<uint32_t> PageTable;
        uint32_t UsedTiles{ 0u };
        bool Overflow{ false };
    };

    [[nodiscard]] inline uint32_t ReadDenseFlag(std::span<const std::byte> flags, size_t cell_index, bool use_bytes) noexcept
    {
        if (use_bytes)
        {
            return static_cast<uint32_t>(flags[cell_index]);
        }

        uint32_t word = 0u;
        std::memcpy(&word, flags.data() + cell_index * sizeof(uint32_t), sizeof(uint32_t));
        return word;
    }

    /** Packs dense (plate * point_count + cell) initial crust into 8x8 pool tiles and builds the initial TilePageTable. */
    [[nodiscard]] inline PackedCrustTiles PackInitialCrustTiles(std::span<const std::byte> dense_flags,
                                                                std::span<const math::Float4> dense_state,
                                                                uint32_t point_count,
                                                                uint32_t plate_count,
                                                                bool use_bytes,
                                                                uint32_t pool_tiles)
    {
        const uint32_t tilesPerPlate = std::max(1u, point_count / k_TileCells);
        const uint32_t pageEntries = tilesPerPlate * plate_count;
        const size_t flagStride = use_bytes ? 1u : sizeof(uint32_t);
        const size_t poolCells = static_cast<size_t>(pool_tiles) * k_TileCells;

        PackedCrustTiles result;
        result.CrustFlags.assign(poolCells * flagStride, std::byte{ 0 });
        result.CrustState.assign(poolCells, math::Float4{ 0.0f, 0.0f, 0.0f, 0.0f });
        result.PageTable.assign(pageEntries, k_NoTile);

        for (uint32_t entry = 0u; entry < pageEntries; ++entry)
        {
            const uint32_t plate = entry / tilesPerPlate;
            const uint32_t tileInPlate = entry % tilesPerPlate;
            const size_t logicalBase = static_cast<size_t>(plate) * point_count + static_cast<size_t>(tileInPlate) * k_TileCells;

            bool anyAlive = false;
            for (uint32_t cellInTile = 0u; cellInTile < k_TileCells; ++cellInTile)
            {
                if ((ReadDenseFlag(dense_flags, logicalBase + cellInTile, use_bytes) & 1u) != 0u)
                {
                    anyAlive = true;
                    break;
                }
            }

            if (!anyAlive)
            {
                continue;
            }

            if (result.UsedTiles >= pool_tiles)
            {
                result.Overflow = true;
                return result;
            }

            const uint32_t poolTile = result.UsedTiles++;
            result.PageTable[entry] = poolTile;
            const size_t poolBase = static_cast<size_t>(poolTile) * k_TileCells;

            std::memcpy(result.CrustFlags.data() + poolBase * flagStride,
                        dense_flags.data() + logicalBase * flagStride,
                        k_TileCells * flagStride);
            std::memcpy(result.CrustState.data() + poolBase,
                        dense_state.data() + logicalBase,
                        k_TileCells * sizeof(math::Float4));
        }

        return result;
    }

    /** Unpacks tiled GPU CrustFlags/CrustState into dense logical (plate, cell) buffers with dead cells zeroed. */
    inline void UnpackCrustTilesToDense(std::span<const uint32_t> page_table,
                                        std::span<const std::byte> pool_flags,
                                        std::span<const std::byte> pool_state,
                                        uint32_t point_count,
                                        uint32_t plate_count,
                                        bool use_bytes,
                                        std::vector<std::byte>& out_dense_flags,
                                        std::vector<std::byte>& out_dense_state)
    {
        const uint32_t tilesPerPlate = std::max(1u, point_count / k_TileCells);
        const size_t totalCells = static_cast<size_t>(plate_count) * point_count;
        const size_t flagStride = use_bytes ? 1u : sizeof(uint32_t);
        constexpr size_t k_StateStride = sizeof(math::Float4);

        out_dense_flags.assign(totalCells * flagStride, std::byte{ 0 });
        out_dense_state.assign(totalCells * k_StateStride, std::byte{ 0 });

        for (size_t entry = 0u; entry < page_table.size(); ++entry)
        {
            const uint32_t poolTile = page_table[entry];
            if (poolTile == k_NoTile)
            {
                continue;
            }

            const uint32_t plate = static_cast<uint32_t>(entry / tilesPerPlate);
            const uint32_t tileInPlate = static_cast<uint32_t>(entry % tilesPerPlate);
            const size_t logicalBase = static_cast<size_t>(plate) * point_count + static_cast<size_t>(tileInPlate) * k_TileCells;
            const size_t poolBase = static_cast<size_t>(poolTile) * k_TileCells;

            for (uint32_t cellInTile = 0u; cellInTile < k_TileCells; ++cellInTile)
            {
                const uint32_t flag = ReadDenseFlag(pool_flags, poolBase + cellInTile, use_bytes);
                if ((flag & 1u) == 0u)
                {
                    continue;
                }

                std::memcpy(out_dense_flags.data() + (logicalBase + cellInTile) * flagStride,
                            pool_flags.data() + (poolBase + cellInTile) * flagStride,
                            flagStride);
                std::memcpy(out_dense_state.data() + (logicalBase + cellInTile) * k_StateStride,
                            pool_state.data() + (poolBase + cellInTile) * k_StateStride,
                            k_StateStride);
            }
        }
    }

    /** Zeroes dead cells in dense CrustFlags/CrustState so dense legacy snapshots match tiled readbacks bit-for-bit. */
    inline void ZeroDeadDenseCrust(std::span<std::byte> dense_flags,
                                   std::span<std::byte> dense_state,
                                   bool use_bytes) noexcept
    {
        const size_t flagStride = use_bytes ? 1u : sizeof(uint32_t);
        constexpr size_t k_StateStride = sizeof(math::Float4);
        const size_t cellCount = dense_flags.size() / flagStride;

        for (size_t cell = 0u; cell < cellCount; ++cell)
        {
            if ((ReadDenseFlag(dense_flags, cell, use_bytes) & 1u) == 0u)
            {
                std::memset(dense_flags.data() + cell * flagStride, 0, flagStride);
                std::memset(dense_state.data() + cell * k_StateStride, 0, k_StateStride);
            }
        }
    }

    /** Identity page table (entry -> entry) for dense legacy PlanetStep and PlanetGenCheck tests. */
    [[nodiscard]] inline std::vector<uint32_t> MakeIdentityTilePageTable(uint32_t point_count, uint32_t plate_count)
    {
        const uint32_t pageEntries = ComputeTilePoolSize(point_count, plate_count, false).PageEntries;
        std::vector<uint32_t> table(pageEntries);
        for (uint32_t entry = 0u; entry < pageEntries; ++entry)
        {
            table[entry] = entry;
        }
        return table;
    }
}
