#include "geo/Healpix.hpp"
#include "SourcePaths.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace
{
    // healpix_reference.txt comes from astropy-healpix (make_healpix_reference.py next to this file)
    struct PointSample
    {
        uint32_t Order;
        uint64_t Index;
        double Dx;
        double Dy;
        math::Double3 Direction;
    };

    struct NeighborSample
    {
        uint32_t Order;
        uint64_t Index;
        std::array<int64_t, 8> Neighbors;
    };

    struct Reference
    {
        std::vector<PointSample> Points;
        std::vector<NeighborSample> Neighbors;
    };

    Reference LoadReference()
    {
        Reference reference;
        std::ifstream file(DiamondDogs::GetSourceRelativePath("tests/unit_tests/planet_geo/healpix_reference.txt"));
        std::string line;

        while (std::getline(file, line))
        {
            std::istringstream fields(line);
            char kind = 0;
            fields >> kind;

            if (kind == 'P')
            {
                PointSample sample{};
                fields >> sample.Order >> sample.Index >> sample.Dx >> sample.Dy;
                fields >> sample.Direction.x >> sample.Direction.y >> sample.Direction.z;
                reference.Points.push_back(sample);
            }
            else if (kind == 'N')
            {
                NeighborSample sample{};
                fields >> sample.Order >> sample.Index;

                for (int64_t& neighbor : sample.Neighbors)
                {
                    fields >> neighbor;
                }

                reference.Neighbors.push_back(sample);
            }
        }

        return reference;
    }

    const Reference& GetReference()
    {
        static const Reference reference = LoadReference();
        return reference;
    }

    [[nodiscard]] bool SameBits(const math::Double3& left, const math::Double3& right)
    {
        return std::memcmp(&left, &right, sizeof(math::Double3)) == 0;
    }

    geo::HealpixFacePoint FacePointOf(const PointSample& sample)
    {
        const geo::HealpixFacePixel pixel = geo::HealpixToFacePixel(sample.Index, sample.Order);
        const double nside = static_cast<double>(uint64_t{ 1 } << sample.Order);
        return geo::HealpixFacePoint
        {
            .Face = pixel.Face,
            .X = (static_cast<double>(pixel.X) + sample.Dx) / nside,
            .Y = (static_cast<double>(pixel.Y) + sample.Dy) / nside,
        };
    }
}

TEST(Healpix, ReferenceLoaded)
{
    EXPECT_EQ(GetReference().Points.size(), 2200u);
    EXPECT_GT(GetReference().Neighbors.size(), 400u);
}

TEST(Healpix, FaceToDirectionMatchesReference)
{
    for (const PointSample& sample : GetReference().Points)
    {
        const math::Double3 direction = geo::HealpixFaceToDirection(FacePointOf(sample));
        EXPECT_LT((direction - sample.Direction).Length(), 1e-13) << "order " << sample.Order << " index " << sample.Index;
        EXPECT_NEAR(direction.Length(), 1.0, 1e-14);
    }
}

TEST(Healpix, DirectionToFaceInvertsReference)
{
    for (const PointSample& sample : GetReference().Points)
    {
        const geo::HealpixFacePoint expected = FacePointOf(sample);
        const geo::HealpixFacePoint actual = geo::HealpixDirectionToFace(sample.Direction);
        ASSERT_EQ(actual.Face, expected.Face) << "order " << sample.Order << " index " << sample.Index;
        EXPECT_NEAR(actual.X, expected.X, 1e-12);
        EXPECT_NEAR(actual.Y, expected.Y, 1e-12);
        EXPECT_EQ(geo::HealpixNestedIndex(sample.Direction, sample.Order), sample.Index);
    }
}

TEST(Healpix, NeighborsMatchReference)
{
    for (const NeighborSample& sample : GetReference().Neighbors)
    {
        const std::array<int64_t, 8> neighbors = geo::HealpixNeighbors8(sample.Index, sample.Order);

        for (size_t dir = 0u; dir < 8u; ++dir)
        {
            EXPECT_EQ(neighbors[dir], sample.Neighbors[dir])
                << "order " << sample.Order << " index " << sample.Index << " direction " << dir;
        }
    }
}

TEST(Healpix, FacePixelRoundTrip)
{
    for (uint32_t order : { 0u, 1u, 5u, 17u, 29u })
    {
        std::mt19937_64 random(order);
        const uint64_t count = geo::HealpixPixelCount(order);

        for (int i = 0; i < 1000; ++i)
        {
            const uint64_t index = random() % count;
            EXPECT_EQ(geo::HealpixFromFacePixel(geo::HealpixToFacePixel(index, order), order), index);
            EXPECT_EQ(geo::HealpixParent(geo::HealpixFirstChild(index) + 3u), index);
        }
    }
}

// At order 29 a pixel is about 12 mm on an Earth-sized body; the map must keep positions to well under that, also at
// the poles, where 1 - |z| loses digits in the naive form
TEST(Healpix, MillimetreAccuracyAtEarthRadius)
{
    constexpr double k_EarthRadius_m = 6.371e6;
    std::mt19937_64 random(7u);
    std::uniform_real_distribution<double> unit(0.0, 1.0);

    for (uint32_t face = 0u; face < geo::k_HealpixFaceCount; ++face)
    {
        for (int i = 0; i < 2000; ++i)
        {
            // half of the samples within 1e-6 of the face corner x = y = 1 (the north pole for faces 0-3)
            const double scale = (i % 2 == 0) ? 1.0 : 1e-6;
            const geo::HealpixFacePoint point{ .Face = face, .X = 1.0 - (scale * unit(random)), .Y = 1.0 - (scale * unit(random)) };
            const math::Double3 direction = geo::HealpixFaceToDirection(point);
            const geo::HealpixFacePoint back = geo::HealpixDirectionToFace(direction);
            const math::Double3 again = geo::HealpixFaceToDirection(back);
            EXPECT_LT((again - direction).Length() * k_EarthRadius_m, 1e-4) << "face " << face;
        }
    }
}

TEST(Healpix, FaceToDirection4MatchesScalar)
{
    std::mt19937_64 engine{ 0x4EA1u };
    std::uniform_int_distribution<uint32_t> faceDistribution{ 0u, 11u };
    std::uniform_real_distribution<double> coordinate{ 0.0, 1.0 };
    double worst = 0.0;

    const auto check = [&worst](const std::array<uint32_t, 4>& faces, const std::array<double, 4>& xs, const std::array<double, 4>& ys)
    {
        const math::DoubleVector3x4 lanes = geo::HealpixFaceToDirection4(faces,
                                                                          math::DoubleVector{ xs[0], xs[1], xs[2], xs[3] },
                                                                          math::DoubleVector{ ys[0], ys[1], ys[2], ys[3] });
        const geo::HealpixDirections batches = geo::HealpixFaceToDirection(
            math::Batch<int32_t, 4>{ static_cast<int32_t>(faces[0]), static_cast<int32_t>(faces[1]),
                                     static_cast<int32_t>(faces[2]), static_cast<int32_t>(faces[3]) },
            math::Batch<double, 4>{ xs[0], xs[1], xs[2], xs[3] },
            math::Batch<double, 4>{ ys[0], ys[1], ys[2], ys[3] });
        EXPECT_TRUE(batches.X.CompareEqual(math::Batch<double, 4>{ lanes.x }).AllTrue());
        EXPECT_TRUE(batches.Y.CompareEqual(math::Batch<double, 4>{ lanes.y }).AllTrue());
        EXPECT_TRUE(batches.Z.CompareEqual(math::Batch<double, 4>{ lanes.z }).AllTrue());
        const std::array<double, 4> lx{ lanes.x.x(), lanes.x.y(), lanes.x.z(), lanes.x.w() };
        const std::array<double, 4> ly{ lanes.y.x(), lanes.y.y(), lanes.y.z(), lanes.y.w() };
        const std::array<double, 4> lz{ lanes.z.x(), lanes.z.y(), lanes.z.z(), lanes.z.w() };

        for (size_t lane = 0u; lane < 4u; ++lane)
        {
            const math::Double3 expected = geo::HealpixFaceToDirection(geo::HealpixFacePoint{ .Face = faces[lane], .X = xs[lane], .Y = ys[lane] });
            const double error = (math::Double3{ lx[lane], ly[lane], lz[lane] } - expected).Length();
            worst = std::max(worst, error);
            EXPECT_LT(error, 4.0e-15) << "face " << faces[lane] << " (" << xs[lane] << ", " << ys[lane] << ")";
        }
    };

    for (int trial = 0; trial < 20000; ++trial)
    {
        check({ faceDistribution(engine), faceDistribution(engine), faceDistribution(engine), faceDistribution(engine) },
              { coordinate(engine), coordinate(engine), coordinate(engine), coordinate(engine) },
              { coordinate(engine), coordinate(engine), coordinate(engine), coordinate(engine) });
    }

    // the face corners: the poles (north faces at (1, 1), south faces at (0, 0)), and the cap and belt seams
    for (uint32_t face = 0u; face < 12u; ++face)
    {
        check({ face, face, face, face }, { 0.0, 1.0, 0.0, 1.0 }, { 0.0, 0.0, 1.0, 1.0 });
        check({ face, face, face, face }, { 0.5, 1.0 - 1e-12, 1e-12, 0.25 }, { 0.5, 1.0 - 1e-12, 1e-12, 0.75 });
    }

    std::cout << "HealpixFaceToDirection4: worst distance from the scalar map " << worst << '\n';
}

TEST(Healpix, PixelCentersMatchPixelCenterBitForBit)
{
    for (uint32_t order = 0u; order <= 9u; ++order)
    {
        std::vector<math::Double3> centers(geo::HealpixPixelCount(order));
        geo::HealpixPixelCenters(order, centers);
        uint64_t differences = 0u;

        for (uint64_t index = 0u; index < centers.size(); ++index)
        {
            differences += SameBits(centers[index], geo::HealpixPixelCenter(index, order)) ? 0u : 1u;
        }

        EXPECT_EQ(differences, 0u) << "order " << order;
    }
}

TEST(Healpix, FaceCornersMatchFaceToDirectionBitForBit)
{
    for (uint32_t order = 0u; order <= 9u; ++order)
    {
        const uint32_t nside = 1u << order;
        const double side = static_cast<double>(nside);
        std::vector<math::Double3> corners(static_cast<size_t>(nside + 1u) * (nside + 1u));

        for (uint32_t face = 0u; face < geo::k_HealpixFaceCount; ++face)
        {
            geo::HealpixFaceCorners(face, order, corners);
            uint64_t differences = 0u;

            for (uint32_t y = 0u; y <= nside; ++y)
            {
                for (uint32_t x = 0u; x <= nside; ++x)
                {
                    const geo::HealpixFacePoint point{ .Face = face, .X = x / side, .Y = y / side };
                    const size_t corner = (static_cast<size_t>(y) * (nside + 1u)) + x;
                    differences += SameBits(corners[corner], geo::HealpixFaceToDirection(point)) ? 0u : 1u;
                }
            }

            EXPECT_EQ(differences, 0u) << "order " << order << " face " << face;
        }
    }
}

// HealpixNeighbors8 has a short path for pixels inside a face. This compares it with the steps through face
// pixels, which need no seam table inside a face
TEST(Healpix, NeighborsInsideAFaceMatchFacePixelSteps)
{
    constexpr std::array<int32_t, 8> k_DeltaX{ -1, -1, 0, 1, 1, 1, 0, -1 };
    constexpr std::array<int32_t, 8> k_DeltaY{ 0, 1, 1, 1, 0, -1, -1, -1 };

    const auto check = [&k_DeltaX, &k_DeltaY](uint64_t index, uint32_t order)
    {
        const geo::HealpixFacePixel pixel = geo::HealpixToFacePixel(index, order);
        const uint32_t last = static_cast<uint32_t>((uint64_t{ 1 } << order) - 1u);

        if (pixel.X == 0u || pixel.Y == 0u || pixel.X == last || pixel.Y == last)
        {
            return;
        }

        const std::array<int64_t, 8> neighbors = geo::HealpixNeighbors8(index, order);

        for (size_t dir = 0u; dir < 8u; ++dir)
        {
            const geo::HealpixFacePixel step{ .Face = pixel.Face,
                                              .X = pixel.X + k_DeltaX[dir],
                                              .Y = pixel.Y + k_DeltaY[dir] };
            EXPECT_EQ(neighbors[dir], static_cast<int64_t>(geo::HealpixFromFacePixel(step, order)))
                << "order " << order << " index " << index << " direction " << dir;
        }
    };

    for (uint32_t order = 0u; order <= 6u; ++order)
    {
        for (uint64_t index = 0u; index < geo::HealpixPixelCount(order); ++index)
        {
            check(index, order);
        }
    }

    std::mt19937_64 random(11u);

    for (uint32_t order = 7u; order <= geo::k_HealpixMaxOrder; ++order)
    {
        for (int i = 0; i < 2000; ++i)
        {
            check(random() % geo::HealpixPixelCount(order), order);
        }
    }
}
