#include "SphereRifts.hpp"
#include "SphereConstants.hpp"
#include "SphereMesh.hpp"
#include "MantleSources.hpp"
#include "SphereTypes.hpp"
#include "geo/Healpix.hpp"
#include "math/Batch.hpp"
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
    using math::Double3;

    namespace
    {
        constexpr uint32_t k_HeatCoarseOrder = 4u;
        constexpr double k_ContinentThickKm = 25.0;
        constexpr double k_InsulationSigmaKm = 1500.0;
        constexpr double k_HeatResetKm = 3000.0;
        constexpr double k_WalkStepKm = 100.0;
        constexpr double k_WalkLookKm = 400.0;
        constexpr double k_WalkSampleKm = 50.0;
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
            std::vector<Double3> Points;
            bool ReachedOcean;
        };

        void BuildInsulationWeights(HeatRiftState& state, double planet_radius_km);
        void MeanLandStiffness(std::span<const float> thickness_km,
                               std::span<const float> trait_mass,
                               uint32_t shift,
                               std::span<double> out_stiffness) noexcept;

        double Smoothstep(double edge0, double edge1, double x) noexcept
        {
            const double t = std::clamp((x - edge0) / (edge1 - edge0), 0.0, 1.0);
            return t * t * (3.0 - (2.0 * t));
        }

        double SampleHeatAt(const HeatRiftState& state, Double3 dir) noexcept
        {
            const uint64_t idx = geo::HealpixNestedIndex(dir, state.CoarseOrder);
            return state.Heat[static_cast<size_t>(idx)];
        }

        WalkSample SampleAt(const SphereMeshData& mesh, std::span<const float> thickness_km,
                            std::span<const float> trait_mass, Double3 dir) noexcept
        {
            const uint64_t idx = geo::HealpixNestedIndex(dir, mesh.Order);
            const double t = static_cast<double>(thickness_km[static_cast<size_t>(idx)]);

            if (t <= k_ContinentThickKm)
            {
                return WalkSample{ .Ocean = true, .Stiffness = k_OceanStiffness };
            }

            const double s = std::clamp(static_cast<double>(trait_mass[static_cast<size_t>(idx)]) / t, -1.0, 1.0);
            return WalkSample{ .Ocean = false, .Stiffness = s };
        }

        // Move along the great circle with unit tangent heading; the heading is carried along (parallel transport).
        void StepAlong(Double3& dir, Double3& heading, double km, double planet_radius_km) noexcept
        {
            const double a = km / planet_radius_km;
            const Double3 nextDir = NormalizedOrPole(dir * std::cos(a) + heading * std::sin(a));
            const Double3 nextHeading = NormalizedOrPole(dir * -std::sin(a) + heading * std::cos(a));
            dir = nextDir;
            heading = nextHeading;
        }

        Double3 Turn(Double3 heading, Double3 dir, double angle_rad) noexcept
        {
            return NormalizedOrPole(heading * std::cos(angle_rad) + dir.Cross(heading) * std::sin(angle_rad));
        }

        Double3 RefineNucleationCenter(const SphereMeshData& mesh,
                                     std::span<const float> thickness_km,
                                     std::span<const float> trait_mass,
                                     Double3 coarse_center) noexcept
        {
            const WalkSample centerSample = SampleAt(mesh, thickness_km, trait_mass, coarse_center);
            Double3 bestDir = coarse_center;
            double bestStiff = centerSample.Stiffness;

            const Double3 reference = (std::abs(coarse_center.z) < 0.9) ? Double3{ 0.0, 0.0, 1.0 } : Double3{ 1.0, 0.0, 0.0 };
            const Double3 east = NormalizedOrPole(reference.Cross(coarse_center));
            const std::array<double, 2> radii{ k_NucleationSearchKmA, k_NucleationSearchKmB };

            for (const double radiusKm : radii)
            {
                for (int32_t k = 0; k < 12; ++k)
                {
                    Double3 p = coarse_center;
                    Double3 h = Turn(east, coarse_center, 2.0 * std::numbers::pi * static_cast<double>(k) / 12.0);
                    StepAlong(p, h, radiusKm, mesh.RadiusKm);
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
                         Double3 dir, Double3 heading, double look_km) noexcept
        {
            double sum = 0.0;
            int32_t count = 0;

            for (double d = k_WalkSampleKm; d <= look_km; d += k_WalkSampleKm)
            {
                Double3 p = dir;
                Double3 h = heading;
                StepAlong(p, h, d, mesh.RadiusKm);
                sum += SampleAt(mesh, thickness_km, trait_mass, p).Stiffness;
                ++count;
            }

            return sum / static_cast<double>(count);
        }

        Double3 TurnToWeakest(const SphereMeshData& mesh, std::span<const float> thickness_km, std::span<const float> trait_mass,
                              Double3 dir, Double3 heading) noexcept
        {
            constexpr std::array<double, 5> k_TurnsDeg{ 0.0, -15.0, 15.0, -30.0, 30.0 };
            double bestCost = 1e30;
            Double3 bestHeading = heading;

            for (const double turnDeg : k_TurnsDeg)
            {
                const Double3 candidate = Turn(heading, dir, turnDeg * std::numbers::pi / 180.0);
                const double cost = LookAhead(mesh, thickness_km, trait_mass, dir, candidate, k_WalkLookKm)
                    + k_TurnPenaltyPer30Deg * std::abs(turnDeg) / 30.0;

                if (cost < bestCost)
                {
                    bestCost = cost;
                    bestHeading = candidate;
                }
            }

            return bestHeading;
        }

        // Walk from the centre along the weakest crust until ocean, heat exhaustion, craton arrest, or safety cap.
        WalkResult WalkWeakLine(const SphereMeshData& mesh,
                                std::span<const float> thickness_km,
                                std::span<const float> trait_mass,
                                const HeatRiftState& state,
                                const HeatRiftSpec& spec,
                                Double3 start,
                                Double3 heading,
                                double& stiffness_sum,
                                int32_t& stiffness_count)
        {
            WalkResult result
            {
                .Points = {},
                .ReachedOcean = false,
            };
            Double3 dir = start;
            Double3 h = heading;
            const double heatFloor = k_RiftHeatFloorFrac * spec.Threshold;
            int32_t consecutiveCratonSteps = 0;

            for (double walked = 0.0; walked < k_WalkSafetyMaxKm; walked += k_WalkStepKm)
            {
                h = TurnToWeakest(mesh, thickness_km, trait_mass, dir, h);
                StepAlong(dir, h, k_WalkStepKm, mesh.RadiusKm);
                const WalkSample here = SampleAt(mesh, thickness_km, trait_mass, dir);

                if (here.Ocean)
                {
                    result.Points.push_back(dir);
                    result.ReachedOcean = true;
                    break;
                }

                if ((walked + k_WalkStepKm) > k_WalkMinKm)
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

        double SegmentSwellKernelAt(Double3 start,
                                    Double3 end,
                                    double radius_km,
                                    Double3 query,
                                    double planet_radius_km) noexcept
        {
            const double eps = 1.0 - std::cos(radius_km / planet_radius_km);
            const double minSwellEps = k_DynamicTopoFlowMinEps * DynamicTopoEpsScale(planet_radius_km);
            const double invSwellEps = 1.0 / std::max(eps, minSwellEps);
            const double arcAngle = std::acos(std::clamp(start.Dot(end), -1.0, 1.0));
            const double stepMax = k_MantleArcSpacingPerRadius * (radius_km / planet_radius_km);
            const int32_t sampleCount = (arcAngle > 1e-9)
                ? (std::max(1, static_cast<int32_t>(std::ceil(arcAngle / stepMax))) + 1)
                : 1;
            const Double3 axis = (sampleCount > 1) ? NormalizedOrPole(start.Cross(end)) : Double3{ 0.0, 0.0, 1.0 };
            const double stepRad = (sampleCount > 1) ? (arcAngle / static_cast<double>(sampleCount - 1)) : 0.0;

            double swellNearest = 0.0;

            for (int32_t k = 0; k < sampleCount; ++k)
            {
                const double angle = stepRad * static_cast<double>(k);
                const Double3 p = start * std::cos(angle) + axis.Cross(start) * std::sin(angle);
                const double oneMinusCos = std::max(1.0 - query.Dot(p), 0.0);
                swellNearest = std::max(swellNearest, std::exp(-oneMinusCos * invSwellEps));
            }

            return swellNearest;
        }

        // The Gaussian weight of each coarse cell around each other one. The directions never change.
        void BuildInsulationWeights(HeatRiftState& state, double planet_radius_km)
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
                    const double d = GeodesicKm(state.CoarseDirs[c], state.CoarseDirs[o], planet_radius_km);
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

        // The mean stiffness of the continent in each coarse cell, 0 where there is none. The cells of a coarse cell are
        // consecutive, and from order 5 on their count is a multiple of 4: no tail.
        void MeanLandStiffness(std::span<const float> thickness_km,
                               std::span<const float> trait_mass,
                               uint32_t shift,
                               std::span<double> out_stiffness) noexcept
        {
            using Lanes = math::Batch<float, 4>;
            const size_t cellsPerCoarse = size_t{ 1u } << shift;
            const Lanes zero = Lanes::Replicate(0.0f);
            const Lanes landThickness = Lanes::Replicate(static_cast<float>(k_ContinentThickKm));

            for (size_t c = 0u; c < out_stiffness.size(); ++c)
            {
                const size_t first = c << shift;
                Lanes crust = zero;
                Lanes stiffCrust = zero;

                for (size_t i = first; i < first + cellsPerCoarse; i += 4u)
                {
                    const Lanes thickness = Lanes::Load(thickness_km.data() + i);
                    const math::BatchMask<4> isLand = thickness.CompareGreater(landThickness);
                    crust = crust + math::Select(isLand, zero, thickness);
                    stiffCrust = stiffCrust + math::Select(isLand, zero, Lanes::Load(trait_mass.data() + i));
                }

                const double crustKm = static_cast<double>(crust.HorizontalSum());
                out_stiffness[c] = (crustKm > 0.0) ? static_cast<double>(stiffCrust.HorizontalSum()) / crustKm : 0.0;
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
            state.CoarseDirs.push_back(geo::HealpixPixelCenter(c, k_HeatCoarseOrder));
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
        std::vector<double> landStiffness(coarseCount, 0.0);

        for (size_t i = 0u; i < static_cast<size_t>(mesh.CellCount); ++i)
        {
            const size_t c = i >> shift;
            cellCount[c] += 1.0;
            landFrac[c] += (static_cast<double>(thickness_km[i]) > k_ContinentThickKm) ? 1.0 : 0.0;
        }

        if (spec.WeakStart > 0.0 && mesh.Order > state.CoarseOrder)
        {
            MeanLandStiffness(thickness_km, trait_mass, shift, landStiffness);
        }

        for (size_t c = 0u; c < coarseCount; ++c)
        {
            landFrac[c] /= std::max(cellCount[c], 1.0);
        }

        // Insulation: the Gaussian-weighted continental fraction around each coarse cell
        if (state.WeightSums.empty())
        {
            BuildInsulationWeights(state, mesh.RadiusKm);
        }

        const double dt = std::max(time_my - state.LastTimeMy, 0.0);
        const double relax = 1.0 - std::exp(-dt / k_MantleHeatTauMy);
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

        // Crust breaks where the heat passes its strength: stiff crust needs more heat than Threshold, weak crust less
        size_t ripest = 0u;
        double mostReady = -1e30;

        for (size_t c = 0u; c < coarseCount; ++c)
        {
            const double ready = state.Heat[c] - (spec.WeakStart * landStiffness[c]);
            const bool canHoldRift = spec.WeakStart == 0.0 || landFrac[c] > 0.5;

            if (canHoldRift && ready > mostReady)
            {
                mostReady = ready;
                ripest = c;
            }
        }

        const double heatPeak = state.Heat[ripest];

        if (mostReady < spec.Threshold || (time_my - state.LastRiftMy) < spec.CooldownMy)
        {
            return 0;
        }

        // The place must sit on continent for a rift to start there
        const Double3 coarseCenter = state.CoarseDirs[ripest];

        if (SampleAt(mesh, thickness_km, trait_mass, coarseCenter).Ocean)
        {
            return 0;
        }

        const Double3 center = RefineNucleationCenter(mesh, thickness_km, trait_mass, coarseCenter);

        // First heading: the weakest straight line through the centre (both ways), over 18 headings in 180 degrees
        const Double3 reference = (std::abs(center.z) < 0.9) ? Double3{ 0.0, 0.0, 1.0 } : Double3{ 1.0, 0.0, 0.0 };
        const Double3 east = NormalizedOrPole(reference.Cross(center));
        double bestScore = 1e30;
        Double3 bestHeading = east;

        for (int32_t k = 0; k < 18; ++k)
        {
            const Double3 h = Turn(east, center, std::numbers::pi * static_cast<double>(k) / 18.0);
            const double score = LookAhead(mesh, thickness_km, trait_mass, center, h, k_WalkLookKm)
                + LookAhead(mesh, thickness_km, trait_mass, center, h * -1.0, k_WalkLookKm);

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
        const WalkResult walkB = WalkWeakLine(mesh, thickness_km, trait_mass, state, spec, center, bestHeading * -1.0,
                                              stiffnessSum, stiffnessCount);
        std::reverse(walkA.Points.begin(), walkA.Points.end());
        const size_t centerIndex = walkA.Points.size();
        std::vector<Double3> line = std::move(walkA.Points);
        line.push_back(center);
        line.insert(line.end(), walkB.Points.begin(), walkB.Points.end());

        std::vector<double> cumDistKm(line.size(), 0.0);

        for (size_t i = 1u; i < line.size(); ++i)
        {
            cumDistKm[i] = cumDistKm[i - 1u] + GeodesicKm(line[i - 1u], line[i], mesh.RadiusKm);
        }

        const double lengthKm = cumDistKm.back();

        // Each segment is packed to its own peak, so scale it down: the whole chain then peaks at SpeedKmPerMy
        const double segmentKm = k_WalkStepKm * static_cast<double>(k_PointsPerSegment);
        const double segmentPeak =
            MantleLinePeakKernel(spec.RadiusKm, std::min(segmentKm, lengthKm), mesh.RadiusKm);
        const double chainPeak =
            MantleLinePeakKernel(spec.RadiusKm, std::max(lengthKm, segmentKm), mesh.RadiusKm);
        const double chainScale = segmentPeak / chainPeak;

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

        if (segmentCount > 0u)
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

                const double kCenter = SegmentSwellKernelAt(line[seg.StartIdx], line[seg.EndIdx], spec.RadiusKm, center,
                                                            mesh.RadiusKm);
                centerSwellKernelSum += seg.SwellWeight * kCenter;
            }

            if (centerSwellKernelSum > 1e-6)
            {
                swellScale = k_RiftSwellKm / centerSwellKernelSum;
            }
        }

        // The pole of two plates that part square to the line from end to end, as fast as the pieces do on average
        const Double3 middle = NormalizedOrPole(line.front() + line.back());
        const Double3 across = NormalizedOrPole(line.front().Cross(line.back()));
        double meanScale = 0.0;

        for (const SegmentInfo& seg : segments)
        {
            meanScale += seg.SpeedScale / static_cast<double>(segments.size());
        }

        const Double3 plateTurn = middle.Cross(across) * (spec.SpeedKmPerMy * meanScale * spec.PlateShare);
        int32_t added = 0;

        for (const SegmentInfo& seg : segments)
        {
            out_sources.push_back(MantleSourceSpec
            {
                .Start = line[seg.StartIdx],
                .End = line[seg.EndIdx],
                .RadiusKm = spec.RadiusKm,
                .UpwellingKmPerMy = spec.SpeedKmPerMy * chainScale * seg.SpeedScale * (1.0 - spec.PlateShare),
                .SwirlKmPerMy = 0.0,
                .DepositKm3PerYr = 0.0,
                .DepositTrait = 0.0,
                .LipFactor = 0.0,
                .SwellKm = seg.SwellWeight * swellScale,
                .DriftAxis = Double3{ 0.0, 0.0, 1.0 },
                .DriftRadPerMy = 0.0,
                .PulsePeriodMy = 0.0,
                .PulsePhaseMy = 0.0,
                .StartMy = time_my,
                .RampInMy = spec.RampMy,
                .EndMy = time_my + k_HeatRiftLifeMy,
                .RampOutMy = k_RiftRampOutMy,
                .PlateTurn = plateTurn,
                .PiecesAfter = static_cast<double>(segments.size()) - 1.0 - static_cast<double>(added),
                .CrackStrain = spec.CrackStrain,
            });
            ++added;
        }

        // A flood basalt erupts over the hot spot as the rift starts (Parana-Etendeka, CAMP)
        const double lipAreaKm2 = std::numbers::pi * std::sqrt(std::numbers::pi)
            * k_LipTrapRadiusKm * k_LipTrapRadiusKm;
        out_sources.push_back(MantleSourceSpec
        {
            .Start = center,
            .End = center,
            .RadiusKm = k_LipTrapRadiusKm,
            .UpwellingKmPerMy = 0.0,
            .SwirlKmPerMy = 0.0,
            .DepositKm3PerYr = (k_LipTrapThickKm / k_LipTrapDurationMy) * lipAreaKm2 / k_YearsPerMy,
            .DepositTrait = k_LipTrapTrait,
            .LipFactor = 1.0,
            .SwellKm = 1.30,
            .DriftAxis = Double3{ 0.0, 0.0, 1.0 },
            .DriftRadPerMy = 0.0,
            .PulsePeriodMy = 0.0,
            .PulsePhaseMy = 0.0,
            .StartMy = time_my + k_LipDelayMy,
            .RampInMy = k_LipTrapRampMy,
            .EndMy = time_my + k_LipDelayMy + k_LipTrapDurationMy + k_LipTrapRampMy,
            .RampOutMy = k_LipTrapRampMy,
            .PlateTurn = Double3{ 0.0, 0.0, 0.0 },
            .PiecesAfter = 0.0,
            .CrackStrain = 0.0,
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
            if (GeodesicKm(state.CoarseDirs[c], center, mesh.RadiusKm) < k_HeatResetKm)
            {
                state.Heat[c] = 0.0;
            }
        }

        return added;
    }

    double StiffnessAhead(const SphereMeshData& mesh,
                          std::span<const float> thickness_km,
                          std::span<const float> trait_mass,
                          const Double3& start,
                          const Double3& heading,
                          double length_km) noexcept
    {
        return LookAhead(mesh, thickness_km, trait_mass, start, heading, length_km);
    }

    std::vector<Double3> TraceWeakLine(const SphereMeshData& mesh,
                                       std::span<const float> thickness_km,
                                       std::span<const float> trait_mass,
                                       const Double3& start,
                                       const Double3& heading,
                                       double length_km)
    {
        std::vector<Double3> points;
        Double3 dir = start;
        Double3 ahead = heading;

        for (double walkedKm = k_WalkStepKm; walkedKm <= length_km; walkedKm += k_WalkStepKm)
        {
            ahead = TurnToWeakest(mesh, thickness_km, trait_mass, dir, ahead);
            StepAlong(dir, ahead, k_WalkStepKm, mesh.RadiusKm);

            if (SampleAt(mesh, thickness_km, trait_mass, dir).Ocean)
            {
                break;
            }

            points.push_back(dir);
        }

        return points;
    }
}
