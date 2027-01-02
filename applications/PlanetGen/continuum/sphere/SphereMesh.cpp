#include "SphereMesh.hpp"
#include "SphereConstants.hpp"
#include "geo/Healpix.hpp"
#include "SphereTypes.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <numeric>
#include <span>
#include <vector>

namespace continuum::sphere
{
    using math::Double3;

    namespace
    {
        // Terms of a product pack the position in a row into 6 or 8 bits (MultigridData)
        constexpr size_t k_MaxRowBlocks = 64u;
        constexpr size_t k_TermWordBytes = sizeof(uint32_t);

        // The distinct columns of one sparse row. The candidates repeat much, so a stamp drops the repeats
        // before the sort
        struct RowColumns
        {
            std::vector<uint32_t> Stamp;  // per column: 1 + the last row that has it
            std::vector<uint32_t> Cols;
            size_t Count;
        };

        struct ProlongCandidate
        {
            double Distance;
            uint32_t Cell;
        };

        [[nodiscard]] Double3 ProjectToTangent(const Double3& vec, const Double3& up) noexcept;
        void SetCellPositions(SphereMeshData& mesh);
        void BuildEdges(SphereMeshData& mesh);
        void AddEdge(
            SphereMeshData& mesh, uint32_t cell, uint32_t neighbor, const Double3& v0, const Double3& v1);
        void BuildCorners(SphereMeshData& mesh);
        void SetNeighborWeights(SphereMeshData& mesh);
        [[nodiscard]] double MeasureClosureError(const SphereMeshData& mesh) noexcept;
        void BuildProlongation(const SphereMeshData& fine,
                               const SphereMeshData& coarse,
                               std::vector<uint32_t>& out_cells);
        void BuildRestriction(std::span<const uint32_t> prolong_cells,
                              size_t coarse_count,
                              std::vector<uint32_t>& out_start,
                              std::vector<uint32_t>& out_list);
        void BuildStencilPattern(const SphereMeshData& mesh,
                                 std::vector<uint32_t>& out_start,
                                 std::vector<uint32_t>& out_cols);
        void BuildProductPattern(MultigridData& data, size_t level);
        void BuildCoarsePattern(MultigridData& data, size_t level);
        void BuildProductTerms(MultigridData& data, size_t level);
        void BuildCoarseTerms(MultigridData& data, size_t level);
        void ColourStencil(MultigridData& data);
        [[nodiscard]] RowColumns MakeRowColumns(size_t column_count);
        void AddColumns(RowColumns& set, std::span<const uint32_t> columns, uint32_t stamp) noexcept;
        void AppendSortedRow(RowColumns& set, std::vector<uint32_t>& out);
        [[nodiscard]] std::span<const uint32_t> NeighborsOf(const SphereMeshData& mesh,
                                                            uint32_t cell) noexcept;
        [[nodiscard]] std::span<const uint32_t> RowOf(std::span<const uint32_t> start,
                                                      std::span<const uint32_t> cols,
                                                      size_t row) noexcept;
    }

    Double3 NormalizedOrPole(const Double3& vec) noexcept
    {
        const double length = vec.Length();

        if (length <= 1e-30)
        {
            return Double3{ 0.0, 0.0, 1.0 };
        }

        return vec * (1.0 / length);
    }

    Double3 PointOnArc(const Double3& from, const Double3& toward, double angle_rad) noexcept
    {
        return from * std::cos(angle_rad) + toward * std::sin(angle_rad);
    }

    double GeodesicKm(const Double3& from, const Double3& to, double radius_km) noexcept
    {
        return radius_km * std::acos(std::clamp(from.Dot(to), -1.0, 1.0));
    }

    SphereMeshData BuildSphereMesh(uint32_t order, double radius_km)
    {
        SphereMeshData mesh{};
        mesh.Order = order;
        mesh.RadiusKm = radius_km;
        mesh.CellCount = static_cast<int32_t>(geo::HealpixPixelCount(order));
        mesh.CellAreaKm2 = 4.0 * std::numbers::pi * radius_km * radius_km /
                           static_cast<double>(mesh.CellCount);
        mesh.DxKm = std::sqrt(mesh.CellAreaKm2);
        SetCellPositions(mesh);
        BuildEdges(mesh);
        BuildCorners(mesh);
        SetNeighborWeights(mesh);
        mesh.MaxClosureErr = MeasureClosureError(mesh);
        return mesh;
    }

    MultigridData BuildMultigridData(const SphereMeshData& fine)
    {
        const size_t levelCount = size_t{ fine.Order - k_MgCoarsestOrder } + 1u;
        MultigridData data{};
        data.LevelCount = static_cast<int32_t>(levelCount);
        data.ProlongIdx.resize(levelCount);
        data.ProlongW.resize(levelCount);
        data.RestrictStart.resize(levelCount);
        data.RestrictList.resize(levelCount);
        data.GalRowStart.resize(levelCount);
        data.GalCols.resize(levelCount);
        data.ApRowStart.resize(levelCount);
        data.ApCols.resize(levelCount);
        data.ApEntry.resize(levelCount);
        data.ApTerms.resize(levelCount);
        data.RapTermStart.resize(levelCount);
        data.RapTerms.resize(levelCount);

        for (uint32_t order = fine.Order; order > k_MgCoarsestOrder; --order)
        {
            data.CoarseMeshes.push_back(BuildSphereMesh(order - 1u, fine.RadiusKm));
        }

        BuildStencilPattern(fine, data.GalRowStart[0], data.GalCols[0]);
        ColourStencil(data);

        for (size_t level = 0; level + 1u < levelCount; ++level)
        {
            const SphereMeshData& levelMesh = (level == 0u) ? fine : data.CoarseMeshes[level - 1u];
            const SphereMeshData& coarse = data.CoarseMeshes[level];
            std::vector<uint32_t>& prolongCells = data.ProlongIdx[level];
            BuildProlongation(levelMesh, coarse, prolongCells);
            data.ProlongW[level].resize(prolongCells.size());

            for (size_t slot = 0; slot < prolongCells.size(); ++slot)
            {
                data.ProlongW[level][slot] = k_MgProlongWeights[slot % 4u];
            }

            BuildRestriction(prolongCells,
                             coarse.CellDirs.size(),
                             data.RestrictStart[level + 1u],
                             data.RestrictList[level + 1u]);
            BuildProductPattern(data, level);
            BuildCoarsePattern(data, level);
            BuildProductTerms(data, level);
            BuildCoarseTerms(data, level);
        }

        return data;
    }

    namespace
    {
        void SetCellPositions(SphereMeshData& mesh)
        {
            const size_t cellCount = static_cast<size_t>(mesh.CellCount);
            const float invCellAreaKm2 = static_cast<float>(1.0 / mesh.CellAreaKm2);
            mesh.CellDirs.resize(cellCount);
            mesh.CellPos.resize(cellCount * 4u);
            geo::HealpixPixelCenters(mesh.Order, mesh.CellDirs);

            for (size_t cell = 0; cell < cellCount; ++cell)
            {
                const Double3 center = mesh.CellDirs[cell];
                mesh.CellPos[(cell * 4u) + 0u] = static_cast<float>(center.x);
                mesh.CellPos[(cell * 4u) + 1u] = static_cast<float>(center.y);
                mesh.CellPos[(cell * 4u) + 2u] = static_cast<float>(center.z);
                mesh.CellPos[(cell * 4u) + 3u] = invCellAreaKm2;
            }
        }

        void BuildEdges(SphereMeshData& mesh)
        {
            const size_t cellCount = mesh.CellDirs.size();
            mesh.CellNbrs.resize(cellCount * 4u, 0u);
            mesh.CellEdges.resize(cellCount * 4u, 0u);
            mesh.CellRing.resize(cellCount * 8u, 0);
            mesh.EdgeCells.reserve(cellCount * 4u);
            mesh.EdgeNormalLen.reserve(cellCount * 8u);
            mesh.EdgeMidDist.reserve(cellCount * 8u);

            for (uint32_t cell = 0; cell < cellCount; ++cell)
            {
                // W, NW, N, NE, E, SE, S, SW: side k is entry 2k, and corner k is between the sides k and k +
                // 1
                const std::array<int64_t, 8> ring = geo::HealpixNeighbors8(cell, mesh.Order);
                std::array<Double3, 4> corners;

                for (size_t slot = 0u; slot < 8u; ++slot)
                {
                    const int64_t around = (ring[slot] >= 0) ? ring[slot] : int64_t{ cell };
                    mesh.CellRing[(size_t{ cell } * 8u) + slot] = static_cast<int32_t>(around);
                }

                for (size_t k = 0; k < 4u; ++k)
                {
                    const Double3 sides = mesh.CellDirs[static_cast<size_t>(ring[2u * k])]
                        + mesh.CellDirs[static_cast<size_t>(ring[((2u * k) + 2u) % 8u])];
                    const int64_t diagonal = ring[(2u * k) + 1u];
                    Double3 sum = mesh.CellDirs[cell] + sides;

                    // 24 cell corners of the sphere touch only three cells
                    if (diagonal >= 0)
                    {
                        sum += mesh.CellDirs[static_cast<size_t>(diagonal)];
                    }

                    corners[k] = NormalizedOrPole(sum);
                }

                for (size_t k = 0; k < 4u; ++k)
                {
                    const uint32_t neighbor = static_cast<uint32_t>(ring[2u * k]);
                    const size_t slot = (size_t{ cell } * 4u) + k;
                    mesh.CellNbrs[slot] = neighbor;

                    // The cell with the lower index makes the edge
                    if (neighbor > cell)
                    {
                        mesh.CellEdges[slot] = static_cast<uint32_t>(mesh.EdgeCells.size() / 2u);
                        AddEdge(mesh, cell, neighbor, corners[(k + 3u) % 4u], corners[k]);
                    }
                    else
                    {
                        const std::span<const uint32_t> theirs = NeighborsOf(mesh, neighbor);
                        const std::ptrdiff_t side = std::ranges::find(theirs, cell) - theirs.begin();
                        mesh.CellEdges[slot] =
                            mesh.CellEdges[(size_t{ neighbor } * 4u) + static_cast<size_t>(side)] |
                            k_EdgeSignMask;
                    }
                }
            }

            mesh.EdgeCount = static_cast<int32_t>(mesh.EdgeCells.size() / 2u);
        }

        // The normal points from cell to neighbor
        void AddEdge(
            SphereMeshData& mesh, uint32_t cell, uint32_t neighbor, const Double3& v0, const Double3& v1)
        {
            const Double3 from = mesh.CellDirs[cell];
            const Double3 to = mesh.CellDirs[neighbor];
            const Double3 middle = NormalizedOrPole(v0 + v1);
            Double3 normal = NormalizedOrPole((v1 - v0).Cross(middle));

            if (normal.Dot(to - from) < 0.0)
            {
                normal = normal * -1.0;
            }

            const auto append = [](std::vector<float>& out, const Double3& vec, double length)
            {
                out.push_back(static_cast<float>(vec.x));
                out.push_back(static_cast<float>(vec.y));
                out.push_back(static_cast<float>(vec.z));
                out.push_back(static_cast<float>(length));
            };
            mesh.EdgeCells.push_back(cell);
            mesh.EdgeCells.push_back(neighbor);
            append(mesh.EdgeNormalLen, normal, GeodesicKm(v0, v1, mesh.RadiusKm));
            append(mesh.EdgeMidDist, middle, GeodesicKm(from, to, mesh.RadiusKm));
        }

        // Corner k of a cell is between its sides k and k + 1. The cell with the lowest index makes it.
        void BuildCorners(SphereMeshData& mesh)
        {
            const size_t cellCount = mesh.CellDirs.size();
            mesh.CellCorners.resize(cellCount * 4u, k_NoCell);
            mesh.CornerCells.reserve((cellCount + 2u) * 4u);

            for (uint32_t cell = 0; cell < cellCount; ++cell)
            {
                const std::span<const int32_t> ring{ &mesh.CellRing[size_t{ cell } * 8u], 8u };

                for (size_t k = 0; k < 4u; ++k)
                {
                    const uint32_t diagonal = static_cast<uint32_t>(ring[(2u * k) + 1u]);
                    const std::array<uint32_t, 4> around
                    {
                        cell,
                        static_cast<uint32_t>(ring[2u * k]),
                        (diagonal == cell) ? k_NoCell : diagonal,
                        static_cast<uint32_t>(ring[((2u * k) + 2u) % 8u]),
                    };

                    if (std::ranges::min(around) != cell)
                    {
                        continue;
                    }

                    const uint32_t corner = static_cast<uint32_t>(mesh.CornerCells.size() / 4u);
                    mesh.CornerCells.insert(mesh.CornerCells.end(), around.begin(), around.end());

                    for (uint32_t slot = 0; slot < 4u; ++slot)
                    {
                        if (around[slot] == k_NoCell)
                        {
                            continue;
                        }

                        const std::span<uint32_t> theirs{ &mesh.CellCorners[size_t{ around[slot] } * 4u], 4u };
                        *std::ranges::find(theirs, k_NoCell) = corner | (slot << k_CornerSlotShift);
                    }
                }
            }
        }

        // Laplacian weights: with CellNbrs, cell kernels skip the CellEdges -> EdgeCells chain
        void SetNeighborWeights(SphereMeshData& mesh)
        {
            mesh.CellNbrW.resize(mesh.CellEdges.size());

            for (size_t slot = 0; slot < mesh.CellEdges.size(); ++slot)
            {
                const size_t edge = mesh.CellEdges[slot] & ~k_EdgeSignMask;
                const float invArea = mesh.CellPos[((slot / 4u) * 4u) + 3u];
                const float distance = std::max(mesh.EdgeMidDist[(edge * 4u) + 3u], k_MeshSmallEps);
                mesh.CellNbrW[slot] = invArea * (mesh.EdgeNormalLen[(edge * 4u) + 3u] / distance);
            }
        }

        // The discrete Gauss-Green closure sum_k (s_k * L_k * n_k), projected onto the tangent plane of each
        // cell
        double MeasureClosureError(const SphereMeshData& mesh) noexcept
        {
            double maxError = 0.0;

            for (size_t cell = 0; cell < mesh.CellDirs.size(); ++cell)
            {
                Double3 sum{};

                for (size_t slot = cell * 4u; slot < (cell * 4u) + 4u; ++slot)
                {
                    const uint32_t packed = mesh.CellEdges[slot];
                    const float* edge = &mesh.EdgeNormalLen[size_t{ packed & ~k_EdgeSignMask } * 4u];
                    const double sign = ((packed & k_EdgeSignMask) != 0u) ? -1.0 : 1.0;
                    sum += Double3{ edge[0], edge[1], edge[2] } * (sign * static_cast<double>(edge[3]));
                }

                maxError =
                    std::max(maxError, ProjectToTangent(sum, mesh.CellDirs[cell]).Length() / mesh.DxKm);
            }

            return maxError;
        }

        // Four coarse cells per fine cell: the parent, then the 3 nearest of its neighbours and theirs
        void BuildProlongation(const SphereMeshData& fine,
                               const SphereMeshData& coarse,
                               std::vector<uint32_t>& out_cells)
        {
            out_cells.resize(fine.CellDirs.size() * 4u);
            std::vector<uint32_t> candidates;
            std::vector<ProlongCandidate> ranked;

            for (uint32_t parent = 0; parent < coarse.CellDirs.size(); ++parent)
            {
                // The 4 children of a parent have the same candidates
                candidates.clear();

                for (const uint32_t neighbor : NeighborsOf(coarse, parent))
                {
                    const std::span<const uint32_t> theirs = NeighborsOf(coarse, neighbor);
                    candidates.push_back(neighbor);
                    candidates.insert(candidates.end(), theirs.begin(), theirs.end());
                }

                std::ranges::sort(candidates);
                const auto repeats = std::ranges::unique(candidates);
                candidates.erase(repeats.begin(), repeats.end());
                std::erase(candidates, parent);

                for (size_t child = size_t{ parent } * 4u; child < (size_t{ parent } * 4u) + 4u; ++child)
                {
                    ranked.clear();

                    for (const uint32_t cell : candidates)
                    {
                        ranked.push_back({ (coarse.CellDirs[cell] - fine.CellDirs[child]).Length(), cell });
                    }

                    std::ranges::partial_sort(ranked, ranked.begin() + 3, {}, &ProlongCandidate::Distance);
                    out_cells[child * 4u] = parent;

                    for (size_t s = 0; s < 3u; ++s)
                    {
                        out_cells[(child * 4u) + 1u + s] = ranked[s].Cell;
                    }
                }
            }
        }

        // The transpose as CSR on the coarse level: each coarse cell lists the (fine cell, slot) pairs that
        // name it
        void BuildRestriction(std::span<const uint32_t> prolong_cells,
                              size_t coarse_count,
                              std::vector<uint32_t>& out_start,
                              std::vector<uint32_t>& out_list)
        {
            out_start.assign(coarse_count + 1u, 0u);

            for (const uint32_t coarse : prolong_cells)
            {
                ++out_start[size_t{ coarse } + 1u];
            }

            std::partial_sum(out_start.begin(), out_start.end(), out_start.begin());
            std::vector<uint32_t> fill(out_start.begin(), out_start.end() - 1);
            out_list.resize(prolong_cells.size());

            for (size_t entry = 0; entry < prolong_cells.size(); ++entry)
            {
                const size_t at = fill[prolong_cells[entry]]++;
                out_list[at] = static_cast<uint32_t>(entry);
            }
        }

        // The rows of the Galerkin matrices have the diagonal first, then the other columns in ascending
        // order. Level 0: corner elements couple a cell to the eight cells round it
        void BuildStencilPattern(const SphereMeshData& mesh,
                                 std::vector<uint32_t>& out_start,
                                 std::vector<uint32_t>& out_cols)
        {
            const size_t cellCount = mesh.CellDirs.size();
            RowColumns set = MakeRowColumns(cellCount);
            out_start.assign(cellCount + 1u, 0u);
            out_cols.reserve(cellCount * 9u);

            for (uint32_t row = 0; row < cellCount; ++row)
            {
                const std::span<const uint32_t> ring = NeighborsOf(mesh, row);
                set.Stamp[row] = row + 1u; // the diagonal is not one of the others
                AddColumns(set, ring, row + 1u);

                for (size_t slot = 1u; slot < 8u; slot += 2u)
                {
                    const uint32_t diagonal = static_cast<uint32_t>(mesh.CellRing[(size_t{ row } * 8u) + slot]);
                    AddColumns(set, std::span{ &diagonal, 1u }, row + 1u);
                }

                out_cols.push_back(row);
                AppendSortedRow(set, out_cols);
                out_start[size_t{ row } + 1u] = static_cast<uint32_t>(out_cols.size());
            }
        }

        // A P for one level: row a has the coarse cells that P names for every column of row a of A. GalApCS
        // fills it; GalRapCS reads it.
        void BuildProductPattern(MultigridData& data, size_t level)
        {
            const std::vector<uint32_t>& rowStart = data.GalRowStart[level];
            const std::span<const uint32_t> targets{ data.ProlongIdx[level] };
            std::vector<uint32_t>& start = data.ApRowStart[level];
            std::vector<uint32_t>& cols = data.ApCols[level];
            const size_t rowCount = rowStart.size() - 1u;
            RowColumns set = MakeRowColumns(data.RestrictStart[level + 1u].size() - 1u);
            start.assign(rowCount + 1u, 0u);
            cols.reserve(rowCount * ((level == 0u) ? 9u : 19u)); // about the mean row length

            for (size_t row = 0; row < rowCount; ++row)
            {
                for (const uint32_t column : RowOf(rowStart, data.GalCols[level], row))
                {
                    AddColumns(set,
                               targets.subspan(size_t{ column } * 4u, 4u),
                               static_cast<uint32_t>(row) + 1u);
                }

                AppendSortedRow(set, cols);
                start[row + 1u] = static_cast<uint32_t>(cols.size());
            }
        }

        // R A P, the matrix of the next level: row I is the union of the rows of A P that R gathers into I
        void BuildCoarsePattern(MultigridData& data, size_t level)
        {
            const std::vector<uint32_t>& gatherStart = data.RestrictStart[level + 1u];
            const std::vector<uint32_t>& gatherList = data.RestrictList[level + 1u];
            std::vector<uint32_t>& start = data.GalRowStart[level + 1u];
            std::vector<uint32_t>& cols = data.GalCols[level + 1u];
            const size_t rowCount = gatherStart.size() - 1u;
            RowColumns set = MakeRowColumns(rowCount);
            start.assign(rowCount + 1u, 0u);
            cols.reserve(rowCount * 33u);

            for (size_t row = 0; row < rowCount; ++row)
            {
                const uint32_t stamp = static_cast<uint32_t>(row) + 1u;
                set.Stamp[row] = stamp;

                for (size_t entry = gatherStart[row]; entry < gatherStart[row + 1u]; ++entry)
                {
                    AddColumns(set,
                               RowOf(data.ApRowStart[level], data.ApCols[level], gatherList[entry] / 4u),
                               stamp);
                }

                cols.push_back(static_cast<uint32_t>(row));
                AppendSortedRow(set, cols);
                start[row + 1u] = static_cast<uint32_t>(cols.size());
            }
        }

        // (A P)[a, J] sums A[a, b] W[b, q] over the blocks b of row a and the slots q whose target is J. Each pair of a
        // block and a slot is one term of one J, so the terms of a row start at 4 times its first block. Scalar: each
        // write depends on the one before (SIMD exception b).
        void BuildProductTerms(MultigridData& data, size_t level)
        {
            const std::vector<uint32_t>& rowStart = data.GalRowStart[level];
            const std::vector<uint32_t>& targets = data.ProlongIdx[level];
            const std::vector<uint32_t>& apStart = data.ApRowStart[level];
            std::vector<uint32_t>& entries = data.ApEntry[level];
            std::vector<uint8_t>& terms = data.ApTerms[level];
            const size_t rowCount = rowStart.size() - 1u;
            std::vector<uint32_t> slotOf(data.RestrictStart[level + 1u].size() - 1u, 0u);
            entries.resize(data.ApCols[level].size() + 1u);
            terms.resize(data.GalCols[level].size() * 4u);

            for (size_t row = 0; row < rowCount; ++row)
            {
                const std::span<const uint32_t> blocks = RowOf(rowStart, data.GalCols[level], row);
                const std::span<const uint32_t> columns = RowOf(apStart, data.ApCols[level], row);
                assert(blocks.size() <= k_MaxRowBlocks);
                std::array<uint32_t, (k_MaxRowBlocks * 4u) + 1u> fill{};

                for (size_t slot = 0; slot < columns.size(); ++slot)
                {
                    slotOf[columns[slot]] = static_cast<uint32_t>(slot);
                }

                for (const uint32_t block : blocks)
                {
                    for (size_t q = 0; q < 4u; ++q)
                    {
                        ++fill[slotOf[targets[(size_t{ block } * 4u) + q]] + 1u];
                    }
                }

                std::partial_sum(fill.begin(), fill.begin() + static_cast<ptrdiff_t>(columns.size()) + 1, fill.begin());

                for (size_t slot = 0; slot < columns.size(); ++slot)
                {
                    entries[apStart[row] + slot] = (static_cast<uint32_t>(row) << 8u) | fill[slot];
                }

                const size_t base = size_t{ rowStart[row] } * 4u;

                for (size_t term = 0; term < blocks.size() * 4u; ++term)
                {
                    const uint32_t target = targets[(size_t{ blocks[term / 4u] } * 4u) + (term % 4u)];
                    terms[base + fill[slotOf[target]]++] = static_cast<uint8_t>(term);
                }
            }

            entries.back() = static_cast<uint32_t>(rowCount) << 8u;
        }

        // A_c[I, J] sums W[a, q]^T (A P)[a, J] over the restriction entries (a, q) of row I whose row of A P has J. Scalar:
        // as BuildProductTerms.
        void BuildCoarseTerms(MultigridData& data, size_t level)
        {
            const std::vector<uint32_t>& gatherStart = data.RestrictStart[level + 1u];
            const std::vector<uint32_t>& gatherList = data.RestrictList[level + 1u];
            const std::vector<uint32_t>& rowStart = data.GalRowStart[level + 1u];
            const std::vector<uint32_t>& cols = data.GalCols[level + 1u];
            std::vector<uint32_t>& termStart = data.RapTermStart[level + 1u];
            std::vector<uint16_t>& terms = data.RapTerms[level + 1u];
            const size_t rowCount = rowStart.size() - 1u;
            std::vector<uint32_t> blockOf(rowCount, 0u);
            std::vector<uint32_t> fill(cols.size(), 0u);
            termStart.assign(cols.size() + 1u, 0u);

            const auto forEachTerm = [&](auto&& visit)
            {
                for (size_t row = 0; row < rowCount; ++row)
                {
                    for (uint32_t block = rowStart[row]; block < rowStart[row + 1u]; ++block)
                    {
                        blockOf[cols[block]] = block;
                    }

                    const std::span<const uint32_t> gathered = RowOf(gatherStart, gatherList, row);

                    for (size_t entry = 0; entry < gathered.size(); ++entry)
                    {
                        const std::span<const uint32_t> apRow = RowOf(data.ApRowStart[level], data.ApCols[level], gathered[entry] / 4u);
                        assert(gathered.size() <= 256u && apRow.size() <= 256u);

                        for (size_t slot = 0; slot < apRow.size(); ++slot)
                        {
                            visit(blockOf[apRow[slot]], static_cast<uint16_t>((entry << 8u) | slot));
                        }
                    }
                }
            };

            const auto count = [&termStart](uint32_t block, uint16_t)
            {
                ++termStart[size_t{ block } + 1u];
            };
            forEachTerm(count);

            std::partial_sum(termStart.begin(), termStart.end(), termStart.begin());
            std::copy(termStart.begin(), termStart.end() - 1, fill.begin());
            // the shader reads whole words
            const size_t perWord = k_TermWordBytes / sizeof(uint16_t);
            terms.assign((size_t{ termStart.back() } + perWord - 1u) / perWord * perWord, uint16_t{ 0u });

            const auto place = [&terms, &fill](uint32_t block, uint16_t term)
            {
                terms[fill[block]++] = term;
            };
            forEachTerm(place);
        }

        // Level 0 probe colours: two cells may share a colour only if no row holds both (greedy, in cell
        // order)
        void ColourStencil(MultigridData& data)
        {
            const std::vector<uint32_t>& start = data.GalRowStart[0];
            const std::vector<uint32_t>& cols = data.GalCols[0];
            const size_t cellCount = start.size() - 1u;
            data.Colour.assign(cellCount, k_GalMaxColours);
            data.ColourCount = 0u;
            static_assert(k_GalMaxColours == 64u); // one bit per colour

            for (size_t cell = 0; cell < cellCount; ++cell)
            {
                uint64_t taken = 0u;

                for (const uint32_t neighbor : RowOf(start, cols, cell))
                {
                    for (const uint32_t other : RowOf(start, cols, neighbor))
                    {
                        const uint32_t used = data.Colour[other];
                        taken |= uint64_t{ used < k_GalMaxColours } << (used & 63u);
                    }
                }

                const uint32_t colour = static_cast<uint32_t>(std::countr_one(taken));
                data.Colour[cell] = colour;
                data.ColourCount = std::max(data.ColourCount, colour + 1u);
            }
        }

        RowColumns MakeRowColumns(size_t column_count)
        {
            RowColumns set{};
            set.Stamp.resize(column_count, 0u);
            set.Cols.resize(column_count +
                            1u); // one spare: AddColumns writes before it knows that a column is new
            return set;
        }

        void AddColumns(RowColumns& set, std::span<const uint32_t> columns, uint32_t stamp) noexcept
        {
            size_t count = set.Count;

            for (const uint32_t column : columns)
            {
                set.Cols[count] = column;
                count += (set.Stamp[column] != stamp) ? 1u : 0u;
                set.Stamp[column] = stamp;
            }

            set.Count = count;
        }

        void AppendSortedRow(RowColumns& set, std::vector<uint32_t>& out)
        {
            const std::span<uint32_t> row{ set.Cols.data(), set.Count };
            std::ranges::sort(row);
            out.insert(out.end(), row.begin(), row.end());
            set.Count = 0u;
        }

        std::span<const uint32_t> NeighborsOf(const SphereMeshData& mesh, uint32_t cell) noexcept
        {
            return { &mesh.CellNbrs[size_t{ cell } * 4u], 4u };
        }

        std::span<const uint32_t> RowOf(std::span<const uint32_t> start,
                                        std::span<const uint32_t> cols,
                                        size_t row) noexcept
        {
            return cols.subspan(start[row], start[row + 1u] - start[row]);
        }

        Double3 ProjectToTangent(const Double3& vec, const Double3& up) noexcept
        {
            return vec - up * vec.Dot(up);
        }
    }
}
