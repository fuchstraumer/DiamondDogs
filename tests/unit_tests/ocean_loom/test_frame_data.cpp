#include <gtest/gtest.h>

#include "OceanFrameData.hpp"
#include "OceanSettings.hpp"
#include "math/Math.hpp"

#include <array>
#include <cmath>

namespace
{
    using ocean::CameraFrame;
    using ocean::ViewFrame;
    using ocean::ViewHistory;

    // a column-vector matrix stored by rows: the rows are the clip x, y, z, w of a world position
    math::Float4x4 TestViewProjection()
    {
        return math::Float4x4
        {
            1.5f, 0.0f, 0.2f, 3.0f,
            0.0f, 2.0f, 0.1f, -1.0f,
            0.0f, 0.0f, 0.01f, 1.0f,
            0.0f, 0.0f, 1.0f, 0.0f,
        };
    }

    CameraFrame TestCamera()
    {
        return CameraFrame
        {
            .ViewProjection = TestViewProjection(),
            .Position = math::Float3{ 1.0f, 20.0f, -3.0f },
            .Extent = math::Float2{ 1920.0f, 1080.0f },
        };
    }

    std::array<float, 4> Transform(const math::Float4x4& matrix, const std::array<float, 4>& point)
    {
        std::array<float, 4> result{};

        for (size_t row = 0; row < 4u; ++row)
        {
            const math::Float4 values = matrix.Row(row);
            result[row] = values.x * point[0] + values.y * point[1] + values.z * point[2] + values.w * point[3];
        }

        return result;
    }

    TEST(OceanFrameDataTest, JitterIsAConstantNdcOffset)
    {
        ocean::TemporalSettings temporal{};
        const CameraFrame camera = TestCamera();
        const ViewFrame view = ocean::BuildViewFrame(camera, temporal, 2u, ViewHistory{});

        // Halton sample 2 is (0.5, -0.7778) pixels
        EXPECT_FLOAT_EQ(view.JitterNdc.x, 0.5f / 1920.0f * 2.0f);
        EXPECT_FLOAT_EQ(view.JitterNdc.y, -0.7777778f / 1080.0f * 2.0f);

        const std::array<float, 4> point{ 4.0f, -2.0f, 50.0f, 1.0f };
        const std::array<float, 4> plain = Transform(camera.ViewProjection, point);
        const std::array<float, 4> jittered = Transform(view.JitteredViewProjection, point);

        EXPECT_NEAR(jittered[0] / jittered[3] - plain[0] / plain[3], view.JitterNdc.x, 1e-6f);
        EXPECT_NEAR(jittered[1] / jittered[3] - plain[1] / plain[3], view.JitterNdc.y, 1e-6f);
        EXPECT_FLOAT_EQ(jittered[2], plain[2]);
        EXPECT_FLOAT_EQ(jittered[3], plain[3]);
    }

    TEST(OceanFrameDataTest, RepeatableFramesHaveNoJitterAndNoTaa)
    {
        ocean::OceanSettings settings{};
        settings.Temporal.RepeatableFrames = true;
        const ViewFrame view = ocean::BuildViewFrame(TestCamera(), settings.Temporal, 5u, ViewHistory{});
        const ocean::HostFrameConstants frame = ocean::BuildFrameConstants(view, settings, ocean::LightingTerms{});

        EXPECT_EQ(view.JitterNdc.x, 0.0f);
        EXPECT_EQ(view.JitterNdc.y, 0.0f);
        EXPECT_EQ(frame.UseTaa, 0u);
    }

    TEST(OceanFrameDataTest, FirstFrameUsesItselfAsThePreviousFrame)
    {
        const ViewFrame first = ocean::BuildViewFrame(TestCamera(), ocean::TemporalSettings{}, 0u, ViewHistory{});
        const ViewFrame second = ocean::BuildViewFrame(TestCamera(), ocean::TemporalSettings{}, 1u, first.Next);

        EXPECT_TRUE(first.Next.Valid);
        EXPECT_EQ(first.Previous.JitterNdc.x, first.JitterNdc.x);
        EXPECT_EQ(second.Previous.JitterNdc.x, first.JitterNdc.x);
        EXPECT_NE(second.JitterNdc.x, first.JitterNdc.x);
    }

    TEST(OceanFrameDataTest, ViewParametersCarryTheJitteredMatrixAndItsInverse)
    {
        const CameraFrame camera = TestCamera();
        const ViewFrame view = ocean::BuildViewFrame(camera, ocean::TemporalSettings{}, 3u, ViewHistory{});
        const ocean::HostViewParameters parameters = ocean::BuildViewParameters(view, camera, 12.5, ocean::OceanSettings{},
            ocean::CascadeTerms{}, ocean::FoamViewTerms{}, ocean::LightingTerms{});

        const std::array<float, 4> point{ 4.0f, -2.0f, 50.0f, 1.0f };
        const std::array<float, 4> clip = Transform(parameters.ViewProjection, point);
        const std::array<float, 4> back = Transform(parameters.InvViewProjection, clip);

        for (size_t axis = 0; axis < 4u; ++axis)
        {
            EXPECT_NEAR(back[axis], point[axis], 1e-3f) << axis;
        }

        EXPECT_FLOAT_EQ(parameters.CameraPositionTime.w, 12.5f);
        EXPECT_FLOAT_EQ(parameters.InvViewportDims.x, 1.0f / 1920.0f);
    }

    TEST(OceanFrameDataTest, FrustumPlanesKeepAPointInsideAndRejectOneBehind)
    {
        const std::array<math::Float4, 6> planes = math::ExtractFrustumPlanes(TestViewProjection(), true);
        const math::Float3 inside{ 0.0f, 0.0f, 20.0f };
        const math::Float3 behind{ 0.0f, 0.0f, -20.0f };
        int32_t insideFails = 0;
        int32_t behindFails = 0;

        for (const math::Float4& plane : planes)
        {
            const float normalLength = std::sqrt(plane.x * plane.x + plane.y * plane.y + plane.z * plane.z);
            EXPECT_NEAR(normalLength, 1.0f, 1e-5f);
            insideFails += (plane.x * inside.x + plane.y * inside.y + plane.z * inside.z + plane.w) < 0.0f ? 1 : 0;
            behindFails += (plane.x * behind.x + plane.y * behind.y + plane.z * behind.z + plane.w) < 0.0f ? 1 : 0;
        }

        EXPECT_EQ(insideFails, 0);
        EXPECT_GT(behindFails, 0);
    }

    // the quadtree's selection: start = S * LDS * (1 + r), end = 2 * S * LDS
    TEST(OceanFrameDataTest, MorphConstantsMatchTheQuadtreeSelection)
    {
        ocean::CdlodSettings cdlod{};
        cdlod.LodDistanceScale = 1.4f;
        cdlod.MorphStartRatio = 0.65f;
        const ocean::MorphConstants morph = ocean::ComputeMorphConstants(cdlod);
        constexpr float k_PatchScale = 64.0f;

        const float start = k_PatchScale * morph.StartPerScale;
        const float end = start + k_PatchScale / morph.InvRangePerScale;
        EXPECT_NEAR(start, k_PatchScale * 1.4f * 1.65f, 1e-3f);
        EXPECT_NEAR(end, 2.0f * k_PatchScale * 1.4f, 1e-3f);
    }

    TEST(OceanFrameDataTest, CascadeValuesPackIntoTwoFloat4s)
    {
        ocean::OceanSettings settings{};
        settings.Sea.CascadeEnabled[3] = false;
        ocean::CascadeTerms cascades{};
        cascades.LengthScales = { 1050.0f, 716.0f, 78.0f, 8.6f, 0.96f };
        const ViewFrame view = ocean::BuildViewFrame(TestCamera(), settings.Temporal, 0u, ViewHistory{});
        const ocean::HostViewParameters parameters = ocean::BuildViewParameters(view, TestCamera(), 0.0, settings,
            cascades, ocean::FoamViewTerms{}, ocean::LightingTerms{});

        EXPECT_FLOAT_EQ(parameters.LengthScales[0].x, 1050.0f);
        EXPECT_FLOAT_EQ(parameters.LengthScales[1].x, 0.96f);
        EXPECT_FLOAT_EQ(parameters.LengthScales[1].y, 0.0f);
        EXPECT_FLOAT_EQ(parameters.CascadeWeights[0].w, 0.0f);
        EXPECT_FLOAT_EQ(parameters.CascadeWeights[0].z, 1.0f);
    }
}
