#include "SphereFlood.hpp"
#include "SphereConstants.hpp"
#include "SphereTypes.hpp"
#include "math/Batch.hpp"
#include "math/BatchDouble.hpp"
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

namespace continuum::sphere
{

namespace
{
    using DoubleBatch = math::Batch<double, 4>;

    constexpr uint32_t k_NotReached = std::numeric_limits<uint32_t>::max();
    constexpr size_t k_SortBits = 11u;
    constexpr size_t k_SortPasses = 3u;
    constexpr size_t k_SortBuckets = size_t{ 1 } << k_SortBits;

    // Sorts as the height does, then by cell
    [[nodiscard]] uint64_t HeightKey(float height_km, uint32_t cell) noexcept;
    void SortByHeight(std::vector<uint64_t>& io_keys, std::vector<uint64_t>& scratch);
    // Starts the flood in the ocean basins, and lists all other cells above the sea
    void SeedOceanBasins(std::span<const float> thickness,
                         std::span<const float> elev_km,
                         double sea_level_km,
                         LandFlood& io_flood);
}

void FloodLand(const SphereMeshData& mesh,
               std::span<const float> thickness,
               std::span<const float> elev_km,
               double sea_level_km,
               FlowWays ways,
               LandFlood& io_flood)
{
    const size_t nCells = thickness.size();
    const uint32_t slotBits = (ways == FlowWays::Sides) ? 0x55u : 0xffu;
    io_flood.Ways = ways;
    io_flood.LevelKm.assign(nCells, k_FloodNotReached);
    io_flood.Receiver.assign(nCells, k_NotReached);
    io_flood.HeightRank.resize(nCells);
    io_flood.DownstreamFirst.clear();
    io_flood.DownstreamFirst.reserve(nCells);
    io_flood.LandByHeight.clear();
    SeedOceanBasins(thickness, elev_km, sea_level_km, io_flood);
    SortByHeight(io_flood.LandByHeight, io_flood.SortScratch);

    // scalar, SIMD exception (b): from here each step depends on the one before it
    for (size_t rank = 0u; rank < io_flood.LandByHeight.size(); ++rank)
    {
        io_flood.HeightRank[static_cast<uint32_t>(io_flood.LandByHeight[rank])] = static_cast<uint32_t>(rank);
    }

    io_flood.Waiting.assign((io_flood.LandByHeight.size() / 64u) + 1u, 0u);
    size_t next = 0u;
    using RingBatch = math::Batch<int32_t, 8>;

    const RingBatch notReached = RingBatch::Replicate(static_cast<int32_t>(k_NotReached));
    // signed and unsigned forms of one type may alias
    const int32_t* const receivers = reinterpret_cast<const int32_t*>(io_flood.Receiver.data());

    // Cells under the water level need no order, so DownstreamFirst is their queue. Higher cells wait for their turn.
    const auto spread = [&](float level_km, double water_km)
    {
        while (next < io_flood.DownstreamFirst.size())
        {
            const uint32_t cell = io_flood.DownstreamFirst[next];
            ++next;

            const int32_t* const ring = &mesh.CellRing[size_t{ cell } * 8u];
            const RingBatch around = RingBatch::Gather(receivers, RingBatch::Load(ring));

            // most cells have no new neighbour, above all in the open sea
            for (uint32_t slots = around.CompareEqual(notReached).LaneBits() & slotBits; slots != 0u; slots &= slots - 1u)
            {
                const uint32_t nb = static_cast<uint32_t>(ring[std::countr_zero(slots)]);
                io_flood.Receiver[nb] = cell;

                if (static_cast<double>(elev_km[nb]) <= water_km)
                {
                    io_flood.LevelKm[nb] = level_km;
                    io_flood.DownstreamFirst.push_back(nb);
                }
                else
                {
                    const uint32_t rank = io_flood.HeightRank[nb];
                    io_flood.LevelKm[nb] = elev_km[nb];
                    io_flood.Waiting[rank / 64u] |= uint64_t{ 1 } << (rank % 64u);
                }
            }
        }
    };

    spread(k_FloodAtSea, sea_level_km);
    io_flood.FirstLand = io_flood.DownstreamFirst.size();

    // A cell that starts to wait is higher than the one that reached it, so the scan never has to go back.
    for (size_t word = 0u; word < io_flood.Waiting.size(); ++word)
    {
        while (io_flood.Waiting[word] != 0u)
        {
            const size_t rank = (word * 64u) + static_cast<size_t>(std::countr_zero(io_flood.Waiting[word]));
            io_flood.Waiting[word] &= io_flood.Waiting[word] - 1u;
            const uint32_t cell = static_cast<uint32_t>(io_flood.LandByHeight[rank]);
            io_flood.DownstreamFirst.push_back(cell);
            spread(elev_km[cell], static_cast<double>(elev_km[cell]));
        }
    }
}

namespace
{
    uint64_t HeightKey(float height_km, uint32_t cell) noexcept
    {
        constexpr uint32_t k_SignBit = 0x80000000u;
        const uint32_t bits = std::bit_cast<uint32_t>(height_km);
        const uint32_t ordered = ((bits & k_SignBit) != 0u) ? ~bits : (bits | k_SignBit);
        return (uint64_t{ ordered } << 32u) | cell;
    }

    // Radix sort. Scalar, SIMD exception (b): each key picks the place that it goes to.
    void SortByHeight(std::vector<uint64_t>& io_keys, std::vector<uint64_t>& scratch)
    {
        std::array<std::array<uint32_t, k_SortBuckets>, k_SortPasses> starts{};
        scratch.resize(io_keys.size());

        for (const uint64_t key : io_keys)
        {
            for (size_t pass = 0u; pass < k_SortPasses; ++pass)
            {
                ++starts[pass][(key >> (32u + (pass * k_SortBits))) % k_SortBuckets];
            }
        }

        for (size_t pass = 0u; pass < k_SortPasses; ++pass)
        {
            uint32_t start = 0u;

            for (uint32_t& bucket : starts[pass])
            {
                const uint32_t count = bucket;
                bucket = start;
                start += count;
            }

            for (const uint64_t key : io_keys)
            {
                uint32_t& place = starts[pass][(key >> (32u + (pass * k_SortBits))) % k_SortBuckets];
                scratch[place] = key;
                ++place;
            }

            io_keys.swap(scratch);
        }
    }

    void SeedOceanBasins(std::span<const float> thickness,
                         std::span<const float> elev_km,
                         double sea_level_km,
                         LandFlood& io_flood)
    {
        const DoubleBatch seaLevel = DoubleBatch::Replicate(sea_level_km);
        const DoubleBatch oceanCrust = DoubleBatch::Replicate(k_SeaBasinThickKm);

        // a HEALPix sphere has a multiple of 4 cells
        for (size_t i = 0u; i < thickness.size(); i += 4u)
        {
            const DoubleBatch elev = DoubleBatch::LoadFloat(&elev_km[i]);
            const DoubleBatch thick = DoubleBatch::LoadFloat(&thickness[i]);
            uint32_t seeds = (thick.CompareLessOrEqual(oceanCrust) & elev.CompareLess(seaLevel)).LaneBits();
            uint32_t land = elev.CompareGreater(seaLevel).LaneBits();

            for (; seeds != 0u; seeds &= seeds - 1u)
            {
                const uint32_t cell = static_cast<uint32_t>(i) + static_cast<uint32_t>(std::countr_zero(seeds));
                io_flood.Receiver[cell] = cell;
                io_flood.LevelKm[cell] = k_FloodAtSea;
                io_flood.DownstreamFirst.push_back(cell);
            }

            for (; land != 0u; land &= land - 1u)
            {
                const uint32_t cell = static_cast<uint32_t>(i) + static_cast<uint32_t>(std::countr_zero(land));
                io_flood.LandByHeight.push_back(HeightKey(elev_km[cell], cell));
            }
        }
    }
}

}
