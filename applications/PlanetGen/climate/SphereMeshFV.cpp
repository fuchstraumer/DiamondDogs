#include "SphereMeshFV.hpp"
#include "ClimateTypes.hpp"
#include "geo/Healpix.hpp"
#include "math/MathDouble.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <numbers>
#include <span>
#include <utility>
#include <vector>

namespace planet::climate
{
namespace
{
    double GeodesicM(const math::Double3& a, const math::Double3& b, double radius_m) noexcept;
    double TriangleArea2(const math::Double3& a, const math::Double3& b, const math::Double3& c) noexcept;
    double AngleCot(const math::Double3& corner, const math::Double3& p1, const math::Double3& p2) noexcept;
    void AddSymmetricEdge(std::vector<std::array<int32_t, 8>>& nbrs,
                          std::vector<std::array<double, 8>>& weights,
                          std::vector<int32_t>& counts,
                          int32_t u,
                          int32_t v,
                          double w);
    void AddDirectedEdge(std::vector<std::array<int32_t, 8>>& nbrs,
                         std::vector<std::array<double, 8>>& weights,
                         std::vector<int32_t>& counts,
                         int32_t a,
                         int32_t b,
                         double weight);
    void AddTriangle(std::span<const math::Double3> dirs,
                     std::vector<double>& area_unit,
                     std::vector<std::array<int32_t, 8>>& nbrs,
                     std::vector<std::array<double, 8>>& weights,
                     std::vector<int32_t>& counts,
                     int32_t a,
                     int32_t b,
                     int32_t c);
}

ClimateResult<SphereMeshFV> BuildSphereMeshFV(uint32_t order, double radius_km)
{
    if (order > 10u || !std::isfinite(radius_km) || radius_km <= 0.0)
    {
        return std::unexpected(ClimateError::InvalidArguments);
    }

    const int32_t nside = 1 << static_cast<int32_t>(order);
    const int32_t cellCount = static_cast<int32_t>(geo::HealpixPixelCount(order));
    const double radiusM = radius_km * 1000.0;
    const double sphereAreaM2 = 4.0 * std::numbers::pi * radiusM * radiusM;
    const double cellAreaM2 = sphereAreaM2 / static_cast<double>(cellCount);
    const double invCellAreaM2 = 1.0 / cellAreaM2;
    const double dxM = std::sqrt(cellAreaM2);
    const size_t n = static_cast<size_t>(cellCount);

    SphereMeshFV mesh{};
    mesh.Order = order;
    mesh.Nside = nside;
    mesh.CellCount = cellCount;
    mesh.RadiusM = radiusM;
    mesh.CellAreaM2 = cellAreaM2;
    mesh.DxM = dxM;

    mesh.DirX.resize(n);
    mesh.DirY.resize(n);
    mesh.DirZ.resize(n);
    mesh.SinLat.resize(n);
    mesh.CosLat.resize(n);
    mesh.EastX.resize(n);
    mesh.EastY.resize(n);
    mesh.EastZ.resize(n);
    mesh.NorthX.resize(n);
    mesh.NorthY.resize(n);
    mesh.NorthZ.resize(n);
    mesh.RingIndex.resize(n);

    for (int32_t e = 0; e < 4; ++e)
    {
        mesh.EdgeNbr[static_cast<size_t>(e)].resize(n);
        mesh.EdgeLenM[static_cast<size_t>(e)].resize(n);
        mesh.EdgeDistM[static_cast<size_t>(e)].resize(n);
        mesh.EdgeGeom[static_cast<size_t>(e)].resize(n);
        mesh.EdgeNormX[static_cast<size_t>(e)].resize(n);
        mesh.EdgeNormY[static_cast<size_t>(e)].resize(n);
        mesh.EdgeNormZ[static_cast<size_t>(e)].resize(n);
    }

    for (int32_t e = 0; e < 8; ++e)
    {
        mesh.LapNbr[static_cast<size_t>(e)].assign(n, 0);
        mesh.LapGeom[static_cast<size_t>(e)].assign(n, 0.0f);
    }

    std::vector<math::Double3> cellDirs(n);
    geo::HealpixPixelCenters(order, cellDirs);

    const math::DoubleVector zero = math::DoubleVector::Zero();
    const math::DoubleVector one = math::DoubleVector::Replicate(1.0);
    const math::DoubleVector minusOne = math::DoubleVector::Replicate(-1.0);
    const math::DoubleVector poleLen = math::DoubleVector::Replicate(1e-12);

    // a sphere has a multiple of 4 cells: no tail
    for (size_t idx = 0; idx < n; idx += 4u)
    {
        const math::DoubleVector3x4 dir = math::DoubleVector3x4::Load4Contiguous(&cellDirs[idx]);
        const math::DoubleVector sinLat = one.Min(minusOne.Max(dir.z));
        const math::DoubleVector cosLat = (-sinLat).MultiplyAdd(sinLat, one).Max(zero).Sqrt();

        const math::DoubleVector3x4 flatEast{ -dir.y, dir.x, zero };
        const math::DoubleVector eastLen = flatEast.Length();
        const math::VectorMaskD offPole = eastLen.CompareGreater(poleLen);
        const math::DoubleVector3x4 east{ math::Select(offPole, one, flatEast.x / eastLen),
                                          math::Select(offPole, zero, flatEast.y / eastLen),
                                          math::Select(offPole, zero, flatEast.z / eastLen) };

        const math::DoubleVector3x4 up = dir.Cross(east);
        const math::DoubleVector upLen = up.Length();
        const math::VectorMaskD degenerate = upLen.CompareEqual(zero);
        const math::DoubleVector3x4 north{ math::Select(degenerate, up.x / upLen, zero),
                                           math::Select(degenerate, up.y / upLen, zero),
                                           math::Select(degenerate, up.z / upLen, zero) };

        dir.x.StoreFloat(&mesh.DirX[idx]);
        dir.y.StoreFloat(&mesh.DirY[idx]);
        dir.z.StoreFloat(&mesh.DirZ[idx]);
        sinLat.StoreFloat(&mesh.SinLat[idx]);
        cosLat.StoreFloat(&mesh.CosLat[idx]);
        east.x.StoreFloat(&mesh.EastX[idx]);
        east.y.StoreFloat(&mesh.EastY[idx]);
        east.z.StoreFloat(&mesh.EastZ[idx]);
        north.x.StoreFloat(&mesh.NorthX[idx]);
        north.y.StoreFloat(&mesh.NorthY[idx]);
        north.z.StoreFloat(&mesh.NorthZ[idx]);
    }

    // Cardinal directions in geo::HealpixNeighbors8: 0 = W(-x), 2 = N(+y), 4 = E(+x), 6 = S(-y).
    // Exact pixel corners in face coordinates (x, y) / Nside:
    //   0 = SW (ix, iy), 1 = NW (ix, iy + 1), 2 = NE (ix + 1, iy + 1), 3 = SE (ix + 1, iy).
    constexpr std::array<int32_t, 4> k_CardinalIdx{ 0, 2, 4, 6 };
    constexpr std::array<int32_t, 4> k_CornerDiag{ 1, 3, 5, 7 };
    constexpr std::array<std::array<int32_t, 2>, 4> k_CornerCards
    {
        std::array<int32_t, 2>{ 0, 2 },
        std::array<int32_t, 2>{ 2, 4 },
        std::array<int32_t, 2>{ 4, 6 },
        std::array<int32_t, 2>{ 6, 0 },
    };
    constexpr std::array<std::array<int32_t, 2>, 4> k_EdgeCornerPair
    {
        std::array<int32_t, 2>{ 0, 1 },
        std::array<int32_t, 2>{ 1, 2 },
        std::array<int32_t, 2>{ 2, 3 },
        std::array<int32_t, 2>{ 3, 0 },
    };
    const uint32_t lastInFace = static_cast<uint32_t>(nside - 1);
    const size_t cornerStride = static_cast<size_t>(nside) + 1u;
    std::vector<math::Double3> faceCorners(cornerStride * cornerStride);

    // HEALPix iso-latitude rings, north to south; all centres of a ring have the same z
    mesh.RingCount = 4 * nside - 1;
    mesh.RingSinLat.resize(static_cast<size_t>(mesh.RingCount));
    mesh.RingCellCount.assign(static_cast<size_t>(mesh.RingCount), 0);
    std::vector<double> ringZ(static_cast<size_t>(mesh.RingCount));

    std::vector<double> femAreaUnit(n, 0.0);
    std::vector<std::array<int32_t, 8>> femNbrs(n);
    std::vector<std::array<double, 8>> femWeights(n);
    std::vector<int32_t> femCounts(n, 0);

    for (int32_t i = 0; i < cellCount; ++i)
    {
        const std::array<int64_t, 8> n8 = geo::HealpixNeighbors8(static_cast<uint64_t>(i), order);
        const geo::HealpixFacePixel pix = geo::HealpixToFacePixel(static_cast<uint64_t>(i), order);
        const size_t idx = static_cast<size_t>(i);
        const math::Double3 rI = cellDirs[idx];

        const int32_t southRing = 2 + static_cast<int32_t>(pix.Face / 4u);
        const int32_t ring = southRing * nside - static_cast<int32_t>(pix.X + pix.Y) - 2;
        mesh.RingIndex[idx] = ring;
        ++mesh.RingCellCount[static_cast<size_t>(ring)];
        ringZ[static_cast<size_t>(ring)] = rI.z;

        // the cells of a face follow each other in the nested scheme
        if ((i & (nside * nside - 1)) == 0)
        {
            geo::HealpixFaceCorners(pix.Face, order, faceCorners);
        }

        const size_t south = static_cast<size_t>(pix.Y) * cornerStride + pix.X;
        const size_t north = south + cornerStride;
        const std::array<math::Double3, 4> corners
        {
            faceCorners[south],
            faceCorners[north],
            faceCorners[north + 1u],
            faceCorners[south + 1u],
        };

        for (int32_t e = 0; e < 4; ++e)
        {
            const size_t eIdx = static_cast<size_t>(e);
            const int32_t nb = static_cast<int32_t>(n8[static_cast<size_t>(k_CardinalIdx[eIdx])]);

            if (nb < 0 || nb >= cellCount)
            {
                return std::unexpected(ClimateError::InvalidMesh);
            }

            // An edge inside a face has the same bits from both cells: the west or south cell computes it.
            if ((e == 0 && pix.X > 0u) || (e == 3 && pix.Y > 0u))
            {
                mesh.EdgeNbr[eIdx][idx] = nb;
                continue;
            }

            const math::Double3 rNb = cellDirs[static_cast<size_t>(nb)];
            const math::Double3 v0 = corners[static_cast<size_t>(k_EdgeCornerPair[eIdx][0])];
            const math::Double3 v1 = corners[static_cast<size_t>(k_EdgeCornerPair[eIdx][1])];
            const double edgeLenM = GeodesicM(v0, v1, radiusM);
            const double edgeDistM = std::max(GeodesicM(rI, rNb, radiusM), 1e-6);

            const math::Double3 edgeMid = (v0 + v1).Normalized();
            const math::Double3 edgeNormal = (v1 - v0).Cross(edgeMid).Normalized();
            const math::Double3 centerStep = rNb - rI;
            const math::Double3 centerTan = (centerStep - edgeMid * centerStep.Dot(edgeMid)).Normalized();
            const double normDot = edgeNormal.Dot(centerTan);
            const math::Double3 outwardNorm = (normDot >= 0.0) ? edgeNormal : (edgeNormal * -1.0);
            const double orthoFactor = std::clamp(std::abs(normDot), 0.1, 1.0);
            const double edgeGeom = (edgeLenM * orthoFactor) / edgeDistM * invCellAreaM2;

            mesh.EdgeNbr[eIdx][idx] = nb;
            mesh.EdgeLenM[eIdx][idx] = static_cast<float>(edgeLenM);
            mesh.EdgeDistM[eIdx][idx] = static_cast<float>(edgeDistM);
            mesh.EdgeGeom[eIdx][idx] = static_cast<float>(edgeGeom);
            mesh.EdgeNormX[eIdx][idx] = static_cast<float>(outwardNorm.x);
            mesh.EdgeNormY[eIdx][idx] = static_cast<float>(outwardNorm.y);
            mesh.EdgeNormZ[eIdx][idx] = static_cast<float>(outwardNorm.z);

            if ((e == 2 && pix.X < lastInFace) || (e == 1 && pix.Y < lastInFace))
            {
                const size_t mirror = eIdx ^ 2u;
                const size_t other = static_cast<size_t>(nb);
                mesh.EdgeLenM[mirror][other] = mesh.EdgeLenM[eIdx][idx];
                mesh.EdgeDistM[mirror][other] = mesh.EdgeDistM[eIdx][idx];
                mesh.EdgeGeom[mirror][other] = mesh.EdgeGeom[eIdx][idx];
                mesh.EdgeNormX[mirror][other] = -mesh.EdgeNormX[eIdx][idx];
                mesh.EdgeNormY[mirror][other] = -mesh.EdgeNormY[eIdx][idx];
                mesh.EdgeNormZ[mirror][other] = -mesh.EdgeNormZ[eIdx][idx];
            }
        }

        // Visit each dual corner (3-way or 4-way cell face) exactly once via its minimum cell index.
        for (int32_t c = 0; c < 4; ++c)
        {
            const size_t cIdx = static_cast<size_t>(c);
            const int32_t c0 = static_cast<int32_t>(n8[static_cast<size_t>(k_CornerCards[cIdx][0])]);
            const int32_t c1 = static_cast<int32_t>(n8[static_cast<size_t>(k_CornerCards[cIdx][1])]);
            const int32_t d0 = static_cast<int32_t>(n8[static_cast<size_t>(k_CornerDiag[cIdx])]);

            if (c0 < i || c1 < i || (d0 >= 0 && d0 < i))
            {
                continue;
            }

            if (d0 < 0)
            {
                AddTriangle(cellDirs, femAreaUnit, femNbrs, femWeights, femCounts, i, c0, c1);
            }
            else
            {
                // Split the 4-cell dual quad along its shorter diagonal (Delaunay criterion).
                const math::Double3 p0 = cellDirs[static_cast<size_t>(i)];
                const math::Double3 p1 = cellDirs[static_cast<size_t>(c0)];
                const math::Double3 p2 = cellDirs[static_cast<size_t>(d0)];
                const math::Double3 p3 = cellDirs[static_cast<size_t>(c1)];
                const double diag02Sq = (p0 - p2).LengthSquared();
                const double diag13Sq = (p1 - p3).LengthSquared();

                if (diag02Sq <= diag13Sq)
                {
                    AddTriangle(cellDirs, femAreaUnit, femNbrs, femWeights, femCounts, i, c0, d0);
                    AddTriangle(cellDirs, femAreaUnit, femNbrs, femWeights, femCounts, i, d0, c1);
                }
                else
                {
                    AddTriangle(cellDirs, femAreaUnit, femNbrs, femWeights, femCounts, i, c0, c1);
                    AddTriangle(cellDirs, femAreaUnit, femNbrs, femWeights, femCounts, c0, d0, c1);
                }
            }
        }
    }

    for (int32_t i = 0; i < cellCount; ++i)
    {
        const size_t idx = static_cast<size_t>(i);
        const double invFemAreaM2 = 1.0 / (std::max(femAreaUnit[idx], 1e-18) * radiusM * radiusM);
        const int32_t cnt = femCounts[idx];

        for (int32_t k = 0; k < 8; ++k)
        {
            const size_t kIdx = static_cast<size_t>(k);

            if (k < cnt)
            {
                mesh.LapNbr[kIdx][idx] = femNbrs[idx][kIdx];
                mesh.LapGeom[kIdx][idx] = static_cast<float>(femWeights[idx][kIdx] * invFemAreaM2);
            }
            else
            {
                mesh.LapNbr[kIdx][idx] = i;
                mesh.LapGeom[kIdx][idx] = 0.0f;
            }
        }
    }

    for (size_t ring = 0; ring < mesh.RingSinLat.size(); ++ring)
    {
        double sum = 0.0;

        // repeated adds, not count * z: they round in another way
        for (int32_t k = 0; k < mesh.RingCellCount[ring]; ++k)
        {
            sum += ringZ[ring];
        }

        mesh.RingSinLat[ring] = static_cast<float>(sum / static_cast<double>(mesh.RingCellCount[ring]));
    }

    return mesh;
}

ClimateResult<std::vector<SphereMeshFV>> BuildSphereMeshHierarchy(uint32_t fine_order,
                                                                  uint32_t coarsest_order,
                                                                  double radius_km)
{
    if (coarsest_order > fine_order || fine_order > 10u)
    {
        return std::unexpected(ClimateError::InvalidArguments);
    }

    const uint32_t levelCount = fine_order - coarsest_order + 1u;
    std::vector<SphereMeshFV> levels;
    levels.reserve(static_cast<size_t>(levelCount));

    for (uint32_t offset = 0u; offset < levelCount; ++offset)
    {
        const uint32_t order = fine_order - offset;
        ClimateResult<SphereMeshFV> mesh = BuildSphereMeshFV(order, radius_km);

        if (!mesh.has_value())
        {
            return std::unexpected(mesh.error());
        }

        levels.push_back(std::move(*mesh));
    }

    return levels;
}

namespace
{
    double GeodesicM(const math::Double3& a, const math::Double3& b, double radius_m) noexcept
    {
        const double d = std::clamp(a.Dot(b), -1.0, 1.0);
        return radius_m * std::acos(d);
    }

    double TriangleArea2(const math::Double3& a, const math::Double3& b, const math::Double3& c) noexcept
    {
        return (b - a).Cross(c - a).Length();
    }

    double AngleCot(const math::Double3& corner, const math::Double3& p1, const math::Double3& p2) noexcept
    {
        const math::Double3 u = p1 - corner;
        const math::Double3 v = p2 - corner;
        const double sinMag = u.Cross(v).Length();

        if (sinMag <= 1e-18)
        {
            return 0.0;
        }

        return u.Dot(v) / sinMag;
    }

    void AddDirectedEdge(std::vector<std::array<int32_t, 8>>& nbrs,
                         std::vector<std::array<double, 8>>& weights,
                         std::vector<int32_t>& counts,
                         int32_t a,
                         int32_t b,
                         double weight)
    {
        const size_t sa = static_cast<size_t>(a);
        const int32_t cnt = counts[sa];

        for (int32_t k = 0; k < cnt; ++k)
        {
            if (nbrs[sa][static_cast<size_t>(k)] == b)
            {
                weights[sa][static_cast<size_t>(k)] += weight;
                return;
            }
        }

        if (cnt < 8)
        {
            nbrs[sa][static_cast<size_t>(cnt)] = b;
            weights[sa][static_cast<size_t>(cnt)] = weight;
            counts[sa] = cnt + 1;
        }
    }

    void AddSymmetricEdge(std::vector<std::array<int32_t, 8>>& nbrs,
                          std::vector<std::array<double, 8>>& weights,
                          std::vector<int32_t>& counts,
                          int32_t u,
                          int32_t v,
                          double w)
    {
        AddDirectedEdge(nbrs, weights, counts, u, v, w);
        AddDirectedEdge(nbrs, weights, counts, v, u, w);
    }

    void AddTriangle(std::span<const math::Double3> dirs,
                     std::vector<double>& area_unit,
                     std::vector<std::array<int32_t, 8>>& nbrs,
                     std::vector<std::array<double, 8>>& weights,
                     std::vector<int32_t>& counts,
                     int32_t a,
                     int32_t b,
                     int32_t c)
    {
        const math::Double3 pa = dirs[static_cast<size_t>(a)];
        const math::Double3 pb = dirs[static_cast<size_t>(b)];
        const math::Double3 pc = dirs[static_cast<size_t>(c)];
        const double areaThird = (0.5 * TriangleArea2(pa, pb, pc)) / 3.0;
        area_unit[static_cast<size_t>(a)] += areaThird;
        area_unit[static_cast<size_t>(b)] += areaThird;
        area_unit[static_cast<size_t>(c)] += areaThird;

        AddSymmetricEdge(nbrs, weights, counts, b, c, 0.5 * AngleCot(pa, pb, pc));
        AddSymmetricEdge(nbrs, weights, counts, a, c, 0.5 * AngleCot(pb, pa, pc));
        AddSymmetricEdge(nbrs, weights, counts, a, b, 0.5 * AngleCot(pc, pa, pb));
    }
}
}
