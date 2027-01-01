#include "SphereConstants.hpp"
#include "SphereOptions.hpp"
#include "SphereRain.hpp"
#include "SphereTypes.hpp"
#include <gtest/gtest.h>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace
{
    using continuum::sphere::k_OneRain;
    using continuum::sphere::RainField;
    using continuum::sphere::RunOptions;

    constexpr uint32_t k_MeshOrder = 4u;
    constexpr size_t k_CellCount = size_t{ 12u } << (2u * k_MeshOrder);

    [[nodiscard]] double RainOfSea(double sea_share, double strength);
}

TEST(SphereRainTest, EveryCellFindsItsRainAtEveryOrder)
{
    for (int32_t order = k_OneRain; order <= static_cast<int32_t>(k_MeshOrder); ++order)
    {
        RainField rain = continuum::sphere::MakeRainField(k_MeshOrder, order);
        std::vector<size_t> cellsOf(rain.Share.size(), 0u);

        for (uint32_t cell = 0u; cell < k_CellCount; ++cell)
        {
            ASSERT_LT(cell >> rain.Shift, rain.Share.size());
            EXPECT_EQ(rain.At(cell), 1.0);
            ++cellsOf[cell >> rain.Shift];
        }

        for (const size_t cells : cellsOf)
        {
            EXPECT_EQ(cells, k_CellCount / rain.Share.size()) << "order " << order;
        }
    }
}

TEST(SphereRainTest, RainFollowsTheSea)
{
    EXPECT_NEAR(RainOfSea(continuum::sphere::k_RainSeaShare, 2.0), 1.0, 1.0e-3);
    EXPECT_NEAR(RainOfSea(0.5 * continuum::sphere::k_RainSeaShare, 1.0), 0.5, 1.0e-3);
    EXPECT_NEAR(RainOfSea(0.5 * continuum::sphere::k_RainSeaShare, 2.0), 0.25, 1.0e-3);
    EXPECT_EQ(RainOfSea(0.0, 1.0), 0.0);
}

namespace
{
    double RainOfSea(double sea_share, double strength)
    {
        std::vector<float> aboveSeaKm(k_CellCount, 1.0f);

        for (size_t cell = 0u; cell < static_cast<size_t>(std::llround(sea_share * static_cast<double>(k_CellCount))); ++cell)
        {
            aboveSeaKm[cell] = -1.0f;
        }

        RunOptions options = continuum::sphere::DefaultRunOptions();
        options.RainFromSea = strength;
        RainField rain = continuum::sphere::MakeRainField(k_MeshOrder, k_OneRain);
        SolveRain(aboveSeaKm, options, rain);
        return rain.At(0u);
    }
}
