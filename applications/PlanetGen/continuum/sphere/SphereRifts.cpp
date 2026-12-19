#include "SphereRifts.hpp"
#include "SphereConstants.hpp"
#include "SphereMesh.hpp"
#include "SphereScene.hpp"
#include "SphereTypes.hpp"
#include "geo/Healpix.hpp"
#include "math/MathDouble.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <utility>
#include <vector>

namespace continuum::sphere
{
    namespace
    {
        constexpr uint32_t k_HeatCoarseOrder = 4u;
        constexpr double k_ContinentThickKm = 25.0;
        constexpr double k_InsulationSigmaKm = 1500.0;
        constexpr double k_HeatResetKm = 3000.0;
        constexpr double k_WalkStepKm = 100.0;
        constexpr double k_WalkLookKm = 400.0;
        constexpr double k_WalkSampleKm = 50.0;
        constexpr double k_WalkMaxKm = 2000.0;
        constexpr double k_TurnPenaltyPer30Deg = 0.15;
        constexpr double k_OceanStiffness = -1.2;
        constexpr int32_t k_PointsPerSegment = 5;
        constexpr double k_RiftSwellKm = 1.35;
        constexpr double k_RiftRampOutMy = 45.0;
        constexpr double k_LipDelayMy = 5.0;

        struct WalkSample
        {
            bool Ocean;
            double Stiffness;
        };

        Vec3d ToVec(const math::Double3& d) noexcept
        {
            return Vec3d{ d.x, d.y, d.z };
        }

        WalkSample SampleAt(const SphereMeshData& mesh, std::span<const float> thickness_km,
                            std::span<const float> trait_mass, Vec3d dir) noexcept
        {
            const uint64_t idx = geo::HealpixNestedIndex(math::Double3{ dir.X, dir.Y, dir.Z }, mesh.Order);
            const double t = static_cast<double>(thickness_km[static_cast<size_t>(idx)]);

            if (t <= k_ContinentThickKm)
            {
                return WalkSample{ .Ocean = true, .Stiffness = k_OceanStiffness };
            }

            const double s = std::clamp(static_cast<double>(trait_mass[static_cast<size_t>(idx)]) / t, -1.0, 1.0);
            return WalkSample{ .Ocean = false, .Stiffness = s };
        }

        // Move along the great circle with unit tangent heading; the heading is carried along (parallel transport).
        void StepAlong(Vec3d& dir, Vec3d& heading, double km) noexcept
        {
            const double a = km / k_PlanetRadiusKm;
            const Vec3d nextDir = Norm3(Add3(Scale3(dir, std::cos(a)), Scale3(heading, std::sin(a))));
            const Vec3d nextHeading = Norm3(Add3(Scale3(dir, -std::sin(a)), Scale3(heading, std::cos(a))));
            dir = nextDir;
            heading = nextHeading;
        }

        Vec3d Turn(Vec3d heading, Vec3d dir, double angle_rad) noexcept
        {
            return Norm3(Add3(Scale3(heading, std::cos(angle_rad)), Scale3(Cross3(dir, heading), std::sin(angle_rad))));
        }

        double LookAhead(const SphereMeshData& mesh, std::span<const float> thickness_km, std::span<const float> trait_mass,
                         Vec3d dir, Vec3d heading) noexcept
        {
            double sum = 0.0;
            int32_t count = 0;

            for (double d = k_WalkSampleKm; d <= k_WalkLookKm; d += k_WalkSampleKm)
            {
                Vec3d p = dir;
                Vec3d h = heading;
                StepAlong(p, h, d);
                sum += SampleAt(mesh, thickness_km, trait_mass, p).Stiffness;
                ++count;
            }

            return sum / static_cast<double>(count);
        }

        // Walk from the centre along the weakest crust until the walk reaches ocean or k_WalkMaxKm.
        std::vector<Vec3d> WalkWeakLine(const SphereMeshData& mesh, std::span<const float> thickness_km,
                                        std::span<const float> trait_mass, Vec3d start, Vec3d heading,
                                        double& stiffness_sum, int32_t& stiffness_count)
        {
            std::vector<Vec3d> points;
            Vec3d dir = start;
            Vec3d h = heading;
            constexpr std::array<double, 5> k_TurnsDeg{ 0.0, -15.0, 15.0, -30.0, 30.0 };

            for (double walked = 0.0; walked < k_WalkMaxKm; walked += k_WalkStepKm)
            {
                double bestCost = 1e30;
                Vec3d bestHeading = h;

                for (const double turnDeg : k_TurnsDeg)
                {
                    const Vec3d candidate = Turn(h, dir, turnDeg * std::numbers::pi / 180.0);
                    const double cost = LookAhead(mesh, thickness_km, trait_mass, dir, candidate)
                        + k_TurnPenaltyPer30Deg * std::abs(turnDeg) / 30.0;

                    if (cost < bestCost)
                    {
                        bestCost = cost;
                        bestHeading = candidate;
                    }
                }

                h = bestHeading;
                StepAlong(dir, h, k_WalkStepKm);
                points.push_back(dir);
                const WalkSample here = SampleAt(mesh, thickness_km, trait_mass, dir);

                if (here.Ocean)
                {
                    break;
                }

                stiffness_sum += here.Stiffness;
                ++stiffness_count;
            }

            return points;
        }
    }

    HeatRiftState MakeHeatRiftState(double start_my)
    {
        HeatRiftState state
        {
            .CoarseOrder = k_HeatCoarseOrder,
            .CoarseDirs = {},
            .Heat = {},
            .LastTimeMy = start_my,
            .LastRiftMy = -1e9,
            .Events = {},
        };
        const uint64_t count = geo::HealpixPixelCount(k_HeatCoarseOrder);
        state.CoarseDirs.reserve(static_cast<size_t>(count));

        for (uint64_t c = 0u; c < count; ++c)
        {
            state.CoarseDirs.push_back(ToVec(geo::HealpixPixelCenter(c, k_HeatCoarseOrder)));
        }

        state.Heat.assign(static_cast<size_t>(count), 0.0);
        return state;
    }

    int32_t UpdateHeatRifts(const SphereMeshData& mesh,
                            std::span<const float> thickness_km,
                            std::span<const float> trait_mass,
                            const HeatRiftSpec& spec,
                            double time_my,
                            HeatRiftState& state,
                            std::vector<MantleSourceSpec>& out_sources)
    {
        const size_t coarseCount = state.CoarseDirs.size();
        const uint32_t shift = 2u * (mesh.Order - state.CoarseOrder);
        std::vector<double> landFrac(coarseCount, 0.0);
        std::vector<double> cellCount(coarseCount, 0.0);

        for (size_t i = 0u; i < static_cast<size_t>(mesh.CellCount); ++i)
        {
            const size_t c = i >> shift;
            cellCount[c] += 1.0;
            landFrac[c] += (static_cast<double>(thickness_km[i]) > k_ContinentThickKm) ? 1.0 : 0.0;
        }

        for (size_t c = 0u; c < coarseCount; ++c)
        {
            landFrac[c] /= std::max(cellCount[c], 1.0);
        }

        // Insulation: the Gaussian-weighted continental fraction around each coarse cell
        const double invTwoSigmaSq = 1.0 / (2.0 * k_InsulationSigmaKm * k_InsulationSigmaKm);
        const double dt = std::max(time_my - state.LastTimeMy, 0.0);
        const double relax = 1.0 - std::exp(-dt / spec.TauMy);
        state.LastTimeMy = time_my;

        for (size_t c = 0u; c < coarseCount; ++c)
        {
            double weightSum = 0.0;
            double landSum = 0.0;

            for (size_t o = 0u; o < coarseCount; ++o)
            {
                const double d = GeodesicKm(state.CoarseDirs[c], state.CoarseDirs[o]);
                const double w = std::exp(-d * d * invTwoSigmaSq);
                weightSum += w;
                landSum += w * landFrac[o];
            }

            const double insulation = landSum / weightSum;
            state.Heat[c] += relax * (insulation - state.Heat[c]);
        }

        size_t hottest = 0u;

        for (size_t c = 1u; c < coarseCount; ++c)
        {
            if (state.Heat[c] > state.Heat[hottest])
            {
                hottest = c;
            }
        }

        const double heatPeak = state.Heat[hottest];

        if (heatPeak < spec.Threshold || (time_my - state.LastRiftMy) < spec.CooldownMy)
        {
            return 0;
        }

        // The hot spot must sit on continent for a rift to start there
        const Vec3d center = state.CoarseDirs[hottest];

        if (SampleAt(mesh, thickness_km, trait_mass, center).Ocean)
        {
            return 0;
        }

        // First heading: the weakest straight line through the centre (both ways), over 18 headings in 180 degrees
        const Vec3d reference = (std::abs(center.Z) < 0.9) ? Vec3d{ 0.0, 0.0, 1.0 } : Vec3d{ 1.0, 0.0, 0.0 };
        const Vec3d east = Norm3(Cross3(reference, center));
        double bestScore = 1e30;
        Vec3d bestHeading = east;

        for (int32_t k = 0; k < 18; ++k)
        {
            const Vec3d h = Turn(east, center, std::numbers::pi * static_cast<double>(k) / 18.0);
            const double score = LookAhead(mesh, thickness_km, trait_mass, center, h)
                + LookAhead(mesh, thickness_km, trait_mass, center, Scale3(h, -1.0));

            if (score < bestScore)
            {
                bestScore = score;
                bestHeading = h;
            }
        }

        double stiffnessSum = 0.0;
        int32_t stiffnessCount = 0;
        std::vector<Vec3d> sideA = WalkWeakLine(mesh, thickness_km, trait_mass, center, bestHeading, stiffnessSum, stiffnessCount);
        const std::vector<Vec3d> sideB = WalkWeakLine(mesh, thickness_km, trait_mass, center, Scale3(bestHeading, -1.0),
                                                      stiffnessSum, stiffnessCount);
        std::reverse(sideA.begin(), sideA.end());
        std::vector<Vec3d> line = std::move(sideA);
        line.push_back(center);
        line.insert(line.end(), sideB.begin(), sideB.end());

        double lengthKm = 0.0;

        for (size_t i = 1u; i < line.size(); ++i)
        {
            lengthKm += GeodesicKm(line[i - 1u], line[i]);
        }

        // Each segment is packed to its own peak, so scale it down: the whole chain then peaks at SpeedKmPerMy
        const double segmentKm = k_WalkStepKm * static_cast<double>(k_PointsPerSegment);
        const double chainScale = MantleLinePeakKernel(spec.RadiusKm, std::min(segmentKm, lengthKm))
            / MantleLinePeakKernel(spec.RadiusKm, std::max(lengthKm, segmentKm));
        int32_t added = 0;
        const size_t segmentCount = (line.size() - 1u + static_cast<size_t>(k_PointsPerSegment) - 1u) / static_cast<size_t>(k_PointsPerSegment);
        // The swell kernel is wider than a segment: the segments share one rift swell instead of stacking it
        const double segmentSwellKm = k_RiftSwellKm / static_cast<double>(std::max<size_t>(segmentCount, 1u));

        for (size_t i = 0u; i + 1u < line.size(); i += static_cast<size_t>(k_PointsPerSegment))
        {
            const size_t end = std::min(i + static_cast<size_t>(k_PointsPerSegment), line.size() - 1u);
            out_sources.push_back(MantleSourceSpec
            {
                .Start = line[i],
                .End = line[end],
                .RadiusKm = spec.RadiusKm,
                .UpwellingKmPerMy = spec.SpeedKmPerMy * chainScale,
                .SwirlKmPerMy = 0.0,
                .DepositKm3PerYr = 0.0,
                .DepositTrait = 0.0,
                .LipFactor = 0.0,
                .SwellKm = segmentSwellKm,
                .DriftAxis = Vec3d{ 0.0, 0.0, 1.0 },
                .DriftRadPerMy = 0.0,
                .PulsePeriodMy = 0.0,
                .PulsePhaseMy = 0.0,
                .StartMy = time_my,
                .RampInMy = spec.RampMy,
                .EndMy = time_my + spec.LifeMy,
                .RampOutMy = k_RiftRampOutMy,
            });
            ++added;
        }

        // A flood basalt erupts over the hot spot as the rift starts (Parana-Etendeka, CAMP)
        const double lipAreaKm2 = std::numbers::pi * std::sqrt(std::numbers::pi)
            * k_CycleLipV2BreakupRadiusKm * k_CycleLipV2BreakupRadiusKm;
        out_sources.push_back(MantleSourceSpec
        {
            .Start = center,
            .End = center,
            .RadiusKm = k_CycleLipV2BreakupRadiusKm,
            .UpwellingKmPerMy = 0.0,
            .SwirlKmPerMy = 0.0,
            .DepositKm3PerYr = (k_CycleLipV2BreakupThickKm / k_CycleLipV2DurationMy) * lipAreaKm2 / k_YearsPerMy,
            .DepositTrait = k_CycleLipV2Trait,
            .LipFactor = 1.0,
            .SwellKm = 1.30,
            .DriftAxis = Vec3d{ 0.0, 0.0, 1.0 },
            .DriftRadPerMy = 0.0,
            .PulsePeriodMy = 0.0,
            .PulsePhaseMy = 0.0,
            .StartMy = time_my + k_LipDelayMy,
            .RampInMy = k_CycleLipV2RampMy,
            .EndMy = time_my + k_LipDelayMy + k_CycleLipV2DurationMy + k_CycleLipV2RampMy,
            .RampOutMy = k_CycleLipV2RampMy,
        });
        ++added;

        state.LastRiftMy = time_my;
        state.Events.push_back(RiftEvent
        {
            .TimeMy = time_my,
            .Center = center,
            .HeatPeak = heatPeak,
            .LengthKm = lengthKm,
            .Segments = added - 1,
            .MeanStiffness = (stiffnessCount > 0) ? stiffnessSum / static_cast<double>(stiffnessCount) : 0.0,
        });

        // The heat escapes through the new rift
        for (size_t c = 0u; c < coarseCount; ++c)
        {
            if (GeodesicKm(state.CoarseDirs[c], center) < k_HeatResetKm)
            {
                state.Heat[c] = 0.0;
            }
        }

        return added;
    }
}
