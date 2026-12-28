#include "geo/Healpix.hpp"
#include "math/MathBits.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <utility>
#include <vector>

// Gorski et al. 2005, "HEALPix: a Framework for High Resolution Discretization and Fast Analysis of Data Distributed on
// the Sphere", ApJ 622:759, and the continuous face map of Calabretta and Roukema 2007, MNRAS 381:865, as in the
// HEALPix C++ library (healpix_base, GPL-2.0; the algorithm is theirs, this is our transcription). Our changes: unit
// vectors in and out, 64-bit nested indices, and sin(theta) taken from the face coordinates near the poles, so that
// positions stay accurate to under a millimetre on an Earth-sized body.
namespace geo
{
    namespace
    {
        using Doubles = math::Batch<double, math::k_DoubleLanes>;
        using Ints = Doubles::Index;

        // the ring number of each face's south corner, and its longitude in eighths of a turn, both at Nside = 1
        constexpr std::array<int32_t, 12> k_FaceSouthRing{ 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4 };
        constexpr std::array<int32_t, 12> k_FaceLongitude{ 1, 3, 5, 7, 0, 2, 4, 6, 1, 3, 5, 7 };
        constexpr std::array<int32_t, 8> k_NeighborDeltaX{ -1, -1, 0, 1, 1, 1, 0, -1 };
        constexpr std::array<int32_t, 8> k_NeighborDeltaY{ 0, 1, 1, 1, 0, -1, -1, -1 };
        constexpr std::array<std::array<int32_t, 12>, 9> k_AdjacentBaseFace
        {{
            { 8, 9, 10, 11, -1, -1, -1, -1, 10, 11, 8, 9 },
            { 5, 6, 7, 4, 8, 9, 10, 11, 9, 10, 11, 8 },
            { -1, -1, -1, -1, 5, 6, 7, 4, -1, -1, -1, -1 },
            { 4, 5, 6, 7, 11, 8, 9, 10, 11, 8, 9, 10 },
            { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 },
            { 1, 2, 3, 0, 0, 1, 2, 3, 5, 6, 7, 4 },
            { -1, -1, -1, -1, 7, 4, 5, 6, -1, -1, -1, -1 },
            { 3, 0, 1, 2, 3, 0, 1, 2, 4, 5, 6, 7 },
            { 2, 3, 0, 1, -1, -1, -1, -1, 0, 1, 2, 3 },
        }};
        // bit 0 = flip x, bit 1 = flip y, bit 2 = swap x and y (applied in that order)
        constexpr std::array<std::array<int32_t, 3>, 9> k_SeamTransformMask
        {{
            { 0, 0, 3 },
            { 0, 0, 6 },
            { 0, 0, 0 },
            { 0, 0, 5 },
            { 0, 0, 0 },
            { 5, 0, 0 },
            { 0, 0, 0 },
            { 6, 0, 0 },
            { 3, 0, 0 },
        }};

        // The equatorial belt of one order. A point there has z and sin(theta) from its ring only, and its
        // longitude from a whole number of 1 / Nside eighths of a turn
        struct BeltTables
        {
            // ring r, from Nside to 3 Nside (index r - Nside)
            std::vector<double> Z;
            std::vector<double> SinTheta;
            // eighths e, from 0 to 8 Nside - 1
            std::vector<double> CosPhi;
            std::vector<double> SinPhi;
        };

        [[nodiscard]] BeltTables MakeBeltTables(int64_t nside);
        [[nodiscard]] math::Double3 BeltDirection(const BeltTables& tables,
                                                  int64_t nside,
                                                  int64_t ring,
                                                  int64_t eighths) noexcept;
        // HealpixFaceToDirection in lanes, with the values of k_FaceSouthRing and k_FaceLongitude for each face.
        [[nodiscard]] HealpixDirections DirectionsOnFaces(Doubles south_ring,
                                                          Doubles longitude,
                                                          Doubles x,
                                                          Doubles y) noexcept;
        [[nodiscard]] double Fraction(double value) noexcept;
    }

    HealpixFacePixel HealpixToFacePixel(uint64_t index, uint32_t order) noexcept
    {
        const uint64_t inFace = index & ((uint64_t{ 1 } << (2u * order)) - 1ull);
        return HealpixFacePixel
        {
            .Face = static_cast<uint32_t>(index >> (2u * order)),
            .X = math::CompactBits(inFace),
            .Y = math::CompactBits(inFace >> 1u),
        };
    }

    uint64_t HealpixFromFacePixel(const HealpixFacePixel& pixel, uint32_t order) noexcept
    {
        const uint64_t inFace = math::SpreadBits(pixel.X) | (math::SpreadBits(pixel.Y) << 1u);
        return (uint64_t{ pixel.Face } << (2u * order)) + inFace;
    }

    math::Double3 HealpixFaceToDirection(const HealpixFacePoint& point) noexcept
    {
        const double ringFromNorth = static_cast<double>(k_FaceSouthRing[point.Face]) - point.X - point.Y;
        double ringWidth = 1.0;
        double z = 0.0;
        double sinTheta = 0.0;

        if (ringFromNorth < 1.0 || ringFromNorth > 3.0)
        {
            // a polar cap: ringWidth is the distance from the pole in rings; 1 - |z| = ringWidth^2 / 3 exactly, so
            // sin(theta) comes from ringWidth and not from 1 - z^2, which loses digits near the pole
            ringWidth = (ringFromNorth < 1.0) ? ringFromNorth : 4.0 - ringFromNorth;
            const double fromPole = ringWidth * ringWidth / 3.0;
            z = (ringFromNorth < 1.0) ? 1.0 - fromPole : fromPole - 1.0;
            sinTheta = ringWidth * std::sqrt((2.0 - fromPole) / 3.0);
        }
        else
        {
            z = (2.0 - ringFromNorth) * (2.0 / 3.0);
            sinTheta = std::sqrt((1.0 - z) * (1.0 + z));
        }

        double eighths = static_cast<double>(k_FaceLongitude[point.Face]) * ringWidth + point.X - point.Y;

        if (eighths < 0.0)
        {
            eighths += 8.0;
        }

        if (eighths >= 8.0)
        {
            eighths -= 8.0;
        }

        const double phi = (ringWidth < 1e-15) ? 0.0 : (0.25 * std::numbers::pi) * eighths / ringWidth;
        return math::Double3(sinTheta * std::cos(phi), sinTheta * std::sin(phi), z);
    }

    HealpixDirections HealpixFaceToDirection(math::Batch<int32_t, 4> faces,
                                             math::Batch<double, 4> x,
                                             math::Batch<double, 4> y) noexcept
    {
        const Doubles southRing = Doubles::FromInt(Ints::Gather(k_FaceSouthRing.data(), faces));
        const Doubles longitude = Doubles::FromInt(Ints::Gather(k_FaceLongitude.data(), faces));
        return DirectionsOnFaces(southRing, longitude, x, y);
    }

    math::DoubleVector3x4 HealpixFaceToDirection4(const std::array<uint32_t, 4>& faces,
                                                  math::DoubleVector x,
                                                  math::DoubleVector y) noexcept
    {
        // One lookup per lane: callers have just stored the faces one by one, and a load of all four at once would
        // stall on those stores.
        const auto lookUp = [&faces](const std::array<int32_t, 12>& table)
        {
            return Doubles{ static_cast<double>(table[faces[0]]), static_cast<double>(table[faces[1]]),
                            static_cast<double>(table[faces[2]]), static_cast<double>(table[faces[3]]) };
        };

        const HealpixDirections directions =
            DirectionsOnFaces(lookUp(k_FaceSouthRing), lookUp(k_FaceLongitude), Doubles{ x }, Doubles{ y });
        return math::DoubleVector3x4{ directions.X.ToVector(), directions.Y.ToVector(), directions.Z.ToVector() };
    }

    HealpixFacePoint HealpixDirectionToFace(const math::Double3& direction) noexcept
    {
        const double length = direction.Length();
        const double z = direction.z / length;
        const double absZ = std::abs(z);
        double phi = std::atan2(direction.y, direction.x);

        if (phi < 0.0)
        {
            phi += 2.0 * std::numbers::pi;
        }

        // tt is the longitude in quarter turns, in [0, 4)
        const double tt = std::clamp(phi / (0.5 * std::numbers::pi), 0.0, std::nextafter(4.0, 0.0));

        if (absZ <= 2.0 / 3.0)
        {
            // the equatorial belt: the diagonal coordinates run along the face edges
            const double alongP = 0.5 + tt - (0.75 * z);
            const double alongM = 0.5 + tt + (0.75 * z);
            const int32_t faceP = static_cast<int32_t>(std::floor(alongP));
            const int32_t faceM = static_cast<int32_t>(std::floor(alongM));
            int32_t face = 0;

            if (faceP == faceM)
            {
                face = faceP | 4;
            }
            else if (faceP < faceM)
            {
                face = faceP;
            }
            else
            {
                face = faceM + 8;
            }

            return HealpixFacePoint
            {
                .Face = static_cast<uint32_t>(face),
                .X = Fraction(alongM),
                .Y = 1.0 - Fraction(alongP),
            };
        }

        // a polar cap: the distance from the pole is sqrt(3 (1 - |z|)) = sqrt(3 sin^2(theta) / (1 + |z|)), and the
        // second form keeps its digits near the pole
        const double sinThetaSquared = ((direction.x * direction.x) + (direction.y * direction.y)) / (length * length);
        const double fromPole = std::min(std::sqrt(3.0 * sinThetaSquared / (1.0 + absZ)), 1.0);
        const int32_t quarter = std::min(static_cast<int32_t>(tt), 3);
        const double inQuarter = tt - static_cast<double>(quarter);
        const double alongP = inQuarter * fromPole;
        const double alongM = (1.0 - inQuarter) * fromPole;

        if (z >= 0.0)
        {
            return HealpixFacePoint{ .Face = static_cast<uint32_t>(quarter), .X = 1.0 - alongM, .Y = 1.0 - alongP };
        }

        return HealpixFacePoint{ .Face = static_cast<uint32_t>(quarter + 8), .X = alongP, .Y = alongM };
    }

    uint64_t HealpixNestedIndex(const math::Double3& direction, uint32_t order) noexcept
    {
        const HealpixFacePoint point = HealpixDirectionToFace(direction);
        const double nside = static_cast<double>(uint64_t{ 1 } << order);
        const uint32_t last = static_cast<uint32_t>((uint64_t{ 1 } << order) - 1u);
        const HealpixFacePixel pixel
        {
            .Face = point.Face,
            .X = std::min(static_cast<uint32_t>(point.X * nside), last),
            .Y = std::min(static_cast<uint32_t>(point.Y * nside), last),
        };
        return HealpixFromFacePixel(pixel, order);
    }

    math::Double3 HealpixPixelCenter(uint64_t index, uint32_t order) noexcept
    {
        const HealpixFacePixel pixel = HealpixToFacePixel(index, order);
        const double nside = static_cast<double>(uint64_t{ 1 } << order);
        const HealpixFacePoint point
        {
            .Face = pixel.Face,
            .X = (static_cast<double>(pixel.X) + 0.5) / nside,
            .Y = (static_cast<double>(pixel.Y) + 0.5) / nside,
        };
        return HealpixFaceToDirection(point);
    }

    void HealpixPixelCenters(uint32_t order, std::span<math::Double3> out) noexcept
    {
        const int64_t nside = int64_t{ 1 } << order;
        const uint64_t area = uint64_t{ 1 } << (2u * order);
        const double side = static_cast<double>(nside);
        const BeltTables tables = MakeBeltTables(nside);

        for (uint32_t face = 0u; face < k_HealpixFaceCount; ++face)
        {
            const uint64_t first = face * area;

            for (uint64_t inFace = 0u; inFace < area; ++inFace)
            {
                const int64_t x = math::CompactBits(inFace);
                const int64_t y = math::CompactBits(inFace >> 1u);
                const int64_t ring = (k_FaceSouthRing[face] * nside) - x - y - 1;

                if (ring > 3 * nside)
                {
                    // the south cap: written with its north twin
                    continue;
                }

                if (ring < nside)
                {
                    const math::Double3 north =
                        HealpixFaceToDirection({ face,
                                                 (static_cast<double>(x) + 0.5) / side,
                                                 (static_cast<double>(y) + 0.5) / side });
                    const HealpixFacePixel twin
                    {
                        .Face = face + 8u,
                        .X = static_cast<uint32_t>(nside - 1 - y),
                        .Y = static_cast<uint32_t>(nside - 1 - x),
                    };
                    // face + 8 at (1 - y, 1 - x) has the same ring width and longitude: only the sign of z differs
                    out[first + inFace] = north;
                    out[HealpixFromFacePixel(twin, order)] = math::Double3{ north.x, north.y, -north.z };
                    continue;
                }

                out[first + inFace] =
                    BeltDirection(tables, nside, ring, (k_FaceLongitude[face] * nside) + x - y);
            }
        }
    }

    void HealpixFaceCorners(uint32_t face, uint32_t order, std::span<math::Double3> out) noexcept
    {
        const int64_t nside = int64_t{ 1 } << order;
        const double side = static_cast<double>(nside);
        const BeltTables tables = MakeBeltTables(nside);
        size_t corner = 0u;

        for (int64_t y = 0; y <= nside; ++y)
        {
            for (int64_t x = 0; x <= nside; ++x)
            {
                const int64_t ring = (k_FaceSouthRing[face] * nside) - x - y;

                if (ring < nside || ring > 3 * nside)
                {
                    out[corner] = HealpixFaceToDirection(
                        { face, static_cast<double>(x) / side, static_cast<double>(y) / side });
                }
                else
                {
                    out[corner] = BeltDirection(tables, nside, ring, (k_FaceLongitude[face] * nside) + x - y);
                }

                ++corner;
            }
        }
    }

    std::array<int64_t, 8> HealpixNeighbors8(uint64_t index, uint32_t order) noexcept
    {
        // the even bits of a nested index are x, the odd bits y
        constexpr uint64_t k_EvenBits = 0x5555555555555555ull;
        constexpr uint64_t k_OddBits = 0xAAAAAAAAAAAAAAAAull;

        const uint64_t inFaceMask = (uint64_t{ 1 } << (2u * order)) - 1ull;
        const uint64_t x = index & inFaceMask & k_EvenBits;
        const uint64_t y = index & inFaceMask & k_OddBits;

        // inside a face, add and subtract 1 on one coordinate: the carry runs over the bits of the other one
        if (x != 0u && y != 0u && x != (inFaceMask & k_EvenBits) && y != (inFaceMask & k_OddBits))
        {
            const uint64_t base = index & ~inFaceMask;
            const uint64_t west = (x - 1u) & k_EvenBits;
            const uint64_t east = ((x | k_OddBits) + 1u) & k_EvenBits;
            const uint64_t south = (y - 1u) & k_OddBits;
            const uint64_t north = ((y | k_EvenBits) + 1u) & k_OddBits;

            return std::array<int64_t, 8>
            {
                static_cast<int64_t>(base | west | y),
                static_cast<int64_t>(base | west | north),
                static_cast<int64_t>(base | x | north),
                static_cast<int64_t>(base | east | north),
                static_cast<int64_t>(base | east | y),
                static_cast<int64_t>(base | east | south),
                static_cast<int64_t>(base | x | south),
                static_cast<int64_t>(base | west | south),
            };
        }

        const int64_t nside = int64_t{ 1 } << order;
        const int64_t lastInFace = nside - 1;
        const HealpixFacePixel pixel = HealpixToFacePixel(index, order);
        const size_t zone = static_cast<size_t>(pixel.Face / 4u);

        std::array<int64_t, 8> neighbors{};

        for (size_t dir = 0u; dir < 8u; ++dir)
        {
            int64_t nx = static_cast<int64_t>(pixel.X) + k_NeighborDeltaX[dir];
            int64_t ny = static_cast<int64_t>(pixel.Y) + k_NeighborDeltaY[dir];
            int32_t xOffset = 0;
            int32_t yOffset = 0;

            if (nx < 0)
            {
                nx += nside;
                xOffset = -1;
            }
            else if (nx >= nside)
            {
                nx -= nside;
                xOffset = 1;
            }

            if (ny < 0)
            {
                ny += nside;
                yOffset = -1;
            }
            else if (ny >= nside)
            {
                ny -= nside;
                yOffset = 1;
            }

            const size_t seam = static_cast<size_t>((xOffset + 1) + (3 * (yOffset + 1)));
            const int32_t neighborFace = k_AdjacentBaseFace[seam][pixel.Face];

            if (neighborFace < 0)
            {
                neighbors[dir] = k_HealpixNoNeighbor;
                continue;
            }

            const int32_t mask = k_SeamTransformMask[seam][zone];

            if ((mask & 1) != 0)
            {
                nx = lastInFace - nx;
            }

            if ((mask & 2) != 0)
            {
                ny = lastInFace - ny;
            }

            if ((mask & 4) != 0)
            {
                std::swap(nx, ny);
            }

            const HealpixFacePixel neighbor
            {
                .Face = static_cast<uint32_t>(neighborFace),
                .X = static_cast<uint32_t>(nx),
                .Y = static_cast<uint32_t>(ny),
            };
            neighbors[dir] = static_cast<int64_t>(HealpixFromFacePixel(neighbor, order));
        }

        return neighbors;
    }

    namespace
    {
        BeltTables MakeBeltTables(int64_t nside)
        {
            const double side = static_cast<double>(nside);
            // whole groups of 4; the entries past ring 3 Nside are not read
            const size_t rings = (static_cast<size_t>(2 * nside + 1) + 3u) & ~size_t{ 3 };
            const size_t turns = static_cast<size_t>(8 * nside);
            BeltTables tables
            {
                .Z = std::vector<double>(rings),
                .SinTheta = std::vector<double>(rings),
                .CosPhi = std::vector<double>(turns),
                .SinPhi = std::vector<double>(turns),
            };

            constexpr size_t k_Lanes = static_cast<size_t>(Doubles::k_Lanes);
            const Doubles one = Doubles::Replicate(1.0);
            const Doubles two = Doubles::Replicate(2.0);
            const Doubles twoThirds = Doubles::Replicate(2.0 / 3.0);
            const Doubles sides = Doubles::Replicate(side);

            for (size_t i = 0u; i < rings; i += k_Lanes)
            {
                const Doubles ring = Doubles::Ramp(static_cast<double>(nside + static_cast<int64_t>(i))) / sides;
                const Doubles z = (two - ring) * twoThirds;
                z.Store(&tables.Z[i]);
                ((one - z) * (one + z)).Sqrt().Store(&tables.SinTheta[i]);
            }

            // std::cos and std::sin per entry: math::SinCos gives other bits
            for (size_t e = 0u; e < turns; ++e)
            {
                const double phi = (0.25 * std::numbers::pi) * (static_cast<double>(e) / side);
                tables.CosPhi[e] = std::cos(phi);
                tables.SinPhi[e] = std::sin(phi);
            }

            return tables;
        }

        math::Double3 BeltDirection(const BeltTables& tables,
                                    int64_t nside,
                                    int64_t ring,
                                    int64_t eighths) noexcept
        {
            if (eighths < 0)
            {
                eighths += 8 * nside;
            }

            if (eighths >= 8 * nside)
            {
                eighths -= 8 * nside;
            }

            const size_t row = static_cast<size_t>(ring - nside);
            const size_t turn = static_cast<size_t>(eighths);
            const double sinTheta = tables.SinTheta[row];
            return math::Double3(sinTheta * tables.CosPhi[turn],
                                 sinTheta * tables.SinPhi[turn],
                                 tables.Z[row]);
        }

        HealpixDirections DirectionsOnFaces(Doubles south_ring, Doubles longitude, Doubles x, Doubles y) noexcept
        {
            const Doubles zero = Doubles::Zero();
            const Doubles one = Doubles::Replicate(1.0);
            const Doubles two = Doubles::Replicate(2.0);
            const Doubles three = Doubles::Replicate(3.0);
            const Doubles turn = Doubles::Replicate(8.0);

            // the same steps as for one point; both branches run, and a select keeps one per lane
            const Doubles ringFromNorth = south_ring - x - y;
            const Doubles::Mask north = ringFromNorth.CompareLess(one);
            const Doubles::Mask south = ringFromNorth.CompareGreater(three);
            const Doubles::Mask polar = north | south;

            const Doubles capWidth = Select(north, Doubles::Replicate(4.0) - ringFromNorth, ringFromNorth);
            const Doubles ringWidth = Select(polar, one, capWidth);
            const Doubles fromPole = ringWidth * ringWidth / three;
            const Doubles zCap = Select(north, fromPole - one, one - fromPole);
            const Doubles sinCap = ringWidth * zero.Max((two - fromPole) / three).Sqrt();
            const Doubles zBelt = (two - ringFromNorth) * Doubles::Replicate(2.0 / 3.0);
            const Doubles sinBelt = zero.Max((one - zBelt) * (one + zBelt)).Sqrt();
            const Doubles z = Select(polar, zBelt, zCap);
            const Doubles sinTheta = Select(polar, sinBelt, sinCap);

            Doubles eighths = longitude.MultiplyAdd(ringWidth, x - y);
            eighths = Select(eighths.CompareLess(zero), eighths, eighths + turn);
            eighths = Select(eighths.CompareGreaterOrEqual(turn), eighths, eighths - turn);

            // at the pole ringWidth is 0 and phi is 0; the guarded divide keeps the unused lane finite
            const Doubles::Mask atPole = ringWidth.CompareLess(Doubles::Replicate(1e-15));
            const Doubles safeWidth = Select(atPole, ringWidth, one);
            const Doubles angle = eighths * Doubles::Replicate(0.25 * std::numbers::pi) / safeWidth;
            const math::BatchSinCos phi = math::SinCos(Select(atPole, angle, zero));
            return HealpixDirections{ sinTheta * phi.Cos, sinTheta * phi.Sin, z };
        }

        double Fraction(double value) noexcept
        {
            return value - std::floor(value);
        }
    }
}
