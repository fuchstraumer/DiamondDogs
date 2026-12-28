#include "TerraneWeld.hpp"
#include "containers/SmallVector.hpp"
#include "geo/Healpix.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <numeric>
#include <utility>
#include <vector>

namespace
{
    // geo::HealpixNeighbors8 starts with an edge neighbour, and edges and corners take turns
    constexpr std::array<int32_t, 8> k_BorderWeight{ 10, 3, 10, 3, 10, 3, 10, 3 };
    // each pass can make a small piece large enough to take others; real frames need 4
    constexpr int32_t k_MaxPasses = 32;

    struct BorderShare
    {
        int32_t Piece{ -1 };
        int32_t Weight{ 0 };
    };

    using NeighborTable = std::vector<std::array<int64_t, 8>>;

    // Pieces of equal id. A piece is named by its lowest cell; cells outside continental crust have the name -1.
    class PieceMap
    {
    public:
        PieceMap(const NeighborTable& neighbors, std::span<const uint8_t> crust);

        void Build(std::span<const float> terrane_id, int32_t min_cells);

        [[nodiscard]] std::span<const int32_t> Pieces() const noexcept
        {
            return pieceOfCell;
        }

        [[nodiscard]] int32_t Size(int32_t piece) const noexcept
        {
            return cellCount[static_cast<size_t>(piece)];
        }

        [[nodiscard]] int32_t PieceCount() const noexcept;

    private:
        [[nodiscard]] int32_t Root(int32_t cell) noexcept;
        void Join(int32_t a, int32_t b) noexcept;
        void Flatten() noexcept;

        const NeighborTable& neighbors;
        std::span<const uint8_t> crust;
        std::vector<int32_t> parent;
        std::vector<int32_t> pieceOfCell;
        std::vector<int32_t> cellCount;
    };

    [[nodiscard]] int32_t FindHost(const PieceMap& map,
                                   int32_t piece,
                                   std::span<const int32_t> cells,
                                   const NeighborTable& neighbors);
}

namespace planet::patch
{
    int32_t MinTerraneCells(double cell_area_km2) noexcept
    {
        constexpr double k_MinTerraneAreaKm2 = 1.0e4;
        return std::max(1, static_cast<int32_t>(std::ceil(k_MinTerraneAreaKm2 / cell_area_km2)));
    }

    TerraneWeldStats WeldSmallTerranes(uint32_t healpix_order,
                                       std::span<const float> thickness_km,
                                       float continental_thick_km,
                                       int32_t min_cells,
                                       std::span<float> io_terrane_id)
    {
        TerraneWeldStats stats{};
        const size_t cellCount = io_terrane_id.size();

        if (min_cells <= 1 || thickness_km.size() != cellCount || cellCount != geo::HealpixPixelCount(healpix_order))
        {
            return stats;
        }

        std::vector<uint8_t> crust(cellCount, 0u);
        NeighborTable neighbors(cellCount);

        for (size_t i = 0u; i < cellCount; ++i)
        {
            crust[i] = (thickness_km[i] > continental_thick_km && io_terrane_id[i] > 0.0f) ? 1u : 0u;

            if (crust[i] != 0u)
            {
                neighbors[i] = geo::HealpixNeighbors8(static_cast<uint64_t>(i), healpix_order);
            }
        }

        const std::vector<float> original(io_terrane_id.begin(), io_terrane_id.end());
        PieceMap map(neighbors, crust);
        map.Build(io_terrane_id, min_cells);
        stats.PiecesBefore = map.PieceCount();

        for (int32_t pass = 0; pass < k_MaxPasses; ++pass)
        {
            // (piece, cell), so that the cells of a small piece lie together
            std::vector<std::pair<int32_t, int32_t>> smallCells;
            const std::span<const int32_t> pieces = map.Pieces();

            for (size_t i = 0u; i < cellCount; ++i)
            {
                if (pieces[i] >= 0 && map.Size(pieces[i]) < min_cells)
                {
                    smallCells.emplace_back(pieces[i], static_cast<int32_t>(i));
                }
            }

            std::ranges::sort(smallCells);
            std::vector<std::pair<int32_t, float>> newIds;
            foundation::SmallVector<int32_t, 32> cells;

            for (size_t begin = 0u; begin < smallCells.size();)
            {
                const int32_t piece = smallCells[begin].first;
                cells.clear();

                for (; begin < smallCells.size() && smallCells[begin].first == piece; ++begin)
                {
                    cells.push_back(smallCells[begin].second);
                }

                const int32_t host = FindHost(map, piece, std::span<const int32_t>{ cells.data(), cells.size() }, neighbors);

                if (host >= 0)
                {
                    const float hostId = io_terrane_id[static_cast<size_t>(host)];

                    for (const int32_t cell : cells)
                    {
                        newIds.emplace_back(cell, hostId);
                    }
                }
            }

            if (newIds.empty())
            {
                break;
            }

            // all pieces chose from the same state, so the order of the pieces does not matter
            for (const auto& [cell, id] : newIds)
            {
                io_terrane_id[static_cast<size_t>(cell)] = id;
            }

            map.Build(io_terrane_id, min_cells);
        }

        stats.PiecesAfter = map.PieceCount();

        for (size_t i = 0u; i < cellCount; ++i)
        {
            stats.ChangedCells += (io_terrane_id[i] != original[i]) ? 1 : 0;
        }

        return stats;
    }
}

namespace
{
    PieceMap::PieceMap(const NeighborTable& neighbors_, std::span<const uint8_t> crust_) :
        neighbors(neighbors_),
        crust(crust_),
        parent(crust_.size()),
        pieceOfCell(crust_.size(), -1),
        cellCount(crust_.size(), 0)
    {
    }

    void PieceMap::Build(std::span<const float> terrane_id, int32_t min_cells)
    {
        const int32_t count = static_cast<int32_t>(crust.size());
        std::iota(parent.begin(), parent.end(), 0);

        const auto sameTerrane = [&](int32_t cell, int64_t other) -> bool
        {
            return other >= 0 && crust[static_cast<size_t>(other)] != 0u &&
                terrane_id[static_cast<size_t>(cell)] == terrane_id[static_cast<size_t>(other)];
        };

        for (int32_t cell = 0; cell < count; ++cell)
        {
            if (crust[static_cast<size_t>(cell)] == 0u)
            {
                continue;
            }

            for (const int64_t next : neighbors[static_cast<size_t>(cell)])
            {
                if (sameTerrane(cell, next))
                {
                    Join(cell, static_cast<int32_t>(next));
                }
            }
        }

        Flatten();

        // A gap of one cell does not split a strip. Only small pieces need the search: two large ones stay as they are.
        for (int32_t cell = 0; cell < count; ++cell)
        {
            const int32_t piece = pieceOfCell[static_cast<size_t>(cell)];

            if (piece < 0 || Size(piece) >= min_cells)
            {
                continue;
            }

            for (const int64_t gap : neighbors[static_cast<size_t>(cell)])
            {
                if (gap < 0 || crust[static_cast<size_t>(gap)] == 0u)
                {
                    continue;
                }

                for (const int64_t next : neighbors[static_cast<size_t>(gap)])
                {
                    if (sameTerrane(cell, next))
                    {
                        Join(cell, static_cast<int32_t>(next));
                    }
                }
            }
        }

        Flatten();
    }

    int32_t PieceMap::PieceCount() const noexcept
    {
        const auto hasCells = [](int32_t cells) -> bool
        {
            return cells > 0;
        };

        return static_cast<int32_t>(std::ranges::count_if(cellCount, hasCells));
    }

    int32_t PieceMap::Root(int32_t cell) noexcept
    {
        while (parent[static_cast<size_t>(cell)] != cell)
        {
            int32_t& up = parent[static_cast<size_t>(cell)];
            up = parent[static_cast<size_t>(up)];
            cell = up;
        }

        return cell;
    }

    void PieceMap::Join(int32_t a, int32_t b) noexcept
    {
        const int32_t rootA = Root(a);
        const int32_t rootB = Root(b);
        parent[static_cast<size_t>(std::max(rootA, rootB))] = std::min(rootA, rootB);
    }

    void PieceMap::Flatten() noexcept
    {
        std::ranges::fill(cellCount, 0);

        for (size_t i = 0u; i < crust.size(); ++i)
        {
            if (crust[i] != 0u)
            {
                const int32_t root = Root(static_cast<int32_t>(i));
                pieceOfCell[i] = root;
                ++cellCount[static_cast<size_t>(root)];
            }
        }
    }

    int32_t FindHost(const PieceMap& map,
                     int32_t piece,
                     std::span<const int32_t> cells,
                     const NeighborTable& neighbors)
    {
        const std::span<const int32_t> pieces = map.Pieces();
        foundation::SmallVector<BorderShare, 16> shares;

        for (const int32_t cell : cells)
        {
            const std::array<int64_t, 8>& around = neighbors[static_cast<size_t>(cell)];

            for (size_t k = 0u; k < around.size(); ++k)
            {
                const int32_t other = (around[k] >= 0) ? pieces[static_cast<size_t>(around[k])] : -1;

                if (other < 0 || other == piece)
                {
                    continue;
                }

                const auto share = std::ranges::find(shares, other, &BorderShare::Piece);

                if (share != shares.end())
                {
                    share->Weight += k_BorderWeight[k];
                }
                else
                {
                    shares.push_back(BorderShare{ .Piece = other, .Weight = k_BorderWeight[k] });
                }
            }
        }

        const int32_t ownSize = map.Size(piece);
        BorderShare best{};

        for (const BorderShare& share : shares)
        {
            const int32_t size = map.Size(share.Piece);
            // a piece never joins a smaller one, so two small neighbours cannot swap their ids for ever
            const bool canHost = size > ownSize || (size == ownSize && share.Piece < piece);

            if (!canHost)
            {
                continue;
            }

            const bool isBetter = best.Piece < 0 || share.Weight > best.Weight ||
                (share.Weight == best.Weight &&
                 (size > map.Size(best.Piece) || (size == map.Size(best.Piece) && share.Piece < best.Piece)));

            if (isBetter)
            {
                best = share;
            }
        }

        return best.Piece;
    }
}
