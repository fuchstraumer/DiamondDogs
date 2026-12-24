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
        constexpr double k_WalkSafetyMaxKm = 3500.0;
        constexpr double k_WalkMinKm = 300.0;
        constexpr double k_RiftHeatFloorFrac = 0.50;
        constexpr double k_RiftCratonStopStiff = 0.45;
        constexpr int32_t k_WalkCratonStopSteps = 3;
        constexpr double k_NucleationSearchKmA = 150.0;
        constexpr double k_NucleationSearchKmB = 300.0;
        constexpr double k_RiftCoreMinScale = 0.25;
        constexpr double k_RiftTipArrestScale = 0.75;
        constexpr double k_DynamicTopoFlowMinEps = 0.03978;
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

        struct WalkResult
        {
            std::vector<Vec3d> Points;
            bool ReachedOcean;
        };

        void BuildInsulationWeights(HeatRiftState& state);

        Vec3d ToVec(const math::Double3& d) noexcept
        {
            return Vec3d{ d.x, d.y, d.z };
        }

        double Smoothstep(double edge0, double edge1, double x) noexcept
        {
            const double t = std::clamp((x - edge0) / (edge1 - edge0), 0.0, 1.0);
            return t * t * (3.0 - (2.0 * t));
        }

        double SampleHeatAt(const HeatRiftState& state, Vec3d dir) noexcept
        {
            const uint64_t idx = geo::HealpixNestedIndex(math::Double3{ dir.X, dir.Y, dir.Z }, state.CoarseOrder);
            return state.Heat[static_cast<size_t>(idx)];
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

        Vec3d RefineNucleationCenter(const SphereMeshData& mesh,
                                     std::span<const float> thickness_km,
                                     std::span<const float> trait_mass,
                                     Vec3d coarse_center) noexcept
        {
            const WalkSample centerSample = SampleAt(mesh, thickness_km, trait_mass, coarse_center);
            Vec3d bestDir = coarse_center;
            double bestStiff = centerSample.Stiffness;

            const Vec3d reference = (std::abs(coarse_center.Z) < 0.9) ? Vec3d{ 0.0, 0.0, 1.0 } : Vec3d{ 1.0, 0.0, 0.0 };
            const Vec3d east = Norm3(Cross3(reference, coarse_center));
            const std::array<double, 2> radii{ k_NucleationSearchKmA, k_NucleationSearchKmB };

            for (const double radiusKm : radii)
            {
                for (int32_t k = 0; k < 12; ++k)
                {
                    Vec3d p = coarse_center;
                    Vec3d h = Turn(east, coarse_center, 2.0 * std::numbers::pi * static_cast<double>(k) / 12.0);
                    StepAlong(p, h, radiusKm);
                    const WalkSample sample = SampleAt(mesh, thickness_km, trait_mass, p);

                    if (!sample.Ocean && sample.Stiffness < bestStiff)
                    {
                        bestStiff = sample.Stiffness;
                        bestDir = p;
                    }
                }
            }

            return bestDir;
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

        // Walk from the centre along the weakest crust until ocean, heat exhaustion, craton arrest, or safety cap.
        WalkResult WalkWeakLine(const SphereMeshData& mesh,
                                std::span<const float> thickness_km,
                                std::span<const float> trait_mass,
                                const HeatRiftState& state,
                                const HeatRiftSpec& spec,
                                Vec3d start,
                                Vec3d heading,
                                double& stiffness_sum,
                                int32_t& stiffness_count)
        {
            WalkResult result
            {
                .Points = {},
                .ReachedOcean = false,
            };
            Vec3d dir = start;
            Vec3d h = heading;
            constexpr std::array<double, 5> k_TurnsDeg{ 0.0, -15.0, 15.0, -30.0, 30.0 };
            const double maxWalkKm = spec.Legacy ? k_WalkMaxKm : k_WalkSafetyMaxKm;
            const double heatFloor = k_RiftHeatFloorFrac * spec.Threshold;
            int32_t consecutiveCratonSteps = 0;

            for (double walked = 0.0; walked < maxWalkKm; walked += k_WalkStepKm)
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
                const WalkSample here = SampleAt(mesh, thickness_km, trait_mass, dir);

                if (here.Ocean)
                {
                    result.Points.push_back(dir);
                    result.ReachedOcean = true;
                    break;
                }

                if (!spec.Legacy && (walked + k_WalkStepKm) > k_WalkMinKm)
                {
                    if (SampleHeatAt(state, dir) < heatFloor)
                    {
                        break;
                    }

                    if (here.Stiffness > k_RiftCratonStopStiff)
                    {
                        ++consecutiveCratonSteps;

                        if (consecutiveCratonSteps >= k_WalkCratonStopSteps)
                        {
                            break;
                        }
                    }
                    else
                    {
                        consecutiveCratonSteps = 0;
                    }
                }

                result.Points.push_back(dir);
                stiffness_sum += here.Stiffness;
                ++stiffness_count;
            }

            return result;
        }

        double SegmentSwellKernelAt(Vec3d start, Vec3d end, double radius_km, Vec3d query) noexcept
        {
            const double eps = 1.0 - std::cos(radius_km / k_PlanetRadiusKm);
            const double invSwellEps = 1.0 / std::max(eps, k_DynamicTopoFlowMinEps);
            const double arcAngle = std::acos(std::clamp(Dot3(start, end), -1.0, 1.0));
            const double stepMax = k_MantleArcSpacingPerRadius * (radius_km / k_PlanetRadiusKm);
            const int32_t sampleCount = (arcAngle > 1e-9)
                ? (std::max(1, static_cast<int32_t>(std::ceil(arcAngle / stepMax))) + 1)
                : 1;
            const Vec3d axis = (sampleCount > 1) ? Norm3(Cross3(start, end)) : Vec3d{ 0.0, 0.0, 1.0 };
            const double stepRad = (sampleCount > 1) ? (arcAngle / static_cast<double>(sampleCount - 1)) : 0.0;

            double swellNearest = 0.0;

            for (int32_t k = 0; k < sampleCount; ++k)
            {
                const double angle = stepRad * static_cast<double>(k);
                const Vec3d p = Add3(Scale3(start, std::cos(angle)), Scale3(Cross3(axis, start), std::sin(angle)));
                const double oneMinusCos = std::max(1.0 - Dot3(query, p), 0.0);
                swellNearest = std::max(swellNearest, std::exp(-oneMinusCos * invSwellEps));
            }

            return swellNearest;
        }

        // The Gaussian weight of each coarse cell around each other one. The directions never change.
        void BuildInsulationWeights(HeatRiftState& state)
        {
            const size_t count = state.CoarseDirs.size();
            const double invTwoSigmaSq = 1.0 / (2.0 * k_InsulationSigmaKm * k_InsulationSigmaKm);
            state.InsulationWeights.resize(count * count);
            state.WeightSums.assign(count, 0.0);

            // w(c, o) and w(o, c) have the same bits, so compute each pair once. Sums still add in ascending o.
            for (size_t c = 0u; c < count; ++c)
            {
                for (size_t o = c; o < count; ++o)
                {
                    const double d = GeodesicKm(state.CoarseDirs[c], state.CoarseDirs[o]);
                    const double w = std::exp(-d * d * invTwoSigmaSq);
                    state.InsulationWeights[((c & ~size_t{ 3u }) * count) + (o * 4u) + (c & 3u)] = w;
                    state.InsulationWeights[((o & ~size_t{ 3u }) * count) + (c * 4u) + (o & 3u)] = w;
                    state.WeightSums[c] += w;

                    if (o != c)
                    {
                        state.WeightSums[o] += w;
                    }
                }
            }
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
            .InsulationWeights = {},
            .WeightSums = {},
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
        if (state.WeightSums.empty())
        {
            BuildInsulationWeights(state);
        }

        const double dt = std::max(time_my - state.LastTimeMy, 0.0);
        const double relax = 1.0 - std::exp(-dt / spec.TauMy);
        state.LastTimeMy = time_my;

        // One cell per lane, each with its whole sum. The coarse cell count is a multiple of 4: no tail.
        for (size_t c = 0u; c < coarseCount; c += 4u)
        {
            const double* weights = state.InsulationWeights.data() + c * coarseCount;
            math::DoubleVector landSum = math::DoubleVector::Zero();

            for (size_t o = 0u; o < coarseCount; ++o)
            {
                landSum = math::DoubleVector::Load(weights + o * 4u)
                    .MultiplyAdd(math::DoubleVector::Replicate(landFrac[o]), landSum);
            }

            math::Double4 sums;
            landSum.Store(sums);

            for (size_t lane = 0u; lane < 4u; ++lane)
            {
                const double insulation = sums[lane] / state.WeightSums[c + lane];
                state.Heat[c + lane] += relax * (insulation - state.Heat[c + lane]);
            }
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
        const Vec3d coarseCenter = state.CoarseDirs[hottest];

        if (SampleAt(mesh, thickness_km, trait_mass, coarseCenter).Ocean)
        {
            return 0;
        }

        const Vec3d center = spec.Legacy
            ? coarseCenter
            : RefineNucleationCenter(mesh, thickness_km, trait_mass, coarseCenter);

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
        WalkResult walkA = WalkWeakLine(mesh, thickness_km, trait_mass, state, spec, center, bestHeading,
                                        stiffnessSum, stiffnessCount);
        const WalkResult walkB = WalkWeakLine(mesh, thickness_km, trait_mass, state, spec, center, Scale3(bestHeading, -1.0),
                                              stiffnessSum, stiffnessCount);
        std::reverse(walkA.Points.begin(), walkA.Points.end());
        const size_t centerIndex = walkA.Points.size();
        std::vector<Vec3d> line = std::move(walkA.Points);
        line.push_back(center);
        line.insert(line.end(), walkB.Points.begin(), walkB.Points.end());

        std::vector<double> cumDistKm(line.size(), 0.0);

        for (size_t i = 1u; i < line.size(); ++i)
        {
            cumDistKm[i] = cumDistKm[i - 1u] + GeodesicKm(line[i - 1u], line[i]);
        }

        const double lengthKm = cumDistKm.back();

        // Each segment is packed to its own peak, so scale it down: the whole chain then peaks at SpeedKmPerMy
        const double segmentKm = k_WalkStepKm * static_cast<double>(k_PointsPerSegment);
        const double chainScale = MantleLinePeakKernel(spec.RadiusKm, std::min(segmentKm, lengthKm))
            / MantleLinePeakKernel(spec.RadiusKm, std::max(lengthKm, segmentKm));

        struct SegmentInfo
        {
            size_t StartIdx;
            size_t EndIdx;
            double SpeedScale;
            double SwellWeight;
        };

        std::vector<SegmentInfo> segments;

        for (size_t i = 0u; i + 1u < line.size(); i += static_cast<size_t>(k_PointsPerSegment))
        {
            const size_t end = std::min(i + static_cast<size_t>(k_PointsPerSegment), line.size() - 1u);
            segments.push_back(SegmentInfo
            {
                .StartIdx = i,
                .EndIdx = end,
                .SpeedScale = 1.0,
                .SwellWeight = 1.0,
            });
        }

        const size_t segmentCount = segments.size();
        double swellScale = k_RiftSwellKm / static_cast<double>(std::max<size_t>(segmentCount, 1u));

        if (!spec.Legacy && segmentCount > 0u)
        {
            const double centerDistKm = cumDistKm[centerIndex];
            const double armAKm = std::max(centerDistKm, k_WalkStepKm);
            const double armBKm = std::max(lengthKm - centerDistKm, k_WalkStepKm);
            double centerSwellKernelSum = 0.0;

            for (size_t s = 0u; s < segmentCount; ++s)
            {
                SegmentInfo& seg = segments[s];

                // Strength-aware rift core: weak sutures open at full speed; stiff craton cores resist opening.
                double segStiffSum = 0.0;
                int32_t segStiffCount = 0;

                for (size_t p = seg.StartIdx; p <= seg.EndIdx; ++p)
                {
                    const WalkSample sample = SampleAt(mesh, thickness_km, trait_mass, line[p]);

                    if (!sample.Ocean)
                    {
                        segStiffSum += sample.Stiffness;
                        ++segStiffCount;
                    }
                }

                const double segStiff = (segStiffCount > 0)
                    ? (segStiffSum / static_cast<double>(segStiffCount))
                    : 0.0;
                double speedScale = 1.0 - (1.0 - k_RiftCoreMinScale) * Smoothstep(-0.1, 0.7, segStiff);

                if (segmentCount > 1u)
                {
                    if (s == 0u && !walkA.ReachedOcean)
                    {
                        speedScale *= k_RiftTipArrestScale;
                    }

                    if (s + 1u == segmentCount && !walkB.ReachedOcean)
                    {
                        speedScale *= k_RiftTipArrestScale;
                    }
                }

                seg.SpeedScale = speedScale;

                // Taper dynamic-topography swell from peak at the hot center to zero at the rift tips so long rifts
                // do not project a broad 1800 km swell bulge past their ends.
                const double midDistKm = 0.5 * (cumDistKm[seg.StartIdx] + cumDistKm[seg.EndIdx]);
                const double relDist = (midDistKm < centerDistKm)
                    ? ((centerDistKm - midDistKm) / armAKm)
                    : ((midDistKm - centerDistKm) / armBKm);
                const double u = std::clamp(relDist, 0.0, 1.0);
                seg.SwellWeight = 0.5 * (1.0 + std::cos(std::numbers::pi * u));

                const double kCenter = SegmentSwellKernelAt(line[seg.StartIdx], line[seg.EndIdx], spec.RadiusKm, center);
                centerSwellKernelSum += seg.SwellWeight * kCenter;
            }

            if (centerSwellKernelSum > 1e-6)
            {
                swellScale = k_RiftSwellKm / centerSwellKernelSum;
            }
        }

        int32_t added = 0;

        for (const SegmentInfo& seg : segments)
        {
            out_sources.push_back(MantleSourceSpec
            {
                .Start = line[seg.StartIdx],
                .End = line[seg.EndIdx],
                .RadiusKm = spec.RadiusKm,
                .UpwellingKmPerMy = spec.SpeedKmPerMy * chainScale * seg.SpeedScale,
                .SwirlKmPerMy = 0.0,
                .DepositKm3PerYr = 0.0,
                .DepositTrait = 0.0,
                .LipFactor = 0.0,
                .SwellKm = seg.SwellWeight * swellScale,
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
