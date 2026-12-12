#include "geo/Healpix.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <utility>

// Gorski et al. 2005, "HEALPix: a Framework for High Resolution Discretization and Fast Analysis of Data Distributed on
// the Sphere", ApJ 622:759, and the continuous face map of Calabretta and Roukema 2007, MNRAS 381:865, as in the
// HEALPix C++ library (healpix_base, GPL-2.0; the algorithm is theirs, this is our transcription). Our changes: unit
// vectors in and out, 64-bit nested indices, and sin(theta) taken from the face coordinates near the poles, so that
// positions stay accurate to under a millimetre on an Earth-sized body.
namespace geo
{
    namespace
    {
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

        // puts the low 32 bits of value into the even bits of the result
        [[nodiscard]] uint64_t SpreadBits(uint64_t value) noexcept
        {
            value &= 0x00000000FFFFFFFFull;
            value = (value | (value << 16u)) & 0x0000FFFF0000FFFFull;
            value = (value | (value << 8u)) & 0x00FF00FF00FF00FFull;
            value = (value | (value << 4u)) & 0x0F0F0F0F0F0F0F0Full;
            value = (value | (value << 2u)) & 0x3333333333333333ull;
            value = (value | (value << 1u)) & 0x5555555555555555ull;
            return value;
        }

        // collects the even bits of value into the low 32 bits of the result
        [[nodiscard]] uint32_t CompactBits(uint64_t value) noexcept
        {
            value &= 0x5555555555555555ull;
            value = (value | (value >> 1u)) & 0x3333333333333333ull;
            value = (value | (value >> 2u)) & 0x0F0F0F0F0F0F0F0Full;
            value = (value | (value >> 4u)) & 0x00FF00FF00FF00FFull;
            value = (value | (value >> 8u)) & 0x0000FFFF0000FFFFull;
            value = (value | (value >> 16u)) & 0x00000000FFFFFFFFull;
            return static_cast<uint32_t>(value);
        }

        [[nodiscard]] double Fraction(double value) noexcept
        {
            return value - std::floor(value);
        }
    }

    HealpixFacePixel HealpixToFacePixel(uint64_t index, uint32_t order) noexcept
    {
        const uint64_t inFace = index & ((uint64_t{ 1 } << (2u * order)) - 1ull);
        return HealpixFacePixel
        {
            .Face = static_cast<uint32_t>(index >> (2u * order)),
            .X = CompactBits(inFace),
            .Y = CompactBits(inFace >> 1u),
        };
    }

    uint64_t HealpixFromFacePixel(const HealpixFacePixel& pixel, uint32_t order) noexcept
    {
        const uint64_t inFace = SpreadBits(pixel.X) | (SpreadBits(pixel.Y) << 1u);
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

    math::DoubleVector3x4 HealpixFaceToDirection4(const std::array<uint32_t, 4>& faces,
                                                  math::DoubleVector x,
                                                  math::DoubleVector y) noexcept
    {
        using math::DoubleVector;

        const DoubleVector southRing{ static_cast<double>(k_FaceSouthRing[faces[0]]), static_cast<double>(k_FaceSouthRing[faces[1]]),
                                      static_cast<double>(k_FaceSouthRing[faces[2]]), static_cast<double>(k_FaceSouthRing[faces[3]]) };
        const DoubleVector longitude{ static_cast<double>(k_FaceLongitude[faces[0]]), static_cast<double>(k_FaceLongitude[faces[1]]),
                                      static_cast<double>(k_FaceLongitude[faces[2]]), static_cast<double>(k_FaceLongitude[faces[3]]) };
        const DoubleVector one = DoubleVector::Replicate(1.0);
        const DoubleVector zero = DoubleVector::Zero();

        // the same steps as HealpixFaceToDirection; both branches run, and a select keeps one per lane
        const DoubleVector ringFromNorth = southRing - x - y;
        const math::VectorMaskD north = ringFromNorth.CompareLess(one);
        const math::VectorMaskD south = ringFromNorth.CompareGreater(DoubleVector::Replicate(3.0));
        const math::VectorMaskD polar = north | south;

        const DoubleVector capWidth = math::Select(north, DoubleVector::Replicate(4.0) - ringFromNorth, ringFromNorth);
        const DoubleVector ringWidth = math::Select(polar, one, capWidth);
        const DoubleVector fromPole = ringWidth * ringWidth / 3.0;
        const DoubleVector zCap = math::Select(north, fromPole - one, one - fromPole);
        const DoubleVector sinCap = ringWidth * ((DoubleVector::Replicate(2.0) - fromPole) / 3.0).Max(zero).Sqrt();
        const DoubleVector zBelt = (DoubleVector::Replicate(2.0) - ringFromNorth) * (2.0 / 3.0);
        const DoubleVector sinBelt = ((one - zBelt) * (one + zBelt)).Max(zero).Sqrt();
        const DoubleVector z = math::Select(polar, zBelt, zCap);
        const DoubleVector sinTheta = math::Select(polar, sinBelt, sinCap);

        DoubleVector eighths = longitude.MultiplyAdd(ringWidth, x - y);
        eighths = math::Select(eighths.CompareLess(zero), eighths, eighths + DoubleVector::Replicate(8.0));
        eighths = math::Select(eighths.CompareGreaterOrEqual(DoubleVector::Replicate(8.0)), eighths,
                               eighths - DoubleVector::Replicate(8.0));

        // at the pole ringWidth is 0 and phi is 0; the guarded divide keeps the unused lane finite
        const math::VectorMaskD atPole = ringWidth.CompareLess(DoubleVector::Replicate(1e-15));
        const DoubleVector safeWidth = math::Select(atPole, ringWidth, one);
        const DoubleVector phi = math::Select(atPole, eighths * (0.25 * std::numbers::pi) / safeWidth, zero);
        const math::DoubleSinCosResult angles = math::SinCos(phi);
        return math::DoubleVector3x4{ sinTheta * angles.Cos, sinTheta * angles.Sin, z };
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

    std::array<int64_t, 8> HealpixNeighbors8(uint64_t index, uint32_t order) noexcept
    {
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
}
