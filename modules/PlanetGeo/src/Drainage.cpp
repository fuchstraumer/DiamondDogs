#include "geo/Drainage.hpp"
#include "geo/Healpix.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <queue>

namespace geo
{
    namespace
    {
        constexpr double k_MetresPerKm = 1000.0;
        // HealpixNeighbors8 order: W, NW, N, NE, E, SE, S, SW; the odd slots are diagonal, about sqrt(2) further
        constexpr std::array<double, 8> k_NeighbourDistance{ 1.0, std::numbers::sqrt2, 1.0, std::numbers::sqrt2,
                                                             1.0, std::numbers::sqrt2, 1.0, std::numbers::sqrt2 };

        struct FloodEntry
        {
            float Level;
            // the push order: equal levels pop first in, first out, so flow crosses a flat toward its outlet
            uint64_t Sequence;
            uint64_t Cell;
        };

        struct LaterFirst
        {
            [[nodiscard]] bool operator()(const FloodEntry& a, const FloodEntry& b) const noexcept
            {
                if (a.Level != b.Level)
                {
                    return a.Level > b.Level;
                }

                return a.Sequence > b.Sequence;
            }
        };

        using FloodQueue = std::priority_queue<FloodEntry, std::vector<FloodEntry>, LaterFirst>;
    }

    DrainageField ClassifyDrainage(uint32_t healpix_order, std::span<const float> elevation_m, double planet_radius_m)
    {
        const uint64_t cellCount = elevation_m.size();
        const std::span<const float> elevation = elevation_m;
        const double radiusKm = planet_radius_m / k_MetresPerKm;

        DrainageField result
        {
            .Order = healpix_order,
            .CellArea_km2 = 4.0 * std::numbers::pi * radiusKm * radiusKm / static_cast<double>(cellCount),
            .Receiver = std::vector<int64_t>(cellCount, -1),
            .Area_km2 = std::vector<float>(cellCount, 0.0f),
            .PondDepth_m = std::vector<float>(cellCount, 0.0f),
            .Outlet = std::vector<int64_t>(cellCount, -1),
            .DistanceToOutlet_km = std::vector<float>(cellCount, 0.0f),
            .MeanTransport_km = std::vector<float>(cellCount, 0.0f),
            .Sink = std::vector<int32_t>(cellCount, -1),
            .Sinks = {},
        };

        const auto isOcean = [&elevation](uint64_t cell)
        {
            return elevation[cell] < 0.0f;
        };

        std::vector<std::array<int64_t, 8>> neighbours(cellCount);

        for (uint64_t cell = 0u; cell < cellCount; ++cell)
        {
            neighbours[cell] = HealpixNeighbors8(cell, healpix_order);
        }

        // Priority-flood from the coast: each land cell's level is the lowest height that water must rise to on any
        // path from it to the ocean. The pop order is a topological order: a cell's receiver always pops before it.
        std::vector<float> level(elevation.begin(), elevation.end());
        std::vector<int64_t> floodParent(cellCount, -1);
        std::vector<uint8_t> visited(cellCount, 0u);
        std::vector<uint64_t> order;
        order.reserve(cellCount);
        FloodQueue queue;
        uint64_t sequence = 0u;

        for (uint64_t cell = 0u; cell < cellCount; ++cell)
        {
            if (isOcean(cell))
            {
                visited[cell] = 1u;
            }
        }

        const auto isOceanNeighbour = [&isOcean](int64_t neighbour)
        {
            return neighbour >= 0 && isOcean(static_cast<uint64_t>(neighbour));
        };

        for (uint64_t cell = 0u; cell < cellCount; ++cell)
        {
            if (isOcean(cell))
            {
                continue;
            }

            if (std::ranges::any_of(neighbours[cell], isOceanNeighbour))
            {
                visited[cell] = 1u;
                queue.push(FloodEntry{ .Level = level[cell], .Sequence = sequence++, .Cell = cell });
            }
        }

        // a planet with no ocean drains to its lowest cell
        if (queue.empty() && cellCount > 0u)
        {
            const uint64_t lowest = static_cast<uint64_t>(std::ranges::min_element(elevation) - elevation.begin());
            visited[lowest] = 1u;
            queue.push(FloodEntry{ .Level = level[lowest], .Sequence = sequence++, .Cell = lowest });
        }

        while (!queue.empty())
        {
            const FloodEntry entry = queue.top();
            queue.pop();
            order.push_back(entry.Cell);

            for (const int64_t neighbour : neighbours[entry.Cell])
            {
                if (neighbour < 0 || visited[static_cast<uint64_t>(neighbour)] != 0u)
                {
                    continue;
                }

                const uint64_t next = static_cast<uint64_t>(neighbour);
                visited[next] = 1u;
                level[next] = std::max(elevation[next], entry.Level);
                floodParent[next] = static_cast<int64_t>(entry.Cell);
                queue.push(FloodEntry{ .Level = level[next], .Sequence = sequence++, .Cell = next });
            }
        }

        // Receivers: steepest descent on the filled surface where it falls; on a flat (a filled depression included)
        // the flood parent. Both steps go to a cell that popped earlier, so the paths have no cycle.
        for (const uint64_t cell : order)
        {
            int64_t steepest = -1;
            double steepestDrop = 0.0;

            for (size_t slot = 0u; slot < 8u; ++slot)
            {
                const int64_t neighbour = neighbours[cell][slot];

                if (neighbour < 0)
                {
                    continue;
                }

                const double drop = static_cast<double>(level[cell] - level[static_cast<uint64_t>(neighbour)]) /
                                    k_NeighbourDistance[slot];

                if (drop > steepestDrop)
                {
                    steepestDrop = drop;
                    steepest = neighbour;
                }
            }

            result.Receiver[cell] = (steepest >= 0) ? steepest : floodParent[cell];
            result.PondDepth_m[cell] = level[cell] - elevation[cell];
        }

        // drainage area: up the pop order in reverse, each cell gives its total to its receiver
        for (const uint64_t cell : order)
        {
            result.Area_km2[cell] = static_cast<float>(result.CellArea_km2);
        }

        for (auto it = order.rbegin(); it != order.rend(); ++it)
        {
            const int64_t receiver = result.Receiver[*it];

            if (receiver >= 0 && !isOcean(static_cast<uint64_t>(receiver)))
            {
                result.Area_km2[static_cast<uint64_t>(receiver)] += result.Area_km2[*it];
            }
        }

        // outlets: down the pop order, each cell takes its receiver's outlet
        for (const uint64_t cell : order)
        {
            const int64_t receiver = result.Receiver[cell];
            const bool reachesOcean = receiver < 0 || isOcean(static_cast<uint64_t>(receiver));
            result.Outlet[cell] = reachesOcean ? static_cast<int64_t>(cell) : result.Outlet[static_cast<uint64_t>(receiver)];
        }

        // the great-circle distance between two cell centres (km)
        const auto stepLength = [healpix_order, radiusKm](uint64_t from, uint64_t to)
        {
            const math::Double3 a = HealpixPixelCenter(from, healpix_order);
            const math::Double3 b = HealpixPixelCenter(to, healpix_order);
            const double cosine = std::clamp((a.x * b.x) + (a.y * b.y) + (a.z * b.z), -1.0, 1.0);
            return radiusKm * std::acos(cosine);
        };

        // the step from each land cell to its land receiver (km); 0 where the receiver is ocean or none
        std::vector<double> step(cellCount, 0.0);

        for (const uint64_t cell : order)
        {
            const int64_t receiver = result.Receiver[cell];

            if (receiver >= 0 && !isOcean(static_cast<uint64_t>(receiver)))
            {
                step[cell] = stepLength(cell, static_cast<uint64_t>(receiver));
            }
        }

        // distance to the outlet: down the pop order, each cell adds its step to its receiver's distance
        for (const uint64_t cell : order)
        {
            const int64_t receiver = result.Receiver[cell];

            if (step[cell] > 0.0)
            {
                const double downstream = result.DistanceToOutlet_km[static_cast<uint64_t>(receiver)];
                result.DistanceToOutlet_km[cell] = static_cast<float>(downstream + step[cell]);
            }
        }

        // Mean transport: up the pop order in reverse. upstreamCells counts the cells that drain through a cell;
        // pathSum adds their path lengths to it. A cell gives both to its receiver, and each of its upstream cells
        // travels one more step.
        std::vector<double> upstreamCells(cellCount, 0.0);
        std::vector<double> pathSum(cellCount, 0.0);

        for (const uint64_t cell : order)
        {
            upstreamCells[cell] = 1.0;
        }

        for (auto it = order.rbegin(); it != order.rend(); ++it)
        {
            const uint64_t cell = *it;
            result.MeanTransport_km[cell] = static_cast<float>(pathSum[cell] / upstreamCells[cell]);

            if (step[cell] > 0.0)
            {
                const uint64_t receiver = static_cast<uint64_t>(result.Receiver[cell]);
                upstreamCells[receiver] += upstreamCells[cell];
                pathSum[receiver] += pathSum[cell] + (upstreamCells[cell] * step[cell]);
            }
        }

        // depressions: the connected cells with a pond depth above 0
        std::vector<uint64_t> stack;

        for (const uint64_t start : order)
        {
            if (result.PondDepth_m[start] <= 0.0f || result.Sink[start] >= 0)
            {
                continue;
            }

            const int32_t sinkIndex = static_cast<int32_t>(result.Sinks.size());
            SinkBasin basin{ .SpillElevation_m = level[start], .SpillCell = start, .CellCount = 0u, .MaxDepth_m = 0.0f };
            result.Sink[start] = sinkIndex;
            stack.assign(1u, start);

            while (!stack.empty())
            {
                const uint64_t cell = stack.back();
                stack.pop_back();
                basin.CellCount += 1u;
                basin.MaxDepth_m = std::max(basin.MaxDepth_m, result.PondDepth_m[cell]);

                for (const int64_t neighbour : neighbours[cell])
                {
                    if (neighbour < 0)
                    {
                        continue;
                    }

                    const uint64_t next = static_cast<uint64_t>(neighbour);

                    if (result.PondDepth_m[next] > 0.0f && result.Sink[next] < 0 && level[next] == level[start])
                    {
                        result.Sink[next] = sinkIndex;
                        stack.push_back(next);
                    }
                }
            }

            // the spill cell: follow the flow path until it leaves the depression
            uint64_t cell = start;

            while (result.Sink[cell] == sinkIndex && result.Receiver[cell] >= 0)
            {
                cell = static_cast<uint64_t>(result.Receiver[cell]);
            }

            basin.SpillCell = cell;
            result.Sinks.push_back(basin);
        }

        return result;
    }
}
