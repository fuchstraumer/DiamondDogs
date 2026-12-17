#include "geo/Healpix.hpp"
#include "geo/SphereShape.hpp"
#include <gtest/gtest.h>
#include <cstdint>
#include <random>

namespace
{
    constexpr double k_Radius_m = 6.371e6;
}

TEST(SphereShape, LocateInvertsBasePosition)
{
    const geo::SphereShape sphere(k_Radius_m);
    std::mt19937_64 random(3u);
    std::uniform_real_distribution<double> unit(0.0, 1.0);

    for (uint32_t root = 0u; root < sphere.RootCount(); ++root)
    {
        for (int i = 0; i < 500; ++i)
        {
            const geo::SurfacePoint point{ .Root = root, .U = unit(random), .V = unit(random) };
            const math::Double3 position = sphere.BasePosition(point);
            EXPECT_NEAR(position.Length(), k_Radius_m, 1e-6);
            EXPECT_NEAR(sphere.Altitude(position), 0.0, 1e-6);

            // a point 1 km up locates to the same surface point
            const math::Double3 above = geo::SurfacePosition(sphere, point, 1000.0);
            EXPECT_NEAR(sphere.Altitude(above), 1000.0, 1e-6);
            const geo::SurfacePoint located = sphere.Locate(above);
            ASSERT_EQ(located.Root, root);
            EXPECT_NEAR(located.U, point.U, 1e-12);
            EXPECT_NEAR(located.V, point.V, 1e-12);
        }
    }
}

TEST(SphereShape, UpIsRadial)
{
    const geo::SphereShape sphere(k_Radius_m);
    const math::Double3 position(3.0e6, -4.0e6, 1.0e6);
    const math::Double3 up = sphere.Up(position);
    EXPECT_NEAR(up.Length(), 1.0, 1e-15);
    EXPECT_NEAR(up.Cross(position).Length(), 0.0, 1e-6);
    EXPECT_GT(up.Dot(position), 0.0);
    EXPECT_EQ(sphere.Up(math::Double3()), math::Double3(0.0, 0.0, 1.0));
}

TEST(SphereShape, PatchesAreNestedHealpix)
{
    for (uint32_t order : { 0u, 4u, 12u })
    {
        std::mt19937_64 random(order);
        const uint64_t count = geo::HealpixPixelCount(order);

        for (int i = 0; i < 200; ++i)
        {
            const uint64_t index = random() % count;
            const geo::PatchAddress patch = geo::SphereShape::FromHealpix(index, order);
            EXPECT_EQ(geo::SphereShape::ToHealpix(patch), index);

            // the patch centre is the pixel centre, and the quadtree matches the nested parent
            const geo::SurfacePoint centre = geo::PatchPoint(patch, 0.5, 0.5);
            const geo::HealpixFacePoint facePoint{ .Face = centre.Root, .X = centre.U, .Y = centre.V };
            EXPECT_LT((geo::HealpixFaceToDirection(facePoint) - geo::HealpixPixelCenter(index, order)).Length(), 1e-15);

            for (uint32_t child = 0u; child < 4u; ++child)
            {
                const geo::PatchAddress childPatch = geo::PatchChild(patch, child);
                EXPECT_EQ(geo::SphereShape::ToHealpix(childPatch), geo::HealpixFirstChild(index) + child);
                EXPECT_EQ(geo::PatchParent(childPatch), patch);
            }
        }
    }
}
