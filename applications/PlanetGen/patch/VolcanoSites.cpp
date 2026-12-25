#include "VolcanoSites.hpp"
#include "PatchTypes.hpp"
#include "geo/Healpix.hpp"
#include "geo/Strata.hpp"
#include "math/MathBits.hpp"
#include "math/MathDouble.hpp"
#include "math/MathWide.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <string_view>
#include <vector>

namespace
{
    using planet::patch::Eruption;
    using planet::patch::EruptionKind;
    using planet::patch::VolcanoSource;

    // A cell counts as active when it erupted less than half a frame step ago.
    constexpr double k_ActiveMy{ 2.5 };
    // Under thicker crust the magma of a hot spot melts the crust and turns rich in silica.
    constexpr double k_ThickCrustKm{ 30.0 }; // same deal: thick crust scales based on planet traits!

    // How one kind of volcanic area behaves. All numbers are our choice, after volcanoes on Earth.
    struct SiteRule
    {
        EruptionKind Kind;
        double SpacingKm;
        // how far the vent of a new volcano lies from the middle of its site
        double WanderKm;
        std::array<double, 2> LifeMy;
        std::array<double, 2> RestMy;
        std::array<double, 2> VolumeKm3;
    };

    // todo-ship: These could be made data-driven, instead of compiled in, so that users could adjust these as
    // they see fit for visdev reasons ^^
    constexpr SiteRule k_ArcRule
    {
        EruptionKind::Stratovolcano,
        65.0,
        14.0,
        { 0.4, 1.1 },
        { 0.2, 1.6 },
        { 70.0, 380.0 }
    };
    
    constexpr SiteRule k_ShieldRule
    {
        EruptionKind::Shield,
        120.0,
        35.0,
        { 0.8, 1.8 },
        { 0.5, 2.0 },
        { 4000.0, 25000.0 }
    };

    constexpr SiteRule k_CalderaRule
    {
        EruptionKind::AshFlow,
        130.0,
        35.0,
        { 0.06, 0.06 },
        { 2.0, 6.0 },
        { 400.0, 1800.0 }
    };

    constexpr SiteRule k_RiftRule
    {
        EruptionKind::Fissure,
        45.0,
        15.0,
        { 0.2, 0.6 },
        { 0.4, 1.6 },
        { 8.0, 60.0 }
    };

    struct Site
    {
        int32_t Cell;
        VolcanoSource Source;
        math::Double3 Direction;
        const SiteRule* Rule;
    };

    struct Candidate
    {
        double Order;
        int32_t Cell;
    };

    // Four sites that are kept, in memory: x, y and z of each, and the cosine of its spacing. A free lane has a cosine of 2, so nothing is close to it.
    struct KeptChunk
    {
        std::array<math::Double4, 3> Directions;
        math::Double4 CosSpacing;
    };

    constexpr double k_FreeLaneCos = 2.0;

    [[nodiscard]] const SiteRule* RuleOf(VolcanoSource source, double crust_km) noexcept;
    // A number in [0, 1) from a cell and a salt
    [[nodiscard]] double Pick(int32_t cell, uint32_t salt) noexcept;
    [[nodiscard]] double Between(const std::array<double, 2>& range, double pick) noexcept;
    // Many small ones, few large ones
    [[nodiscard]] double VolumeBetween(const std::array<double, 2>& range, double pick) noexcept;
    [[nodiscard]] math::Double3 MoveOnSphere(const math::Double3& from,
                               double distance_km,
                               double angle,
                               double planet_radius_km) noexcept;
    [[nodiscard]] math::DoubleVector3x4 HealpixPixelCenters4(
        const std::array<uint64_t, 4>& indices,
        uint32_t order) noexcept;
    [[nodiscard]] KeptChunk EmptyChunk() noexcept;
    [[nodiscard]] bool HasCloseSite(const KeptChunk& chunk, const math::DoubleVector3x4& dir4, math::DoubleVector cos4) noexcept;
    [[nodiscard]] bool IsCloseToKept(
        const std::vector<KeptChunk>& chunks,
        const KeptChunk& tail,
        int32_t tail_count,
        const math::Double3& direction,
        double cos_spacing) noexcept;
    [[nodiscard]] std::vector<Site> PickSites(const planet::patch::ContinuumFrameData& frame);
    void AppendEruptions(const Site& site,
                         double span_my,
                         double planet_radius_km,
                         std::vector<Eruption>& io_eruptions);
}

namespace planet::patch
{
    std::string_view ToString(EruptionKind kind) noexcept
    {
        switch (kind)
        {
        case EruptionKind::Stratovolcano:
            return "stratovolcano";
        case EruptionKind::Shield:
            return "shield";
        case EruptionKind::AshFlow:
            return "ash_flow";
        case EruptionKind::Dome:
            return "dome";
        case EruptionKind::Fissure:
            return "fissure";
        default:
            return "invalid";
        }
    }

    std::vector<Eruption> PlanEruptions(const ContinuumFrameData& frame, double span_my)
    {
        std::vector<Eruption> eruptions;

        for (const Site& site : PickSites(frame))
        {
            AppendEruptions(site, span_my, frame.PlanetRadiusKm, eruptions);
        }

        return eruptions;
    }
}

namespace
{
    const SiteRule* RuleOf(VolcanoSource source, double crust_km) noexcept
    {
        switch (source)
        {
        case VolcanoSource::Arc:
            return &k_ArcRule;
        case VolcanoSource::HotSpot:
            return (crust_km > k_ThickCrustKm) ? &k_CalderaRule : &k_ShieldRule;
        case VolcanoSource::Rift:
            return &k_RiftRule;
        default:
            return nullptr;
        }
    }

    double Pick(int32_t cell, uint32_t salt) noexcept
    {
        constexpr uint32_t k_Salt{ 0x9E3779B9u };
        const uint32_t hash = geo::StrataHash(geo::StrataHash(static_cast<uint32_t>(cell) + 1u) + (salt * k_Salt));
        return static_cast<double>(hash) / 4294967296.0;
    }

    double Between(const std::array<double, 2>& range, double pick) noexcept
    {
        return std::lerp(range[0], range[1], pick);
    }

    double VolumeBetween(const std::array<double, 2>& range, double pick) noexcept
    {
        return range[0] * std::pow(range[1] / range[0], pick);
    }

    math::Double3 MoveOnSphere(const math::Double3& from,
                               double distance_km,
                               double angle,
                               double planet_radius_km) noexcept
    {
        using math::DoubleVector;

        const DoubleVector fromVec = math::ToDoubleVector(from);
        const DoubleVector axis = (std::abs(from.z) < 0.9)
            ? DoubleVector{ 0.0, 0.0, 1.0, 0.0 }
            : DoubleVector{ 1.0, 0.0, 0.0, 0.0 };
        const DoubleVector side = axis.Cross(fromVec).Normalize<3>();
        const DoubleVector up = fromVec.Cross(side);

        const double arc = distance_km / planet_radius_km;
        const math::DoubleSinCosResult trig = math::SinCos(DoubleVector{ arc, angle, 0.0, 0.0 });
        const DoubleVector sinArc = trig.Sin.SplatX();
        const DoubleVector keep = trig.Cos.SplatX();
        const DoubleVector alongSide = sinArc * trig.Cos.SplatY();
        const DoubleVector alongUp = sinArc * trig.Sin.SplatY();

        const DoubleVector moved = keep.MultiplyAdd(fromVec, alongSide.MultiplyAdd(side, alongUp * up));
        return math::FromDoubleVector<math::Double3>(moved.Normalize<3>());
    }

    math::DoubleVector3x4 HealpixPixelCenters4(
        const std::array<uint64_t, 4>& indices,
        uint32_t order) noexcept
    {
        const double invNside = 1.0 / static_cast<double>(uint64_t{ 1 } << order);
        const uint64_t inFaceMask = (uint64_t{ 1 } << (2u * order)) - 1u;
        std::array<uint32_t, 4> faces{};
        std::array<double, 4> x{};
        std::array<double, 4> y{};

        for (size_t lane = 0u; lane < 4u; ++lane)
        {
            // geo::HealpixToFacePixel, inline
            const uint64_t inFace = indices[lane] & inFaceMask;
            faces[lane] = static_cast<uint32_t>(indices[lane] >> (2u * order));
            x[lane] = static_cast<double>(math::CompactBits(inFace));
            y[lane] = static_cast<double>(math::CompactBits(inFace >> 1u));
        }

        const math::DoubleVector half = math::DoubleVector::Replicate(0.5);
        const math::DoubleVector scale = math::DoubleVector::Replicate(invNside);
        return geo::HealpixFaceToDirection4(faces,
                                            (math::DoubleVector::Load(x.data()) + half) * scale,
                                            (math::DoubleVector::Load(y.data()) + half) * scale);
    }

    KeptChunk EmptyChunk() noexcept
    {
        return KeptChunk
        {
            .Directions = {},
            .CosSpacing = { k_FreeLaneCos, k_FreeLaneCos, k_FreeLaneCos, k_FreeLaneCos },
        };
    }

    bool HasCloseSite(const KeptChunk& chunk, const math::DoubleVector3x4& dir4, math::DoubleVector cos4) noexcept
    {
        const math::DoubleVector3x4 directions
        {
            math::DoubleVector::Load(chunk.Directions[0]),
            math::DoubleVector::Load(chunk.Directions[1]),
            math::DoubleVector::Load(chunk.Directions[2]),
        };
        // Because cos is strictly decreasing on [0, pi], cos(min(a, b) / R) == max(cos(a / R), cos(b / R)).
        const math::DoubleVector threshold = math::DoubleVector::Load(chunk.CosSpacing).Max(cos4);
        return directions.Dot(dir4).CompareGreater(threshold).AnyTrue<4>();
    }

    bool IsCloseToKept(
        const std::vector<KeptChunk>& chunks,
        const KeptChunk& tail,
        int32_t tail_count,
        const math::Double3& direction,
        double cos_spacing) noexcept
    {
        const math::DoubleVector3x4 dir4 = math::DoubleVector3x4::Replicate(direction);
        const math::DoubleVector cos4 = math::DoubleVector::Replicate(cos_spacing);

        for (const KeptChunk& chunk : chunks)
        {
            if (HasCloseSite(chunk, dir4, cos4))
            {
                return true;
            }
        }

        return (tail_count > 0) && HasCloseSite(tail, dir4, cos4);
    }

    // Takes the active cells in a random but fixed order, and keeps each one that is far enough from those kept before.
    std::vector<Site> PickSites(const planet::patch::ContinuumFrameData& frame)
    {
        std::vector<Site> kept;

        if (frame.VolcSource.empty() || frame.LastEruptionMy.empty())
        {
            return kept;
        }

        std::vector<Candidate> candidates;

        // the sources that RuleOf has a rule for
        const math::IntVector8 arc = math::IntVector8::Replicate(static_cast<int32_t>(VolcanoSource::Arc));
        const math::IntVector8 spot =
            math::IntVector8::Replicate(static_cast<int32_t>(VolcanoSource::HotSpot));
        const math::IntVector8 rift = math::IntVector8::Replicate(static_cast<int32_t>(VolcanoSource::Rift));
        const math::IntVector8 enumBits = math::IntVector8::Replicate(0xFF);
        const math::DoubleVector now = math::DoubleVector::Replicate(frame.TimeMy);
        const math::DoubleVector activeMy = math::DoubleVector::Replicate(k_ActiveMy);

        for (int32_t cell = 0; cell < frame.CellCount; cell += 8)
        {
            // a HEALPix count is at least 12; when it is not a multiple of 8, the last group overlaps
            const int32_t base = std::min(cell, frame.CellCount - 8);
            // as std::lround and the cast to the 8-bit enum
            const math::IntVector8 source =
                math::FloatVector8::Load(frame.VolcSource.data() + base).RoundHalfAway().ToInt() & enumBits;
            const math::VectorMask8 hasRule =
                source.CompareEqual(arc) | source.CompareEqual(spot) | source.CompareEqual(rift);
            const uint32_t ruleBits = hasRule.LaneBits() & (0xFFu << (cell - base));

            if (ruleBits == 0u)
            {
                continue;
            }

            const float* lastEruption = frame.LastEruptionMy.data() + base;
            const math::DoubleVector ageLow = now - math::DoubleVector::LoadFloat(lastEruption);
            const math::DoubleVector ageHigh = now - math::DoubleVector::LoadFloat(lastEruption + 4);
            const uint32_t activeBits = ageLow.CompareLessOrEqual(activeMy).LaneBits() |
                (ageHigh.CompareLessOrEqual(activeMy).LaneBits() << 4u);

            for (uint32_t bits = ruleBits & activeBits; bits != 0u; bits &= bits - 1u)
            {
                const int32_t active = base + std::countr_zero(bits);
                candidates.push_back(Candidate{ .Order = Pick(active, 1u), .Cell = active });
            }
        }

        const auto comesFirst = [](const Candidate& a, const Candidate& b) -> bool
        {
            return (a.Order != b.Order) ? (a.Order < b.Order) : (a.Cell < b.Cell);
        };
        std::ranges::sort(candidates, comesFirst);

        const int32_t candidateCount = static_cast<int32_t>(std::ssize(candidates));
        // rounded up to whole batches, so that each batch stores its lanes in place
        const size_t directionCount = static_cast<size_t>((candidateCount + 3) & ~3);
        std::vector<double> directionX(directionCount);
        std::vector<double> directionY(directionCount);
        std::vector<double> directionZ(directionCount);

        for (int32_t base = 0; base < candidateCount; base += 4)
        {
            std::array<uint64_t, 4> batch{};
            const int32_t count = std::min(4, candidateCount - base);

            for (int32_t lane = 0; lane < count; ++lane)
            {
                batch[static_cast<size_t>(lane)] = static_cast<uint64_t>(candidates[static_cast<size_t>(base + lane)].Cell);
            }

            const math::DoubleVector3x4 batchDirs = HealpixPixelCenters4(batch, frame.Order);
            batchDirs.x.Store(directionX.data() + base);
            batchDirs.y.Store(directionY.data() + base);
            batchDirs.z.Store(directionZ.data() + base);
        }

        std::vector<KeptChunk> keptChunks;
        KeptChunk tail = EmptyChunk();
        int32_t tailCount = 0;

        for (int32_t idx = 0; idx < candidateCount; ++idx)
        {
            const Candidate& candidate = candidates[static_cast<size_t>(idx)];
            const size_t i = static_cast<size_t>(candidate.Cell);
            const VolcanoSource source = static_cast<VolcanoSource>(std::lround(frame.VolcSource[i]));
            const SiteRule* rule = RuleOf(source, frame.ThicknessKm[i]);
            const size_t at = static_cast<size_t>(idx);
            const math::Double3 direction{ directionX[at], directionY[at], directionZ[at] };
            const double cosSpacing = std::cos(rule->SpacingKm / frame.PlanetRadiusKm);

            if (!IsCloseToKept(keptChunks, tail, tailCount, direction, cosSpacing))
            {
                kept.push_back(Site{ .Cell = candidate.Cell, .Source = source, .Direction = direction, .Rule = rule });

                const size_t lane = static_cast<size_t>(tailCount);

                for (size_t axis = 0u; axis < 3u; ++axis)
                {
                    tail.Directions[axis][lane] = direction[axis];
                }

                tail.CosSpacing[lane] = cosSpacing;
                ++tailCount;

                if (tailCount == 4)
                {
                    keptChunks.push_back(tail);
                    tail = EmptyChunk();
                    tailCount = 0;
                }
            }
        }

        return kept;
    }

    void AppendEruptions(const Site& site,
                         double span_my,
                         double planet_radius_km,
                         std::vector<Eruption>& io_eruptions)
    {
        constexpr uint32_t k_SaltsPerRound{ 8u };
        const SiteRule& rule = *site.Rule;
        // starts inside a round, so that the sites are out of step
        double timeMy = -Pick(site.Cell, 2u) * (rule.LifeMy[1] + rule.RestMy[1]);

        for (uint32_t round = 1u; timeMy < span_my; ++round)
        {
            const uint32_t salt = round * k_SaltsPerRound;
            const double lifeMy = Between(rule.LifeMy, Pick(site.Cell, salt));
            const double pick = Pick(site.Cell, salt + 1u);
            const double wanderKm = rule.WanderKm * std::sqrt(Pick(site.Cell, salt + 2u));
            const double angle = 2.0 * std::numbers::pi * Pick(site.Cell, salt + 3u);
            const double restMy = Between(rule.RestMy, Pick(site.Cell, salt + 4u));
            Eruption eruption
            {
                .SiteId = site.Cell,
                .Kind = rule.Kind,
                .Source = site.Source,
                .Direction = MoveOnSphere(site.Direction, wanderKm, angle, planet_radius_km),
                .StartMy = timeMy,
                .EndMy = timeMy + lifeMy,
                .VolumeKm3 = VolumeBetween(rule.VolumeKm3, pick),
                .SinkM = 0.0,
                .SinkRadiusKm = 0.0,
            };

            if (rule.Kind == EruptionKind::AshFlow)
            {
                eruption.SinkRadiusKm = std::lerp(11.0, 26.0, pick);
                const double areaKm2 = std::numbers::pi * eruption.SinkRadiusKm * eruption.SinkRadiusKm;
                eruption.SinkM = 1000.0 * eruption.VolumeKm3 / areaKm2;

                // later, smaller flows of rhyolite fill part of the hole
                Eruption dome = eruption;
                dome.Kind = EruptionKind::Dome;
                dome.StartMy = eruption.EndMy + 0.1;
                dome.EndMy = dome.StartMy + std::lerp(0.4, 1.0, Pick(site.Cell, salt + 5u));
                dome.VolumeKm3 = eruption.VolumeKm3 * std::lerp(0.08, 0.25, Pick(site.Cell, salt + 6u));
                const double domeKm = 0.4 * eruption.SinkRadiusKm;
                const double domeAngle = 2.0 * std::numbers::pi * Pick(site.Cell, salt + 7u);
                dome.Direction = MoveOnSphere(eruption.Direction, domeKm, domeAngle, planet_radius_km);
                dome.SinkM = 0.0;
                dome.SinkRadiusKm = 0.0;

                if (dome.EndMy > 0.0)
                {
                    io_eruptions.push_back(dome);
                }
            }

            if (eruption.EndMy > 0.0)
            {
                io_eruptions.push_back(eruption);
            }

            timeMy += lifeMy + restMy;
        }
    }
}
