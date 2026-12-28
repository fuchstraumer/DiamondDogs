#include <gtest/gtest.h>

#include "MantleSchedule.hpp"
#include "SphereOptions.hpp"
#include "SphereTypes.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace
{
    using continuum::sphere::DriveShapeSpec;
    using continuum::sphere::MantleSourceSpec;

    constexpr double k_RadiusKm = 6371.0;
    constexpr std::array<uint32_t, 4> k_Seeds{ 7u, 31415926u, 172902751u, 804129517u };

    double Smooth(double u) noexcept
    {
        const double x = std::clamp(u, 0.0, 1.0);
        return x * x * (3.0 - (2.0 * x));
    }

    // How strongly a source is on at a time, as the shaders compute it
    double Envelope(const MantleSourceSpec& source, double t_my) noexcept
    {
        return Smooth((t_my - source.StartMy) / source.RampInMy) * Smooth((source.EndMy - t_my) / source.RampOutMy);
    }

    // The summed upwelling of all ridges at a time, in ridges of one wave
    double RidgesOn(const std::vector<MantleSourceSpec>& sources, double t_my) noexcept
    {
        double sum = 0.0;

        for (const MantleSourceSpec& source : sources)
        {
            sum += (source.UpwellingKmPerMy > 0.0) ? Envelope(source, t_my) : 0.0;
        }

        return sum;
    }

    // The dials that the waves depend on: the defaults, and hero planet 4 of 2026-12-25
    std::vector<DriveShapeSpec> TestShapes()
    {
        const DriveShapeSpec defaults = continuum::sphere::DefaultRunOptions().DriveShape;
        DriveShapeSpec longFades = defaults;
        longFades.CellCount = 10;
        longFades.WaveMy = 190.0;
        longFades.WaveBlend = 0.75;
        return { defaults, longFades };
    }

    // One wave replaces the other, so about one wave is on at every time, also at the end of a run. The jitter of
    // the switch times moves the sum of six to ten ridges by less than a third.
    TEST(MantleScheduleTests, OneWaveIsOnUntilTheEndOfTheRun)
    {
        for (const DriveShapeSpec& shape : TestShapes())
        {
            for (const double spanMy : { 380.0, 425.0, 445.0, 600.0 })
            {
                double sum = 0.0;

                for (const uint32_t seed : k_Seeds)
                {
                    sum += RidgesOn(continuum::sphere::BuildConvectionCells(seed, spanMy, k_RadiusKm, shape), spanMy);
                }

                const double waves = sum / static_cast<double>(k_Seeds.size() * static_cast<size_t>(shape.CellCount));
                EXPECT_NEAR(waves, 1.0, 0.3) << "cells " << shape.CellCount << ", span " << spanMy;
            }
        }
    }

    // A longer run is the same planet for longer: at every time of the short run, each source of the long run has
    // the same place and strength, or is off.
    TEST(MantleScheduleTests, ALongerRunHasTheSameMantle)
    {
        for (const DriveShapeSpec& shape : TestShapes())
        {
            for (const uint32_t seed : k_Seeds)
            {
                constexpr double k_ShortMy = 400.0;
                const auto inShort = continuum::sphere::BuildConvectionCells(seed, k_ShortMy, k_RadiusKm, shape);
                const auto inLong = continuum::sphere::BuildConvectionCells(seed, 900.0, k_RadiusKm, shape);

                for (double t = 0.0; t <= k_ShortMy; t += 5.0)
                {
                    std::vector<std::array<double, 4>> shortOn;
                    std::vector<std::array<double, 4>> longOn;
                    const auto collect = [t](const std::vector<MantleSourceSpec>& sources, auto& out)
                    {
                        for (const MantleSourceSpec& source : sources)
                        {
                            const double envelope = Envelope(source, t);

                            if (envelope > 0.0)
                            {
                                out.push_back({ source.Start.x, source.Start.y, source.Start.z, envelope });
                            }
                        }
                    };
                    collect(inShort, shortOn);
                    collect(inLong, longOn);
                    ASSERT_EQ(shortOn, longOn) << "seed " << seed << ", " << t << " My";
                }
            }
        }
    }

    // The frequency changes how often a hotspot erupts, and neither its path nor the lava of one pulse.
    TEST(MantleScheduleTests, HotspotFrequencyKeepsTheLavaOfAPulse)
    {
        DriveShapeSpec often = continuum::sphere::DefaultRunOptions().DriveShape;
        const DriveShapeSpec once = often;
        often.HotspotFrequency = 2.5;

        for (const uint32_t seed : k_Seeds)
        {
            const auto rare = continuum::sphere::BuildConvectionCells(seed, 400.0, k_RadiusKm, once);
            const auto dense = continuum::sphere::BuildConvectionCells(seed, 400.0, k_RadiusKm, often);
            ASSERT_EQ(rare.size(), dense.size());
            int32_t hotspots = 0;

            for (size_t i = 0; i < rare.size(); ++i)
            {
                EXPECT_EQ(rare[i].Start.x, dense[i].Start.x);
                EXPECT_EQ(rare[i].DriftRadPerMy, dense[i].DriftRadPerMy);

                if (rare[i].PulsePeriodMy <= 0.0)
                {
                    EXPECT_EQ(rare[i].DepositKm3PerYr, dense[i].DepositKm3PerYr);
                    continue;
                }

                ++hotspots;
                EXPECT_NEAR(rare[i].PulsePeriodMy / dense[i].PulsePeriodMy, 2.5, 1e-9);
                EXPECT_NEAR(dense[i].PulsePeriodMy * dense[i].DepositKm3PerYr,
                            rare[i].PulsePeriodMy * rare[i].DepositKm3PerYr,
                            1e-9);
            }

            EXPECT_EQ(hotspots, once.HotspotCount);
        }
    }
}
