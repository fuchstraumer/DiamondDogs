#include "MantleSources.hpp"
#include "SphereConstants.hpp"
#include "SphereMesh.hpp"
#include "SphereNoise.hpp"
#include "SphereTypes.hpp"
#include "math/MathDouble.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <vector>

namespace continuum::sphere
{

using math::Double3;
using math::DoubleVector;
using math::DoubleVector3x4;

namespace
{
    // Four points in memory: x, y and z of each. Only the registers of a function hold a DoubleVector3x4.
    using StoredPoints = std::array<math::Double4, 3>;

    // The sample points of one mantle source: First rotated about Axis by k * StepRad, k < Count.
    struct MantleArc
    {
        Double3 First;
        Double3 Axis;
        double StepRad;
        int32_t Count;
        double Eps;
    };

    // The flow away from the arc and around it, not scaled
    struct MantleBasis
    {
        DoubleVector3x4 Toward;
        DoubleVector3x4 Around;
    };

    struct ProfilePeak
    {
        double Toward;
        double Around;
    };

    // The sources that are on at each breakpoint of the drive: the terms of time t end at TermEnds[t]
    struct DriveSchedule
    {
        std::vector<math::Double4> Blends;
        std::vector<size_t> TermEnds;
        std::vector<size_t> TermSlots;
        std::vector<math::Double4> TermEnvelopes;
    };

    MantleArc MakeMantleArc(const MantleSourceSpec& spec, double planet_radius_km) noexcept;
    DoubleVector3x4 LoadPoints(const StoredPoints& points) noexcept;
    StoredPoints StorePoints(const DoubleVector3x4& points) noexcept;
    std::vector<Double3> MakeArcPoints(const MantleArc& arc);
    MantleBasis EvaluateMantleBasis(const DoubleVector3x4& dirs,
                                    std::span<const Double3> arc_points,
                                    DoubleVector eps) noexcept;
    ProfilePeak FindProfilePeak(const MantleArc& arc);
    double SourceEnvelope(const MantleSourceSpec& spec, double time_my) noexcept;
    DriveSchedule MakeDriveSchedule(const SphereSceneData& scene,
                                    std::span<const size_t> driving_sources,
                                    double span_my);
    DoubleVector Dot3x4(const DoubleVector3x4& a, const DoubleVector3x4& b) noexcept;
    DoubleVector Length3x4(const DoubleVector3x4& vec) noexcept;
}

double DynamicTopoEpsScale(double planet_radius_km) noexcept
{
    const double earthRadii = planet_radius_km / k_EarthRadiusKm;
    return 1.0 / (earthRadii * earthRadii);
}

double MantleLinePeakKernel(double radius_km, double length_km, double planet_radius_km)
{
    const double angle = length_km / planet_radius_km;
    MantleSourceSpec line{};
    line.Start = Double3{ 1.0, 0.0, 0.0 };
    line.End = Double3{ std::cos(angle), std::sin(angle), 0.0 };
    line.RadiusKm = radius_km;
    return FindProfilePeak(MakeMantleArc(line, planet_radius_km)).Toward;
}

void PackMantleSourceRecords(std::span<const MantleSourceSpec> sources,
                             int32_t reserve,
                             double planet_radius_km,
                             std::vector<float>& out_records)
{
    constexpr size_t k_RecordFloats = size_t{ k_MantleSourceStride } * 4u;
    const size_t slots = std::max<size_t>(sources.size() + static_cast<size_t>(std::max(reserve, 0)), 1u);
    out_records.assign(slots * k_RecordFloats, 0.0f);

    for (size_t s = 0; s < sources.size(); ++s)
    {
        const MantleSourceSpec& spec = sources[s];
        const MantleArc arc = MakeMantleArc(spec, planet_radius_km);
        double upScale = 0.0;
        double swirlScale = 0.0;

        if (spec.UpwellingKmPerMy != 0.0 || spec.SwirlKmPerMy != 0.0)
        {
            const ProfilePeak peak = FindProfilePeak(arc);
            upScale = (spec.UpwellingKmPerMy != 0.0) ? spec.UpwellingKmPerMy / peak.Toward : 0.0;
            swirlScale = (spec.SwirlKmPerMy != 0.0) ? spec.SwirlKmPerMy / peak.Around : 0.0;
        }

        // Gaussian integrates to 2 pi sigma^2; flat-top super-Gaussian exp(-(r^2 / (2 sigma^2))^2) to pi
        // sqrt(pi) sigma^2
        const double sigmaKm = spec.RadiusKm;
        const double footprintAreaKm2 = (spec.LipFactor > 0.0)
            ? (std::numbers::pi * std::sqrt(std::numbers::pi) * sigmaKm * sigmaKm)
            : (2.0 * std::numbers::pi * sigmaKm * sigmaKm);
        const double depositPeak = spec.DepositKm3PerYr * k_YearsPerMy
            / (footprintAreaKm2 * static_cast<double>(arc.Count));
        const double invTwoSigmaSq = (planet_radius_km * planet_radius_km) / (2.0 * sigmaKm * sigmaKm);
        const double mapSign = (spec.UpwellingKmPerMy < 0.0) ? -1.0 : 1.0;

        const bool drifts = arc.Count == 1 && spec.DriftRadPerMy != 0.0;
        const Double3 axis = drifts ? NormalizedOrPole(spec.DriftAxis) : arc.Axis;
        const double axisW = drifts ? spec.DriftRadPerMy : arc.StepRad;

        const std::array<double, k_RecordFloats> record
        {
            arc.First.x, arc.First.y, arc.First.z, static_cast<double>(arc.Count),
            axis.x, axis.y, axis.z, axisW,
            arc.Eps, upScale, swirlScale, 1.0 / arc.Eps,
            depositPeak, spec.DepositTrait, invTwoSigmaSq, mapSign,
            spec.StartMy, spec.RampInMy, spec.EndMy, spec.RampOutMy,
            spec.LipFactor, spec.SwellKm, spec.PulsePeriodMy, spec.PulsePhaseMy,
            spec.PlateTurn.x, spec.PlateTurn.y, spec.PlateTurn.z, spec.PiecesAfter,
            spec.CrackStrain, 0.0, 0.0, 0.0,
        };

        for (size_t f = 0; f < record.size(); ++f)
        {
            out_records[(s * k_RecordFloats) + f] = static_cast<float>(record[f]);
        }
    }
}

std::vector<MantleSourceSpec> SegmentDriveArcs(std::span<const MantleSourceSpec> sources,
                                               uint32_t seed,
                                               const DriveShapeSpec& shape,
                                               double planet_radius_km)
{
    uint64_t state = MixSeed64(static_cast<uint64_t>(seed) ^ 0x7365676d656e74ull);
    const double segmentRad = shape.SegmentDeg * std::numbers::pi / 180.0;
    constexpr double k_MaxGapFrac = 0.08;
    std::vector<MantleSourceSpec> out;
    out.reserve(sources.size() * 4u);

    for (const MantleSourceSpec& src : sources)
    {
        const Double3 a = NormalizedOrPole(src.Start);
        const Double3 b = NormalizedOrPole(src.End);
        const double arcRad = std::acos(std::clamp(a.Dot(b), -1.0, 1.0));
        const bool driveArc = (src.UpwellingKmPerMy != 0.0) && (src.DepositKm3PerYr == 0.0)
            && (arcRad > 0.75 * segmentRad);

        if (!driveArc)
        {
            out.push_back(src);
            continue;
        }

        // The arc's scale (speed per unit of the summed kernel) stays the same for each segment, so the
        // segments together give about the arc's field, times their own strength factor.
        const ProfilePeak whole = FindProfilePeak(MakeMantleArc(src, planet_radius_km));
        const Double3 axis = NormalizedOrPole(a.Cross(b));
        const Double3 ahead = axis.Cross(a);
        const double phase1 = 2.0 * std::numbers::pi * SeedUniform(state);
        const double phase2 = 2.0 * std::numbers::pi * SeedUniform(state);
        const int32_t count = std::max(2, static_cast<int32_t>(std::lround(arcRad / segmentRad)));

        const auto pointAt = [&](double t) noexcept -> Double3
        {
            const double wave = (0.6 * std::sin((std::numbers::pi * t) + phase1))
                + (0.4 * std::sin((2.0 * std::numbers::pi * 1.3 * t) + phase2));
            return NormalizedOrPole(PointOnArc(a, ahead, arcRad * t) + axis * (shape.Bend * arcRad * wave));
        };

        for (int32_t j = 0; j < count; ++j)
        {
            const double t0 =
                (static_cast<double>(j) + (k_MaxGapFrac * SeedUniform(state))) / static_cast<double>(count);
            const double t1 = (static_cast<double>(j + 1) - (k_MaxGapFrac * SeedUniform(state))) /
                              static_cast<double>(count);
            const double strength = 1.0 + (shape.StrengthJitter * ((2.0 * SeedUniform(state)) - 1.0));
            MantleSourceSpec seg = src;
            seg.Start = pointAt(t0);
            seg.End = pointAt(t1);

            const ProfilePeak part = FindProfilePeak(MakeMantleArc(seg, planet_radius_km));
            seg.UpwellingKmPerMy = src.UpwellingKmPerMy * strength * part.Toward / whole.Toward;
            seg.SwirlKmPerMy = (src.SwirlKmPerMy != 0.0)
                ? src.SwirlKmPerMy * strength * part.Around / whole.Around
                : 0.0;
            // The swell kernel is wider than a segment, so the segments share the arc's swell instead of
            // stacking it
            seg.SwellKm = src.SwellKm * strength / static_cast<double>(count);

            // Sources that are on from t = 0 keep their start; the others switch on and off at their own
            // times
            if (src.StartMy > 0.0)
            {
                seg.StartMy =
                    src.StartMy + (shape.TimeJitter * src.RampInMy * ((2.0 * SeedUniform(state)) - 1.0));
            }

            seg.EndMy = src.EndMy + (shape.TimeJitter * src.RampOutMy * ((2.0 * SeedUniform(state)) - 1.0));
            out.push_back(seg);
        }
    }

    return out;
}

std::vector<Double3> EvaluateCellFlow(std::span<const MantleSourceSpec> sources,
                                      double time_my,
                                      std::span<const Double3> dirs,
                                      double planet_radius_km)
{
    std::vector<StoredPoints> blocks(dirs.size() / 4u);
    std::vector<StoredPoints> flow(blocks.size());

    for (size_t i = 0u; i < dirs.size(); ++i)
    {
        for (size_t axis = 0u; axis < 3u; ++axis)
        {
            blocks[i / 4u][axis][i % 4u] = dirs[i][axis];
        }
    }

    for (const MantleSourceSpec& source : sources)
    {
        const double envelope = SourceEnvelope(source, time_my);
        const bool isCell = (source.UpwellingKmPerMy != 0.0 || source.SwirlKmPerMy != 0.0) && source.PlateTurn.Length() == 0.0;

        if (!isCell || envelope <= 0.0)
        {
            continue;
        }

        const MantleArc arc = MakeMantleArc(source, planet_radius_km);
        const ProfilePeak peak = FindProfilePeak(arc);
        const double upScale = envelope * source.UpwellingKmPerMy / peak.Toward;
        const double swirlScale = envelope * source.SwirlKmPerMy / peak.Around;
        const std::vector<Double3> arcPoints = MakeArcPoints(arc);

        for (size_t block = 0u; block < blocks.size(); ++block)
        {
            const MantleBasis basis = EvaluateMantleBasis(LoadPoints(blocks[block]), arcPoints, DoubleVector{ arc.Eps });
            flow[block] = StorePoints(LoadPoints(flow[block]) + basis.Toward * -upScale + basis.Around * swirlScale);
        }
    }

    std::vector<Double3> out(dirs.size());

    for (size_t i = 0u; i < out.size(); ++i)
    {
        const StoredPoints& block = flow[i / 4u];
        out[i] = Double3{ block[0][i % 4u], block[1][i % 4u], block[2][i % 4u] };
    }

    return out;
}

double EvaluatePeakDrive(const SphereMeshData& mesh, const SphereSceneData& scene, double span_my)
{
    // The drive is affine in time between breakpoints, so its largest speed is at a breakpoint. One cell per
    // order-6 cell (nested HEALPix: the first child) is fine enough for sources wider than 100 km.
    const uint32_t sampleOrder = std::min<uint32_t>(mesh.Order, 6u);
    const size_t stride = size_t{ 1 } << (2u * (mesh.Order - sampleOrder));
    // 12 * 4^order samples: always whole groups of four, so there is no tail
    const size_t blockCount = mesh.CellDirs.size() / stride / 4u;
    std::vector<StoredPoints> dirs(blockCount);
    std::vector<StoredPoints> driveA(blockCount);
    std::vector<StoredPoints> driveStep(blockCount);

    for (size_t block = 0; block < blockCount; ++block)
    {
        StoredPoints& dir = dirs[block];
        StoredPoints& from = driveA[block];
        StoredPoints& step = driveStep[block];

        for (size_t lane = 0; lane < 4u; ++lane)
        {
            const size_t i = ((block * 4u) + lane) * stride;

            for (size_t axis = 0; axis < 3u; ++axis)
            {
                dir[axis][lane] = mesh.CellDirs[i][axis];
                from[axis][lane] = scene.DriveA[(i * 4u) + axis];
                step[axis][lane] = scene.DriveB[(i * 4u) + axis] - scene.DriveA[(i * 4u) + axis];
            }
        }
    }

    std::vector<size_t> drivingSources;

    for (size_t s = 0; s < scene.MantleSources.size(); ++s)
    {
        const size_t base = s * k_MantleSourceStride * 4u;

        if (scene.MantleSourceRecords[base + 9u] != 0.0f || scene.MantleSourceRecords[base + 10u] != 0.0f)
        {
            drivingSources.push_back(s);
        }
    }

    const size_t drivingCount = drivingSources.size();
    std::vector<StoredPoints> flow(blockCount * drivingCount);

    for (size_t slot = 0; slot < drivingCount; ++slot)
    {
        const size_t base = drivingSources[slot] * k_MantleSourceStride * 4u;
        const double upScale = scene.MantleSourceRecords[base + 9u];
        const double swirlScale = scene.MantleSourceRecords[base + 10u];
        const MantleArc arc = MakeMantleArc(scene.MantleSources[drivingSources[slot]], mesh.RadiusKm);
        const std::vector<Double3> arcPoints = MakeArcPoints(arc);

        for (size_t block = 0; block < blockCount; ++block)
        {
            const MantleBasis basis = EvaluateMantleBasis(LoadPoints(dirs[block]), arcPoints, DoubleVector{ arc.Eps });
            const DoubleVector3x4 scaled = basis.Toward * -upScale + basis.Around * swirlScale;
            flow[(block * drivingCount) + slot] = StorePoints(scaled);
        }
    }

    const DriveSchedule schedule = MakeDriveSchedule(scene, drivingSources, span_my);
    DoubleVector peak = DoubleVector::Zero();

    // Blocks outside, times inside: the flow of one block stays in the L1 cache
    for (size_t block = 0; block < blockCount; ++block)
    {
        const DoubleVector3x4 r = LoadPoints(dirs[block]);
        const DoubleVector3x4 from = LoadPoints(driveA[block]);
        const DoubleVector3x4 step = LoadPoints(driveStep[block]);
        size_t term = 0;

        for (size_t time = 0; time < schedule.Blends.size(); ++time)
        {
            const math::DoubleVector blend = math::ToDoubleVector(schedule.Blends[time]);
            DoubleVector3x4 v = step.MultiplyAdd(blend, from);

            for (; term < schedule.TermEnds[time]; ++term)
            {
                const math::DoubleVector envelope = math::ToDoubleVector(schedule.TermEnvelopes[term]);
                const StoredPoints& termFlow = flow[(block * drivingCount) + schedule.TermSlots[term]];
                v = v + LoadPoints(termFlow) * envelope;
            }

            peak = Length3x4(v - r * Dot3x4(v, r)).Max(peak);
        }
    }

    return peak.HorizontalMax();
}

namespace
{
    MantleArc MakeMantleArc(const MantleSourceSpec& spec, double planet_radius_km) noexcept
    {
        const Double3 first = NormalizedOrPole(spec.Start);
        const Double3 last = NormalizedOrPole(spec.End);
        const double radiusRad = spec.RadiusKm / planet_radius_km;
        const double arcRad = std::acos(std::clamp(first.Dot(last), -1.0, 1.0));
        const double spacingRad = k_MantleArcSpacingPerRadius * radiusRad;

        MantleArc arc
        {
            .First = first,
            .Axis = Double3{ 0.0, 0.0, 1.0 },
            .StepRad = 0.0,
            .Count = 1,
            .Eps = 1.0 - std::cos(radiusRad),
        };

        if (arcRad < spacingRad)
        {
            return arc;
        }

        arc.Axis = NormalizedOrPole(first.Cross(last));
        arc.Count = static_cast<int32_t>(std::ceil(arcRad / spacingRad)) + 1;
        arc.StepRad = arcRad / static_cast<double>(arc.Count - 1);
        return arc;
    }

    DoubleVector3x4 LoadPoints(const StoredPoints& points) noexcept
    {
        return { DoubleVector::Load(points[0]), DoubleVector::Load(points[1]), DoubleVector::Load(points[2]) };
    }

    StoredPoints StorePoints(const DoubleVector3x4& points) noexcept
    {
        StoredPoints stored;
        points.x.Store(stored[0]);
        points.y.Store(stored[1]);
        points.z.Store(stored[2]);
        return stored;
    }

    std::vector<Double3> MakeArcPoints(const MantleArc& arc)
    {
        const Double3 ahead = arc.Axis.Cross(arc.First);
        std::vector<Double3> points(static_cast<size_t>(arc.Count));

        for (size_t k = 0; k < points.size(); ++k)
        {
            points[k] = PointOnArc(arc.First, ahead, arc.StepRad * static_cast<double>(k));
        }

        return points;
    }

    MantleBasis EvaluateMantleBasis(const DoubleVector3x4& dirs,
                                    std::span<const Double3> arc_points,
                                    DoubleVector eps) noexcept
    {
        const DoubleVector one{ 1.0 };
        DoubleVector3x4 toward{ DoubleVector::Zero(), DoubleVector::Zero(), DoubleVector::Zero() };
        DoubleVector3x4 around = toward;

        for (const Double3& point : arc_points)
        {
            const DoubleVector3x4 p = DoubleVector3x4::Replicate(point);
            const DoubleVector cosGamma = Dot3x4(dirs, p);
            const DoubleVector invDenom = one / (one - cosGamma + eps);
            toward = toward + (p + dirs * -cosGamma) * invDenom;
            around = around + p.Cross(dirs) * invDenom;
        }

        return MantleBasis{ .Toward = toward, .Around = around };
    }

    ProfilePeak FindProfilePeak(const MantleArc& arc)
    {
        // The peak lies on the great circle through the arc's midpoint, normal to the arc (any great circle
        // for a point)
        const double midAngle = 0.5 * arc.StepRad * static_cast<double>(arc.Count - 1);
        const Double3 mid = PointOnArc(arc.First, arc.Axis.Cross(arc.First), midAngle);
        const Double3 reference =
            (std::abs(mid.z) < 0.5) ? Double3{ 0.0, 0.0, 1.0 } : Double3{ 1.0, 0.0, 0.0 };
        const Double3 normal = (arc.Count > 1) ? arc.Axis : NormalizedOrPole(mid.Cross(reference));
        const std::vector<Double3> arcPoints = MakeArcPoints(arc);
        DoubleVector toward = DoubleVector::Zero();
        DoubleVector around = DoubleVector::Zero();

        // Samples 1 to k_MantleProfileSamples - 1. The last group overlaps the one before it
        for (int32_t next = 1; next < k_MantleProfileSamples; next += 4)
        {
            const int32_t first = std::min(next, k_MantleProfileSamples - 4);
            StoredPoints dir;

            for (int32_t lane = 0; lane < 4; ++lane)
            {
                const double gamma = std::numbers::pi * static_cast<double>(first + lane)
                    / static_cast<double>(k_MantleProfileSamples);
                const Double3 r = PointOnArc(mid, normal, gamma);

                for (size_t axis = 0; axis < 3u; ++axis)
                {
                    dir[axis][static_cast<size_t>(lane)] = r[axis];
                }
            }

            const MantleBasis basis = EvaluateMantleBasis(LoadPoints(dir), arcPoints, DoubleVector{ arc.Eps });
            toward = Length3x4(basis.Toward).Max(toward);
            around = Length3x4(basis.Around).Max(around);
        }

        return ProfilePeak{ .Toward = toward.HorizontalMax(), .Around = around.HorizontalMax() };
    }

    double SourceEnvelope(const MantleSourceSpec& spec, double time_my) noexcept
    {
        const double uIn = std::clamp((time_my - spec.StartMy) / std::max(spec.RampInMy, 1e-6), 0.0, 1.0);
        const double uOut = std::clamp((spec.EndMy - time_my) / std::max(spec.RampOutMy, 1e-6), 0.0, 1.0);
        return (uIn * uIn * (3.0 - (2.0 * uIn))) * (uOut * uOut * (3.0 - (2.0 * uOut)));
    }

    DriveSchedule MakeDriveSchedule(const SphereSceneData& scene,
                                    std::span<const size_t> driving_sources,
                                    double span_my)
    {
        std::vector<double> times{ 0.0, span_my, scene.DriveBlendStartMy, scene.DriveBlendEndMy };

        for (const MantleSourceSpec& spec : scene.MantleSources)
        {
            times.insert(
                times.end(),
                { spec.StartMy, spec.StartMy + spec.RampInMy, spec.EndMy - spec.RampOutMy, spec.EndMy });
        }

        // Many sources share their times
        for (double& time : times)
        {
            time = std::clamp(time, 0.0, span_my);
        }

        std::ranges::sort(times);
        const auto repeats = std::ranges::unique(times);
        times.erase(repeats.begin(), repeats.end());

        const double blendMy = scene.DriveBlendEndMy - scene.DriveBlendStartMy;
        DriveSchedule schedule;

        for (const double t : times)
        {
            const double alpha =
                (blendMy > 0.0) ? std::clamp((t - scene.DriveBlendStartMy) / blendMy, 0.0, 1.0) : 0.0;

            for (size_t slot = 0; slot < driving_sources.size(); ++slot)
            {
                const MantleSourceSpec& spec = scene.MantleSources[driving_sources[slot]];
                const double envelope = SourceEnvelope(spec, t);

                // A zero envelope adds only zeros: the flow is finite (Eps > 0)
                if (envelope != 0.0)
                {
                    schedule.TermSlots.push_back(slot);
                    schedule.TermEnvelopes.emplace_back(envelope);
                }
            }

            schedule.Blends.emplace_back(alpha);
            schedule.TermEnds.push_back(schedule.TermSlots.size());
        }

        return schedule;
    }

    // The rounding of Double3::Dot, which rounds the y product first
    DoubleVector Dot3x4(const DoubleVector3x4& a, const DoubleVector3x4& b) noexcept
    {
        return a.z.MultiplyAdd(b.z, a.x.MultiplyAdd(b.x, a.y * b.y));
    }

    DoubleVector Length3x4(const DoubleVector3x4& vec) noexcept
    {
        return Dot3x4(vec, vec).Sqrt();
    }
}

}
