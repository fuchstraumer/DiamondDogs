#include "SphereContinents.hpp"
#include "SphereMesh.hpp"
#include "SphereOptions.hpp"
#include "SphereTypes.hpp"
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <vector>

namespace
{
    using continuum::sphere::SphereMeshData;
    using continuum::sphere::SphereSceneData;
    using continuum::sphere::TraitFieldSpec;

    constexpr double k_TestRadiusKm = 6371.0;

    // Stiff cratons with a belt on every edge, so that every soft cell is belt
    SphereSceneData SeedWithGaps(const SphereMeshData& mesh, double gap_share)
    {
        TraitFieldSpec traits = continuum::sphere::DefaultRunOptions().TraitField;
        traits.VoronoiCount = 40;
        traits.VoronoiBeltShare = 1.0;
        traits.VoronoiMobileShare = 0.0;
        traits.VoronoiBeltGaps = gap_share;
        SphereSceneData scene{};
        std::vector<int32_t> cratonOfCell;
        [[maybe_unused]] const auto metrics =
            continuum::sphere::SeedNoiseContinentsPreview(mesh,
                                                          11u,
                                                          0.9,
                                                          36.0,
                                                          0,
                                                          continuum::sphere::DefaultRunOptions().ContinentShape,
                                                          traits,
                                                          scene,
                                                          cratonOfCell);
        return scene;
    }
}

TEST(BeltGapTest, GapsWeldTheirShareOfTheBeltsAndSoftenNothing)
{
    const SphereMeshData mesh = continuum::sphere::BuildSphereMesh(6u, k_TestRadiusKm);
    const SphereSceneData whole = SeedWithGaps(mesh, 0.0);
    const SphereSceneData gapped = SeedWithGaps(mesh, 0.4);
    size_t softWhole = 0u;
    size_t softGapped = 0u;

    for (size_t i = 0; i < whole.T0.size(); ++i)
    {
        ASSERT_EQ(whole.T0[i], gapped.T0[i]);
        ASSERT_GE(gapped.Trait0[i], whole.Trait0[i]);
        softWhole += (whole.Trait0[i] < 0.0f) ? 1u : 0u;
        softGapped += (gapped.Trait0[i] < 0.0f) ? 1u : 0u;
    }

    ASSERT_GT(softWhole, whole.T0.size() / 20u);
    const double kept = static_cast<double>(softGapped) / static_cast<double>(softWhole);
    EXPECT_NEAR(kept, 0.6, 0.1);
}
