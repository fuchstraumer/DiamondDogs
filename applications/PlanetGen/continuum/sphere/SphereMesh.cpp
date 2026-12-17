#include "SphereMesh.hpp"
#include "SphereConstants.hpp"
#include "geo/Healpix.hpp"
#include "SphereTypes.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <unordered_map>
#include <vector>

namespace continuum::sphere
{
    namespace
    {
        void BuildGalerkinPatterns(const SphereMeshData& fine, MultigridData& data);
        void AppendCellNeighbours(const SphereMeshData& mesh, uint32_t cell, std::vector<uint32_t>& out);
    }

    Vec3d Add3(Vec3d a, Vec3d b) noexcept
    {
        return { a.X + b.X, a.Y + b.Y, a.Z + b.Z };
    }

    Vec3d Sub3(Vec3d a, Vec3d b) noexcept
    {
        return { a.X - b.X, a.Y - b.Y, a.Z - b.Z };
    }

    Vec3d Scale3(Vec3d a, double s) noexcept
    {
        return { a.X * s, a.Y * s, a.Z * s };
    }

    double Dot3(Vec3d a, Vec3d b) noexcept
    {
        return a.X * b.X + a.Y * b.Y + a.Z * b.Z;
    }

    Vec3d Cross3(Vec3d a, Vec3d b) noexcept
    {
        return
        {
            a.Y * b.Z - a.Z * b.Y,
            a.Z * b.X - a.X * b.Z,
            a.X * b.Y - a.Y * b.X,
        };
    }

    double Len3(Vec3d a) noexcept
    {
        return std::sqrt(Dot3(a, a));
    }

    Vec3d Norm3(Vec3d a) noexcept
    {
        const double len = Len3(a);

        if (len <= 1e-30)
        {
            return { 0.0, 0.0, 1.0 };
        }

        return Scale3(a, 1.0 / len);
    }

    Vec3d ProjectTangent3(Vec3d v, Vec3d r) noexcept
    {
        return Sub3(v, Scale3(r, Dot3(v, r)));
    }

    double GeodesicKm(Vec3d a, Vec3d b) noexcept
    {
        const double d = std::clamp(Dot3(a, b), -1.0, 1.0);
        return k_PlanetRadiusKm * std::acos(d);
    }

    // MixSeed64, ValueNoise3D and Fbm3D are copied from the plate generator (loom/PlanetPresets.cpp).

    SphereMeshData BuildSphereMesh(uint32_t order)
    {
        const int32_t cellCount = static_cast<int32_t>(geo::HealpixPixelCount(order));
        const double sphereAreaKm2 = 4.0 * std::numbers::pi * k_PlanetRadiusKm * k_PlanetRadiusKm;
        const double cellAreaKm2 = sphereAreaKm2 / static_cast<double>(cellCount);
        const double invCellAreaKm2 = 1.0 / cellAreaKm2;
        const double dxKm = std::sqrt(cellAreaKm2);

        SphereMeshData mesh{};
        mesh.Order = order;
        mesh.CellCount = cellCount;
        mesh.CellAreaKm2 = cellAreaKm2;
        mesh.DxKm = dxKm;
        mesh.CellDirs.resize(static_cast<size_t>(cellCount));
        mesh.CellPos.resize(static_cast<size_t>(cellCount) * 4u);
        mesh.CellEdges.resize(static_cast<size_t>(cellCount) * 4u, 0u);

        for (int32_t i = 0; i < cellCount; ++i)
        {
            const math::Double3 p = geo::HealpixPixelCenter(static_cast<uint64_t>(i), order);
            mesh.CellDirs[static_cast<size_t>(i)] = { p.x, p.y, p.z };
            const size_t base = static_cast<size_t>(i) * 4u;
            mesh.CellPos[base + 0u] = static_cast<float>(p.x);
            mesh.CellPos[base + 1u] = static_cast<float>(p.y);
            mesh.CellPos[base + 2u] = static_cast<float>(p.z);
            mesh.CellPos[base + 3u] = static_cast<float>(invCellAreaKm2);
        }

        // Cardinal directions in HealpixNeighbors8: 0 = W(-X), 2 = N(+Y), 4 = E(+X), 6 = S(-Y)
        // Adjacent corners around each cardinal edge k:
        //   edge 0 (W): corners SW (7) and NW (1)
        //   edge 1 (N): corners NW (1) and NE (3)
        //   edge 2 (E): corners NE (3) and SE (5)
        //   edge 3 (S): corners SE (5) and SW (7)
        constexpr std::array<int32_t, 4> k_CardinalIdx{ 0, 2, 4, 6 };
        constexpr std::array<int32_t, 4> k_CornerDiag{ 1, 3, 5, 7 }; // NW, NE, SE, SW
        constexpr std::array<std::array<int32_t, 2>, 4> k_CornerCards
        {{
            { 0, 2 }, // NW uses W, N
            { 2, 4 }, // NE uses N, E
            { 4, 6 }, // SE uses E, S
            { 6, 0 }, // SW uses S, W
        }};
        constexpr std::array<std::array<int32_t, 2>, 4> k_EdgeCornerPair
        {{
            { 3, 0 }, // W edge: SW -> NW
            { 0, 1 }, // N edge: NW -> NE
            { 1, 2 }, // E edge: NE -> SE
            { 2, 3 }, // S edge: SE -> SW
        }};

        std::unordered_map<uint64_t, uint32_t> edgeLookup;
        edgeLookup.reserve(static_cast<size_t>(cellCount) * 3u);

        mesh.EdgeCells.reserve(static_cast<size_t>(cellCount) * 4u);
        mesh.EdgeNormalLen.reserve(static_cast<size_t>(cellCount) * 8u);
        mesh.EdgeMidDist.reserve(static_cast<size_t>(cellCount) * 8u);

        for (int32_t i = 0; i < cellCount; ++i)
        {
            const std::array<int64_t, 8> n8 = geo::HealpixNeighbors8(static_cast<uint64_t>(i), order);
            const Vec3d rI = mesh.CellDirs[static_cast<size_t>(i)];

            // Compute 4 dual corner vertices of cell i (works cleanly for both 4-way and 24 3-way corners)
            std::array<Vec3d, 4> corners{};

            for (int32_t c = 0; c < 4; ++c)
            {
                Vec3d sum = Add3(rI, Add3(mesh.CellDirs[static_cast<size_t>(n8[static_cast<size_t>(k_CornerCards[static_cast<size_t>(c)][0])])],
                                          mesh.CellDirs[static_cast<size_t>(n8[static_cast<size_t>(k_CornerCards[static_cast<size_t>(c)][1])])]));
                const int64_t diag = n8[static_cast<size_t>(k_CornerDiag[static_cast<size_t>(c)])];

                if (diag >= 0)
                {
                    sum = Add3(sum, mesh.CellDirs[static_cast<size_t>(diag)]);
                }

                corners[static_cast<size_t>(c)] = Norm3(sum);
            }

            for (int32_t k = 0; k < 4; ++k)
            {
                const int32_t nb = static_cast<int32_t>(n8[static_cast<size_t>(k_CardinalIdx[static_cast<size_t>(k)])]);
                const int32_t a = std::min(i, nb);
                const int32_t b = std::max(i, nb);
                const uint64_t edgeKey = (static_cast<uint64_t>(a) << 32u) | static_cast<uint64_t>(b);

                auto it = edgeLookup.find(edgeKey);
                uint32_t edgeIdx = 0u;

                if (it == edgeLookup.end())
                {
                    edgeIdx = static_cast<uint32_t>(mesh.EdgeCells.size() / 2u);
                    edgeLookup.emplace(edgeKey, edgeIdx);

                    const Vec3d v0 = corners[static_cast<size_t>(k_EdgeCornerPair[static_cast<size_t>(k)][0])];
                    const Vec3d v1 = corners[static_cast<size_t>(k_EdgeCornerPair[static_cast<size_t>(k)][1])];
                    const Vec3d mE = Norm3(Add3(v0, v1));
                    const double edgeLen = GeodesicKm(v0, v1);

                    const Vec3d rA = mesh.CellDirs[static_cast<size_t>(a)];
                    const Vec3d rB = mesh.CellDirs[static_cast<size_t>(b)];
                    const double distAB = GeodesicKm(rA, rB);

                    Vec3d nE = Norm3(Cross3(Sub3(v1, v0), mE));

                    if (Dot3(nE, Sub3(rB, rA)) < 0.0)
                    {
                        nE = Scale3(nE, -1.0);
                    }

                    mesh.EdgeCells.push_back(static_cast<uint32_t>(a));
                    mesh.EdgeCells.push_back(static_cast<uint32_t>(b));

                    mesh.EdgeNormalLen.push_back(static_cast<float>(nE.X));
                    mesh.EdgeNormalLen.push_back(static_cast<float>(nE.Y));
                    mesh.EdgeNormalLen.push_back(static_cast<float>(nE.Z));
                    mesh.EdgeNormalLen.push_back(static_cast<float>(edgeLen));

                    mesh.EdgeMidDist.push_back(static_cast<float>(mE.X));
                    mesh.EdgeMidDist.push_back(static_cast<float>(mE.Y));
                    mesh.EdgeMidDist.push_back(static_cast<float>(mE.Z));
                    mesh.EdgeMidDist.push_back(static_cast<float>(distAB));
                }
                else
                {
                    edgeIdx = it->second;
                }

                const uint32_t packed = (i == a) ? edgeIdx : (edgeIdx | k_EdgeSignMask);
                mesh.CellEdges[static_cast<size_t>(i) * 4u + static_cast<size_t>(k)] = packed;
            }
        }

        mesh.EdgeCount = static_cast<int32_t>(mesh.EdgeCells.size() / 2u);

        // Per-cell neighbour table and Laplacian weights, so that cell kernels skip the CellEdges -> EdgeCells chain
        mesh.CellNbrs.resize(static_cast<size_t>(cellCount) * 4u, 0u);
        mesh.CellNbrW.resize(static_cast<size_t>(cellCount) * 4u, 0.0f);

        for (int32_t i = 0; i < cellCount; ++i)
        {
            const float invArea = mesh.CellPos[static_cast<size_t>(i) * 4u + 3u];

            for (int32_t k = 0; k < 4; ++k)
            {
                const size_t slot = static_cast<size_t>(i) * 4u + static_cast<size_t>(k);
                const uint32_t eIdx = mesh.CellEdges[slot] & ~k_EdgeSignMask;
                const uint32_t cellA = mesh.EdgeCells[static_cast<size_t>(eIdx) * 2u];
                const uint32_t cellB = mesh.EdgeCells[static_cast<size_t>(eIdx) * 2u + 1u];
                const float edgeLen = mesh.EdgeNormalLen[static_cast<size_t>(eIdx) * 4u + 3u];
                const float dist = std::max(mesh.EdgeMidDist[static_cast<size_t>(eIdx) * 4u + 3u], k_MeshSmallEps);
                mesh.CellNbrs[slot] = (cellA == static_cast<uint32_t>(i)) ? cellB : cellA;
                mesh.CellNbrW[slot] = invArea * (edgeLen / dist);
            }
        }

        // Validate discrete Gauss-Green closure sum_k (s_k * L_k * n_k) projected onto cell tangent plane
        double maxClosure = 0.0;

        for (int32_t i = 0; i < cellCount; ++i)
        {
            Vec3d sum{ 0.0, 0.0, 0.0 };

            for (int32_t k = 0; k < 4; ++k)
            {
                const uint32_t packed = mesh.CellEdges[static_cast<size_t>(i) * 4u + static_cast<size_t>(k)];
                const uint32_t eIdx = packed & ~k_EdgeSignMask;
                const double sgn = ((packed & k_EdgeSignMask) != 0u) ? -1.0 : 1.0;
                const size_t eBase = static_cast<size_t>(eIdx) * 4u;
                const double len = static_cast<double>(mesh.EdgeNormalLen[eBase + 3u]);
                const Vec3d nVec
                {
                    static_cast<double>(mesh.EdgeNormalLen[eBase + 0u]),
                    static_cast<double>(mesh.EdgeNormalLen[eBase + 1u]),
                    static_cast<double>(mesh.EdgeNormalLen[eBase + 2u]),
                };
                sum = Add3(sum, Scale3(nVec, sgn * len));
            }

            const Vec3d tang = ProjectTangent3(sum, mesh.CellDirs[static_cast<size_t>(i)]);
            maxClosure = std::max(maxClosure, Len3(tang) / dxKm);
        }

        mesh.MaxClosureErr = maxClosure;
        return mesh;
    }


    MultigridData BuildMultigridData(const SphereMeshData& fine)
    {
        MultigridData data{};
        data.LevelCount = static_cast<int32_t>(fine.Order - k_MgCoarsestOrder) + 1;
        data.ProlongIdx.resize(static_cast<size_t>(data.LevelCount));
        data.ProlongW.resize(static_cast<size_t>(data.LevelCount));
        data.RestrictStart.resize(static_cast<size_t>(data.LevelCount));
        data.RestrictList.resize(static_cast<size_t>(data.LevelCount));

        for (int32_t level = 1; level < data.LevelCount; ++level)
        {
            data.CoarseMeshes.push_back(BuildSphereMesh(fine.Order - static_cast<uint32_t>(level)));
        }

        const auto meshOf = [&](int32_t level) -> const SphereMeshData&
        {
            return (level == 0) ? fine : data.CoarseMeshes[static_cast<size_t>(level - 1)];
        };

        for (int32_t level = 0; level + 1 < data.LevelCount; ++level)
        {
            const SphereMeshData& f = meshOf(level);
            const SphereMeshData& c = meshOf(level + 1);
            const auto neighbours = [&c](uint32_t cell, std::vector<uint32_t>& out)
            {
                for (size_t k = 0; k < 4u; ++k)
                {
                    const uint32_t edge = c.CellEdges[static_cast<size_t>(cell) * 4u + k] & ~k_EdgeSignMask;
                    const uint32_t a = c.EdgeCells[static_cast<size_t>(edge) * 2u];
                    const uint32_t b = c.EdgeCells[static_cast<size_t>(edge) * 2u + 1u];
                    out.push_back((a == cell) ? b : a);
                }
            };

            std::vector<uint32_t>& idx = data.ProlongIdx[static_cast<size_t>(level)];
            std::vector<float>& w = data.ProlongW[static_cast<size_t>(level)];
            idx.resize(static_cast<size_t>(f.CellCount) * 4u);
            w.resize(static_cast<size_t>(f.CellCount) * 4u);
            std::vector<uint32_t> ring;
            std::vector<uint32_t> candidates;

            for (int32_t i = 0; i < f.CellCount; ++i)
            {
                // The parent first, then the 3 nearest distinct coarse cells among its neighbours and theirs
                const uint32_t parent = static_cast<uint32_t>(i) / 4u;
                const Vec3d ri = f.CellDirs[static_cast<size_t>(i)];
                ring.clear();
                candidates.clear();
                neighbours(parent, ring);

                for (const uint32_t nb : ring)
                {
                    candidates.push_back(nb);
                    neighbours(nb, candidates);
                }

                std::sort(candidates.begin(), candidates.end());
                candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
                std::erase(candidates, parent);

                const auto nearer = [&](uint32_t a, uint32_t b)
                {
                    return Len3(Sub3(c.CellDirs[a], ri)) < Len3(Sub3(c.CellDirs[b], ri));
                };

                std::partial_sort(candidates.begin(), candidates.begin() + 3, candidates.end(), nearer);
                const size_t base = static_cast<size_t>(i) * 4u;
                idx[base + 0u] = parent;
                idx[base + 1u] = candidates[0];
                idx[base + 2u] = candidates[1];
                idx[base + 3u] = candidates[2];

                for (size_t s = 0; s < 4u; ++s)
                {
                    w[base + s] = k_MgProlongWeights[s];
                }
            }

            // The transpose as CSR on the coarse level: each coarse cell lists the (fine cell, slot) pairs that name it
            std::vector<uint32_t>& start = data.RestrictStart[static_cast<size_t>(level + 1)];
            std::vector<uint32_t>& list = data.RestrictList[static_cast<size_t>(level + 1)];
            start.assign(static_cast<size_t>(c.CellCount) + 1u, 0u);

            for (const uint32_t coarse : idx)
            {
                ++start[static_cast<size_t>(coarse) + 1u];
            }

            for (size_t j = 1; j < start.size(); ++j)
            {
                start[j] += start[j - 1u];
            }

            std::vector<uint32_t> fill(start.begin(), start.end() - 1);
            list.resize(idx.size() * 2u);

            for (size_t e = 0; e < idx.size(); ++e)
            {
                const uint32_t at = fill[idx[e]]++;
                list[static_cast<size_t>(at) * 2u] = static_cast<uint32_t>(e / 4u);
                list[static_cast<size_t>(at) * 2u + 1u] = static_cast<uint32_t>(e % 4u);
            }
        }

        BuildGalerkinPatterns(fine, data);
        return data;
    }


    namespace
    {
    void BuildGalerkinPatterns(const SphereMeshData& fine, MultigridData& data)
    {
        data.GalRowStart.resize(static_cast<size_t>(data.LevelCount));
        data.GalCols.resize(static_cast<size_t>(data.LevelCount));

        // Rows are stored with the diagonal first, then the other columns in ascending order
        const auto appendRow = [](uint32_t row, std::vector<uint32_t>& cols_scratch, std::vector<uint32_t>& out_cols)
        {
            std::sort(cols_scratch.begin(), cols_scratch.end());
            cols_scratch.erase(std::unique(cols_scratch.begin(), cols_scratch.end()), cols_scratch.end());
            std::erase(cols_scratch, row);
            out_cols.push_back(row);
            out_cols.insert(out_cols.end(), cols_scratch.begin(), cols_scratch.end());
        };

        // Level 0: the operator couples a cell to its neighbours and theirs (gradients of the neighbours enter the
        // edge tractions)
        {
            std::vector<uint32_t>& start = data.GalRowStart[0];
            std::vector<uint32_t>& cols = data.GalCols[0];
            start.assign(static_cast<size_t>(fine.CellCount) + 1u, 0u);
            std::vector<uint32_t> scratch;
            std::vector<uint32_t> ring;

            for (int32_t cell = 0; cell < fine.CellCount; ++cell)
            {
                scratch.clear();
                ring.clear();
                AppendCellNeighbours(fine, static_cast<uint32_t>(cell), ring);

                for (const uint32_t nb : ring)
                {
                    scratch.push_back(nb);
                    AppendCellNeighbours(fine, nb, scratch);
                }

                appendRow(static_cast<uint32_t>(cell), scratch, cols);
                start[static_cast<size_t>(cell) + 1u] = static_cast<uint32_t>(cols.size());
            }
        }

        // A_k P for each level k but the coarsest: row a has the coarse cells P names for every column of row a of A_k.
        // GalApCS fills it; GalRapCS reads it.
        data.ApRowStart.resize(static_cast<size_t>(data.LevelCount));
        data.ApCols.resize(static_cast<size_t>(data.LevelCount));

        // Level k + 1: row I of R A_k P has the columns P names for every column of A_k in the rows R gathers into I
        for (int32_t level = 0; level + 1 < data.LevelCount; ++level)
        {
            {
                const std::vector<uint32_t>& rowStart = data.GalRowStart[static_cast<size_t>(level)];
                const std::vector<uint32_t>& rowCols = data.GalCols[static_cast<size_t>(level)];
                const std::vector<uint32_t>& targets = data.ProlongIdx[static_cast<size_t>(level)];
                std::vector<uint32_t>& apStart = data.ApRowStart[static_cast<size_t>(level)];
                std::vector<uint32_t>& apCols = data.ApCols[static_cast<size_t>(level)];
                const size_t fineCells = rowStart.size() - 1u;
                apStart.assign(fineCells + 1u, 0u);
                std::vector<uint32_t> apScratch;

                for (size_t a = 0; a < fineCells; ++a)
                {
                    apScratch.clear();

                    for (uint32_t s = rowStart[a]; s < rowStart[a + 1u]; ++s)
                    {
                        const size_t b = rowCols[s];
                        apScratch.insert(apScratch.end(), targets.begin() + static_cast<std::ptrdiff_t>(b * 4u),
                                         targets.begin() + static_cast<std::ptrdiff_t>(b * 4u + 4u));
                    }

                    std::sort(apScratch.begin(), apScratch.end());
                    apScratch.erase(std::unique(apScratch.begin(), apScratch.end()), apScratch.end());
                    apCols.insert(apCols.end(), apScratch.begin(), apScratch.end());
                    apStart[a + 1u] = static_cast<uint32_t>(apCols.size());
                }
            }

            const std::vector<uint32_t>& fineStart = data.GalRowStart[static_cast<size_t>(level)];
            const std::vector<uint32_t>& fineCols = data.GalCols[static_cast<size_t>(level)];
            const std::vector<uint32_t>& prolong = data.ProlongIdx[static_cast<size_t>(level)];
            const std::vector<uint32_t>& rStart = data.RestrictStart[static_cast<size_t>(level + 1)];
            const std::vector<uint32_t>& rList = data.RestrictList[static_cast<size_t>(level + 1)];
            std::vector<uint32_t>& start = data.GalRowStart[static_cast<size_t>(level + 1)];
            std::vector<uint32_t>& cols = data.GalCols[static_cast<size_t>(level + 1)];
            const size_t coarseCells = rStart.size() - 1u;
            start.assign(coarseCells + 1u, 0u);
            std::vector<uint32_t> scratch;

            for (size_t row = 0; row < coarseCells; ++row)
            {
                scratch.clear();

                for (uint32_t e = rStart[row]; e < rStart[row + 1u]; ++e)
                {
                    const uint32_t a = rList[static_cast<size_t>(e) * 2u];

                    for (uint32_t s = fineStart[a]; s < fineStart[static_cast<size_t>(a) + 1u]; ++s)
                    {
                        const size_t b = fineCols[s];
                        scratch.insert(scratch.end(), prolong.begin() + static_cast<std::ptrdiff_t>(b * 4u),
                                       prolong.begin() + static_cast<std::ptrdiff_t>(b * 4u + 4u));
                    }
                }

                appendRow(static_cast<uint32_t>(row), scratch, cols);
                start[row + 1u] = static_cast<uint32_t>(cols.size());
            }
        }

        // Level 0 probe colours: two cells may share a colour only if no row holds both (greedy, in cell order)
        const std::vector<uint32_t>& start0 = data.GalRowStart[0];
        const std::vector<uint32_t>& cols0 = data.GalCols[0];
        data.Colour.assign(static_cast<size_t>(fine.CellCount), k_GalMaxColours);
        data.ColourCount = 0u;
        std::array<uint32_t, k_GalMaxColours> stamp{};
        uint32_t stampValue = 0u;

        for (int32_t cell = 0; cell < fine.CellCount; ++cell)
        {
            ++stampValue;

            for (uint32_t s = start0[static_cast<size_t>(cell)]; s < start0[static_cast<size_t>(cell) + 1u]; ++s)
            {
                const uint32_t j = cols0[s];

                for (uint32_t t = start0[j]; t < start0[static_cast<size_t>(j) + 1u]; ++t)
                {
                    const uint32_t used = data.Colour[cols0[t]];

                    if (used < k_GalMaxColours)
                    {
                        stamp[used] = stampValue;
                    }
                }
            }

            uint32_t colour = 0u;

            while (colour < k_GalMaxColours && stamp[colour] == stampValue)
            {
                ++colour;
            }

            data.Colour[static_cast<size_t>(cell)] = colour;
            data.ColourCount = std::max(data.ColourCount, colour + 1u);
        }
    }

    void AppendCellNeighbours(const SphereMeshData& mesh, uint32_t cell, std::vector<uint32_t>& out)
    {
        for (size_t k = 0; k < 4u; ++k)
        {
            const uint32_t edge = mesh.CellEdges[static_cast<size_t>(cell) * 4u + k] & ~k_EdgeSignMask;
            const uint32_t a = mesh.EdgeCells[static_cast<size_t>(edge) * 2u];
            const uint32_t b = mesh.EdgeCells[static_cast<size_t>(edge) * 2u + 1u];
            out.push_back((a == cell) ? b : a);
        }
    }

    }
}
