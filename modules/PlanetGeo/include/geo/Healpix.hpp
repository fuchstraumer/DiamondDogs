#pragma once
#ifndef DIAMOND_DOGS_GEO_HEALPIX_HPP
#define DIAMOND_DOGS_GEO_HEALPIX_HPP
#include "math/BatchDouble.hpp"
#include "math/MathDouble.hpp"
#include <array>
#include <cstdint>
#include <span>

// HEALPix (Gorski et al. 2005) in the nested scheme: 12 base faces of equal area, each split into Nside x Nside
// pixels, Nside = 2^order. README.md explains the face coordinates and the conventions.
namespace geo
{
    inline constexpr uint32_t k_HealpixFaceCount = 12u;
    inline constexpr uint32_t k_HealpixMaxOrder = 29u;
    inline constexpr int64_t k_HealpixNoNeighbor = -1;

    // A point on one base face: x and y in [0, 1], along the face's HEALPix x and y axes (x = (ix + dx) / Nside)
    struct HealpixFacePoint
    {
        uint32_t Face;
        double X;
        double Y;
    };

    // Four directions, one per lane
    struct HealpixDirections
    {
        math::Batch<double, 4> X;
        math::Batch<double, 4> Y;
        math::Batch<double, 4> Z;
    };

    // The integer address of one pixel inside its base face
    struct HealpixFacePixel
    {
        uint32_t Face;
        uint32_t X;
        uint32_t Y;
    };

    [[nodiscard]] constexpr uint64_t HealpixPixelCount(uint32_t order) noexcept
    {
        return uint64_t{ k_HealpixFaceCount } << (2u * order);
    }

    // In the nested scheme a pixel's index shifted right by 2 is its parent, so the pixels form 12 quadtrees
    [[nodiscard]] constexpr uint64_t HealpixParent(uint64_t index) noexcept
    {
        return index >> 2u;
    }

    // The four children are FirstChild + 0..3
    [[nodiscard]] constexpr uint64_t HealpixFirstChild(uint64_t index) noexcept
    {
        return index << 2u;
    }

    [[nodiscard]] HealpixFacePixel HealpixToFacePixel(uint64_t index, uint32_t order) noexcept;
    [[nodiscard]] uint64_t HealpixFromFacePixel(const HealpixFacePixel& pixel, uint32_t order) noexcept;

    // The continuous map from a face point to a unit direction (Calabretta and Roukema 2007; healpix_base xyf2loc)
    [[nodiscard]] math::Double3 HealpixFaceToDirection(const HealpixFacePoint& point) noexcept;

    // Four face points at once, one per lane: the same map as HealpixFaceToDirection, branch-free, within a few ulp
    // (math::SinCos is within 2 ulp)
    [[nodiscard]] HealpixDirections HealpixFaceToDirection(math::Batch<int32_t, 4> faces,
                                                           math::Batch<double, 4> x,
                                                           math::Batch<double, 4> y) noexcept;

    // The older form. New code uses Batch.
    [[nodiscard]] math::DoubleVector3x4 HealpixFaceToDirection4(const std::array<uint32_t, 4>& faces,
                                                                math::DoubleVector x,
                                                                math::DoubleVector y) noexcept;

    // The inverse: the face and the face coordinates of a direction (it need not be unit length, but not zero)
    [[nodiscard]] HealpixFacePoint HealpixDirectionToFace(const math::Double3& direction) noexcept;

    [[nodiscard]] uint64_t HealpixNestedIndex(const math::Double3& direction, uint32_t order) noexcept;
    [[nodiscard]] math::Double3 HealpixPixelCenter(uint64_t index, uint32_t order) noexcept;

    // All pixel centres of an order: out[index] has the bits of HealpixPixelCenter(index, order).
    // out.size() is HealpixPixelCount(order).
    void HealpixPixelCenters(uint32_t order, std::span<math::Double3> out) noexcept;

    // The corner directions of one base face, row by row: out[y * (Nside + 1) + x] has the bits of
    // HealpixFaceToDirection({ face, x / Nside, y / Nside }). out.size() is (Nside + 1)^2.
    void HealpixFaceCorners(uint32_t face, uint32_t order, std::span<math::Double3> out) noexcept;

    // The 8 neighbours in the order W, NW, N, NE, E, SE, S, SW (face axes: W = -x, N = +y). k_HealpixNoNeighbor
    // marks the missing diagonal at the 8 face corners where only 3 faces meet.
    [[nodiscard]] std::array<int64_t, 8> HealpixNeighbors8(uint64_t index, uint32_t order) noexcept;
}

#endif // !DIAMOND_DOGS_GEO_HEALPIX_HPP
