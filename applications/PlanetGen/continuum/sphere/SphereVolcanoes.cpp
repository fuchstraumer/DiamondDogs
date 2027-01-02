#include "SphereVolcanoes.hpp"
#include "SphereArcPauses.hpp"
#include "SphereConstants.hpp"
#include "SphereNoise.hpp"
#include "SphereTypes.hpp"
#include "geo/Healpix.hpp"
#include "math/Batch.hpp"
#include "math/BatchDouble.hpp"
#include "math/MathDouble.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <vector>

namespace continuum::sphere
{

namespace
{
    using DoubleBatch = math::Batch<double, 4>;
    using math::Double3;

    constexpr float k_NoArcDistKm = 1.0e9f; // Common.slang, k_ArcNoDistKm
    constexpr double k_ArcCrustLimitKm = 78.0;
    constexpr double k_ArcCrustTaperKm = 42.0;
    // Hotspot volcanoes end when the crust has carried them away, not by age.
    constexpr double k_NoEndMy = 1.0e9;

    // Cells where today's even band lays crust, padded to whole batches
    struct ArcCells
    {
        std::vector<uint32_t> Cell;
        std::vector<double> GrowthKmPerMy;
        std::vector<double> ApronKmPerMy;
        std::vector<double> BehindKm; // behind the volcanic front, negative on the trench side
        std::vector<int32_t> IndexOfCell;
        size_t Count;
    };

    struct CollectedLava
    {
        std::vector<double> OfVolcano;   // sum over the cells (km/My)
        std::vector<double> SupplyOfArc; // for each arc cell, the supply of the volcanoes around it
    };

    struct NearCell
    {
        uint32_t Cell;
        double DistKm;
    };

    // Finds all cells within a radius of a place, by a flood from the cell of the place
    class NearCells
    {
    public:
        explicit NearCells(const SphereMeshData& mesh_in);
        // The span is valid until the next call. The first one is the cell of the place, however small the radius.
        [[nodiscard]] std::span<const NearCell> Find(const Double3& place, double radius_km);
    private:
        const SphereMeshData& mesh;
        std::vector<uint32_t> seenIn;
        std::vector<NearCell> found;
        uint32_t search;
    };

    struct ConeAxes
    {
        Double3 Long;
        Double3 Short;
    };

    struct ConeShape
    {
        Double3 Center;
        ConeAxes Axes;
        double RadiusKm;
        double Stretch;
        // A shield has straight sides down to k_ConeFoot radii; the others are steep at the vent.
        bool IsShield;
    };

    [[nodiscard]] uint64_t RandomStateAt(uint32_t seed, double time_my) noexcept;
    // Many small ones, few large ones; the mean is 1
    [[nodiscard]] double RandomSize(uint64_t& state) noexcept;
    [[nodiscard]] Double3 MovedBy(const Double3& place, const Double3& along, double angle) noexcept;
    [[nodiscard]] ConeAxes AxesAt(const Double3& place, double angle) noexcept;
    [[nodiscard]] double ArcTaper(double thick_km) noexcept;
    [[nodiscard]] double DistanceKm(const SphereMeshData& mesh, const Double3& a, const Double3& b) noexcept;
    void RideWithCrust(const SphereMeshData& mesh,
                       std::span<const float> vel_km_per_my,
                       double elapsed_my,
                       std::vector<Volcano>& io_volcanoes) noexcept;
    [[nodiscard]] ArcCells FindArcCells(const VolcanoLaw& law, const VolcanoFields& fields);
    // Lava that each volcano gets against an even arc, padded to whole batches
    [[nodiscard]] std::vector<double> SupplyOfVolcanoes(const ArcPauses& pauses, std::span<const Volcano> volcanoes);
    // A new volcano goes on with the pattern of its nearest older neighbour, or else the coast would drift through the pattern.
    [[nodiscard]] Double3 PatternAt(const SphereMeshData& mesh, const Double3& place, std::span<const Volcano> older) noexcept;
    void KeepVolcanoesOnArcs(const SphereMeshData& mesh,
                             const ArcCells& arcs,
                             double time_my,
                             std::vector<Volcano>& io_volcanoes) noexcept;
    void StartArcVolcanoes(const SphereMeshData& mesh,
                           const ArcCells& arcs,
                           double time_my,
                           uint64_t& random,
                           NearCells& near,
                           std::vector<Volcano>& io_volcanoes);
    void StartHotspotVolcanoes(const SphereMeshData& mesh,
                               std::span<const MantleSourceSpec> sources,
                               const VolcanoLaw& law,
                               std::span<const float> vel_km_per_my,
                               double time_my,
                               uint64_t& random,
                               std::vector<Volcano>& io_volcanoes);
    // Gives each volcano the lava of the arc around it, times its supply.
    [[nodiscard]] CollectedLava CollectArcLava(const ArcCells& arcs,
                                               std::span<const Volcano> volcanoes,
                                               std::span<const double> supply,
                                               NearCells& near);
    void LayArcLava(const SphereMeshData& mesh,
                    const VolcanoFields& fields,
                    const ArcCells& arcs,
                    std::span<const Volcano> volcanoes,
                    const CollectedLava& collected,
                    NearCells& near,
                    VolcanoLava& io_lava);
    void LayHotspotLava(const SphereMeshData& mesh,
                        std::span<const MantleSourceSpec> sources,
                        const VolcanoLaw& law,
                        std::span<const float> thickness_km,
                        std::span<const Volcano> volcanoes,
                        double time_my,
                        NearCells& near,
                        VolcanoLava& io_lava);
    // Height of a cone at each cell: 1 at the vent, 0 at its foot
    void ConeHeights(const SphereMeshData& mesh,
                     const ConeShape& cone,
                     std::span<const NearCell> cells,
                     std::vector<double>& out_heights);
    [[nodiscard]] bool IsHotspot(const MantleSourceSpec& source) noexcept;
    [[nodiscard]] Double3 PlumeAt(const MantleSourceSpec& hotspot, double time_my) noexcept;
}

bool HasVolcanoes(const RunOptions& options) noexcept
{
    return options.ArcGroups > 0.0 || options.HotspotGroups > 0.0;
}

VolcanoLaw MakeVolcanoLaw(const RunOptions& options) noexcept
{
    return VolcanoLaw
    {
        .HasArcs = options.ArcGroups > 0.0,
        .HasHotspots = options.HotspotGroups > 0.0,
        .ArcDepositRate = options.ArcDepositRate,
        .ArcBandWidthKm = options.ArcBandWidthKm,
        .ArcPauses = options.ArcPauses,
        .HotspotScale = options.HotspotScale,
        .HotspotFrequency = options.DriveShape.HotspotFrequency,
        .EruptionOceanShare = options.EruptionOceanShare,
        .EruptionLandScale = options.EruptionLandScale,
        .Seed = options.Seed,
    };
}

void UpdateVolcanoes(const SphereMeshData& mesh,
                     std::span<const MantleSourceSpec> sources,
                     const VolcanoLaw& law,
                     const VolcanoFields& fields,
                     double time_my,
                     VolcanoState& io_state,
                     VolcanoLava& out_lava)
{
    std::vector<Volcano>& volcanoes = io_state.Volcanoes;
    out_lava.PerCell.assign(fields.ThicknessKm.size() * 4u, 0.0f);
    out_lava.ArcKmPerMy = 0.0;
    out_lava.HotspotKmPerMy = 0.0;

    if (io_state.LastMy >= 0.0)
    {
        RideWithCrust(mesh, fields.VelKmPerMy, time_my - io_state.LastMy, volcanoes);
    }

    io_state.LastMy = time_my;
    const auto isOver = [time_my](const Volcano& volcano) -> bool
    {
        return time_my - volcano.BornMy > volcano.LifeMy;
    };
    std::erase_if(volcanoes, isOver);

    uint64_t random = RandomStateAt(law.Seed, time_my);
    NearCells near{ mesh };

    if (law.HasArcs)
    {
        const ArcCells arcs = FindArcCells(law, fields);
        KeepVolcanoesOnArcs(mesh, arcs, time_my, volcanoes);
        StartArcVolcanoes(mesh, arcs, time_my, random, near, volcanoes);
        const std::vector<double> supply = SupplyOfVolcanoes(MakeArcPauses(mesh.RadiusKm, law.ArcPauses, law.Seed), volcanoes);
        const CollectedLava collected = CollectArcLava(arcs, volcanoes, supply, near);
        LayArcLava(mesh, fields, arcs, volcanoes, collected, near, out_lava);
    }

    if (law.HasHotspots)
    {
        StartHotspotVolcanoes(mesh, sources, law, fields.VelKmPerMy, time_my, random, volcanoes);
        LayHotspotLava(mesh, sources, law, fields.ThicknessKm, volcanoes, time_my, near, out_lava);
    }
}

namespace
{
    NearCells::NearCells(const SphereMeshData& mesh_in) :
        mesh{ mesh_in },
        seenIn(static_cast<size_t>(mesh_in.CellCount), 0u),
        found{},
        search{ 0u }
    {}

    std::span<const NearCell> NearCells::Find(const Double3& place, double radius_km)
    {
        found.clear();
        ++search;
        const math::DoubleVector center = math::ToDoubleVector(place);
        const auto distanceTo = [&](uint32_t cell) -> double
        {
            const math::DoubleVector apart = math::ToDoubleVector(mesh.CellDirs[cell]) - center;
            return mesh.RadiusKm * std::sqrt(apart.Dot<3>(apart));
        };
        const uint32_t home = static_cast<uint32_t>(geo::HealpixNestedIndex(place, mesh.Order));
        seenIn[home] = search;
        found.push_back(NearCell{ .Cell = home, .DistKm = distanceTo(home) });

        // scalar, SIMD exception (b): a flood, each cell depends on those before it
        for (size_t i = 0u; i < found.size(); ++i)
        {
            const std::span<const int32_t> ring = std::span{ mesh.CellRing }.subspan(size_t{ found[i].Cell } * 8u, 8u);

            for (const int32_t next : ring)
            {
                const uint32_t cell = static_cast<uint32_t>(next);

                if (seenIn[cell] == search)
                {
                    continue;
                }

                seenIn[cell] = search;
                const double distKm = distanceTo(cell);

                if (distKm <= radius_km)
                {
                    found.push_back(NearCell{ .Cell = cell, .DistKm = distKm });
                }
            }
        }

        return found;
    }

    uint64_t RandomStateAt(uint32_t seed, double time_my) noexcept
    {
        const uint64_t moment = static_cast<uint64_t>(std::llround(time_my * 1000.0));
        return MixSeed64((static_cast<uint64_t>(seed) << 32u) ^ moment ^ 0x766f6c63616e6f00ull);
    }

    double RandomSize(uint64_t& state) noexcept
    {
        // scalar, SIMD exception (b): only for the few volcanoes that start
        const double radius = std::sqrt(-2.0 * std::log(1.0 - SeedUniform(state)));
        const double normal = radius * std::cos(2.0 * std::numbers::pi * SeedUniform(state));
        return std::exp((k_VolcanoSizeSpread * normal) - (0.5 * k_VolcanoSizeSpread * k_VolcanoSizeSpread));
    }

    Double3 MovedBy(const Double3& place, const Double3& along, double angle) noexcept
    {
        const math::DoubleVector moved = math::ToDoubleVector(along).MultiplyAdd(
            math::DoubleVector::Replicate(angle),
            math::ToDoubleVector(place));
        return math::FromDoubleVector<Double3>(moved.Normalize<3>());
    }

    ConeAxes AxesAt(const Double3& place, double angle) noexcept
    {
        using math::DoubleVector;
        const DoubleVector up = math::ToDoubleVector(place);
        const DoubleVector pole = (std::abs(place.z) < 0.9)
            ? DoubleVector{ 0.0, 0.0, 1.0, 0.0 }
            : DoubleVector{ 1.0, 0.0, 0.0, 0.0 };
        const DoubleVector east = pole.Cross(up).Normalize<3>();
        const DoubleVector north = up.Cross(east);
        const math::DoubleSinCosResult trig = math::SinCos(DoubleVector::Replicate(angle));
        return ConeAxes
        {
            .Long = math::FromDoubleVector<Double3>((east * trig.Cos) + (north * trig.Sin)),
            .Short = math::FromDoubleVector<Double3>((north * trig.Cos) - (east * trig.Sin)),
        };
    }

    double ArcTaper(double thick_km) noexcept
    {
        return std::clamp((k_ArcCrustLimitKm - thick_km) / k_ArcCrustTaperKm, 0.0, 1.0);
    }

    double DistanceKm(const SphereMeshData& mesh, const Double3& a, const Double3& b) noexcept
    {
        const math::DoubleVector apart = math::ToDoubleVector(a) - math::ToDoubleVector(b);
        return mesh.RadiusKm * std::sqrt(apart.Dot<3>(apart));
    }

    void RideWithCrust(const SphereMeshData& mesh,
                       std::span<const float> vel_km_per_my,
                       double elapsed_my,
                       std::vector<Volcano>& io_volcanoes) noexcept
    {
        for (Volcano& volcano : io_volcanoes)
        {
            const size_t cell = static_cast<size_t>(geo::HealpixNestedIndex(volcano.Direction, mesh.Order));
            const float* vel = &vel_km_per_my[cell * 4u];
            const Double3 along{ static_cast<double>(vel[0]), static_cast<double>(vel[1]), static_cast<double>(vel[2]) };
            volcano.Direction = MovedBy(volcano.Direction, along, elapsed_my / mesh.RadiusKm);
        }
    }

    ArcCells FindArcCells(const VolcanoLaw& law, const VolcanoFields& fields)
    {
        using FloatBatch = math::Batch<float, math::k_FloatLanes>;
        using FloatMask = math::BatchMask<math::k_FloatLanes>;
        using Interleaved2 = math::Interleaved2<math::k_FloatLanes>;
        using Interleaved4 = math::Interleaved4<math::k_FloatLanes>;

        constexpr size_t k_Lanes = static_cast<size_t>(math::k_FloatLanes);
        constexpr uint32_t k_AllLanes = (uint32_t{ 1 } << math::k_FloatLanes) - 1u;
        const size_t nCells = fields.ThicknessKm.size();
        ArcCells arcs{};
        arcs.IndexOfCell.assign(nCells, -1);
        const FloatBatch zero = FloatBatch::Zero();
        const FloatBatch noArc = FloatBatch::Replicate(0.5f * k_NoArcDistKm);
        const FloatBatch margin = FloatBatch::Replicate(static_cast<float>(k_SeaBasinThickKm));

        for (size_t base = 0u; base < nCells; base += k_Lanes)
        {
            // when the count is not a multiple of k_Lanes, the last group overlaps
            const size_t first = std::min(base, nCells - k_Lanes);
            const Interleaved4 arc = math::LoadInterleaved4<math::k_FloatLanes>(&fields.ArcState[first * 4u]);
            const Interleaved2 ocean = math::LoadInterleaved2<math::k_FloatLanes>(&fields.OceanState[first * 2u]);
            const FloatMask erupts = arc.First.CompareGreater(zero) & arc.Second.CompareLess(noArc) & arc.Third.CompareGreater(zero)
                & FloatBatch::Load(&fields.ThicknessKm[first]).CompareGreater(margin) & ocean.Second.CompareGreaterOrEqual(zero);

            for (uint32_t bits = erupts.LaneBits() & (k_AllLanes << (base - first)); bits != 0u; bits &= bits - 1u)
            {
                const size_t cell = first + static_cast<size_t>(std::countr_zero(bits));
                arcs.IndexOfCell[cell] = static_cast<int32_t>(arcs.Cell.size());
                arcs.Cell.push_back(static_cast<uint32_t>(cell));
            }
        }

        arcs.Count = arcs.Cell.size();
        const size_t padded = (arcs.Count + 3u) & ~size_t{ 3u };
        arcs.GrowthKmPerMy.resize(padded);
        arcs.ApronKmPerMy.resize(padded);
        arcs.BehindKm.resize(padded);

        // The even band and the apron have the same area over a straight arc.
        const double apronArea = (0.5 * std::sqrt(std::numbers::pi) * k_ArcFrontFadeKm) + k_ArcTailKm;
        const double apronPeak = 0.5 * law.ArcDepositRate * law.ArcBandWidthKm * std::sqrt(2.0 * std::numbers::pi) / apronArea;
        const DoubleBatch none = DoubleBatch::Zero();
        const DoubleBatch one = DoubleBatch::Replicate(1.0);
        const DoubleBatch invBand = DoubleBatch::Replicate(1.0 / law.ArcBandWidthKm);
        const DoubleBatch evenPeak = DoubleBatch::Replicate(0.5 * law.ArcDepositRate);
        const DoubleBatch cap = DoubleBatch::Replicate(k_ArcCapKmPerMy);

        for (size_t base = 0u; base < arcs.Count; base += 4u)
        {
            std::array<double, 4> strength{};
            std::array<double, 4> fromPeak{};
            std::array<double, 4> thick{};

            for (size_t lane = 0u; lane < std::min<size_t>(4u, arcs.Count - base); ++lane)
            {
                const size_t cell = arcs.Cell[base + lane];
                strength[lane] = static_cast<double>(fields.ArcState[cell * 4u]);
                fromPeak[lane] = static_cast<double>(fields.ArcState[(cell * 4u) + 1u]) - static_cast<double>(fields.ArcState[(cell * 4u) + 2u]);
                thick[lane] = static_cast<double>(fields.ThicknessKm[cell]);
            }

            const DoubleBatch power = DoubleBatch::Load(strength.data());
            const DoubleBatch away = DoubleBatch::Load(fromPeak.data());
            const DoubleBatch taper = ((DoubleBatch::Replicate(k_ArcCrustLimitKm) - DoubleBatch::Load(thick.data()))
                * DoubleBatch::Replicate(1.0 / k_ArcCrustTaperKm)).Max(none).Min(one);
            const DoubleBatch delta = away * invBand;
            const DoubleBatch even = evenPeak * power * math::Exp(DoubleBatch::Replicate(-0.5) * delta * delta) * taper;
            const DoubleBatch behind = away + DoubleBatch::Replicate(k_ArcFrontBeforePeakKm);
            const DoubleBatch ahead = behind.Min(none) * DoubleBatch::Replicate(1.0 / k_ArcFrontFadeKm);
            const DoubleBatch tail = behind.Max(none) * DoubleBatch::Replicate(-1.0 / k_ArcTailKm);
            const DoubleBatch apron = DoubleBatch::Replicate(apronPeak) * power * math::Exp(tail - (ahead * ahead)) * taper;
            even.Min(cap).Store(&arcs.GrowthKmPerMy[base]);
            apron.Store(&arcs.ApronKmPerMy[base]);
            behind.Store(&arcs.BehindKm[base]);
        }

        return arcs;
    }

    std::vector<double> SupplyOfVolcanoes(const ArcPauses& pauses, std::span<const Volcano> volcanoes)
    {
        constexpr size_t k_Lanes = static_cast<size_t>(math::k_DoubleLanes);
        std::vector<double> supply(((volcanoes.size() + k_Lanes - 1u) / k_Lanes) * k_Lanes, 1.0);

        for (size_t base = 0u; base < volcanoes.size() && pauses.Strength > 0.0; base += k_Lanes)
        {
            std::array<double, k_Lanes> x{};
            std::array<double, k_Lanes> y{};
            std::array<double, k_Lanes> z{};

            for (size_t lane = 0u; lane < std::min(k_Lanes, volcanoes.size() - base); ++lane)
            {
                const Double3& place = volcanoes[base + lane].Pattern;
                x[lane] = place.x;
                y[lane] = place.y;
                z[lane] = place.z;
            }

            ArcSupplyAt(pauses, DoubleBatch::Load(x.data()), DoubleBatch::Load(y.data()), DoubleBatch::Load(z.data())).Store(&supply[base]);
        }

        return supply;
    }

    Double3 PatternAt(const SphereMeshData& mesh, const Double3& place, std::span<const Volcano> older) noexcept
    {
        double nearestKm = k_ArcVolcanoReachKm;
        Double3 pattern = place;

        // scalar, SIMD exception (b): only for the few volcanoes that start
        for (const Volcano& volcano : older)
        {
            const double awayKm = (volcano.Hotspot == k_ArcVolcano) ? DistanceKm(mesh, place, volcano.Direction) : nearestKm;

            if (awayKm < nearestKm)
            {
                nearestKm = awayKm;
                const math::DoubleVector moved = math::ToDoubleVector(volcano.Pattern) + math::ToDoubleVector(place) - math::ToDoubleVector(volcano.Direction);
                pattern = math::FromDoubleVector<Double3>(moved.Normalize<3>());
            }
        }

        return pattern;
    }

    void KeepVolcanoesOnArcs(const SphereMeshData& mesh,
                             const ArcCells& arcs,
                             double time_my,
                             std::vector<Volcano>& io_volcanoes) noexcept
    {
        // scalar, SIMD exception (b): a lookup and a branch for each volcano
        for (Volcano& volcano : io_volcanoes)
        {
            const int32_t arc = arcs.IndexOfCell[geo::HealpixNestedIndex(volcano.Direction, mesh.Order)];

            if (volcano.Hotspot != k_ArcVolcano || arc < 0)
            {
                continue;
            }

            const double behindKm = arcs.BehindKm[static_cast<size_t>(arc)];
            const bool isOnArc = arcs.GrowthKmPerMy[static_cast<size_t>(arc)] >= k_LeastArcKmPerMy
                && behindKm > -mesh.DxKm && behindKm < k_ArcVolcanoMostBehindKm;

            if (isOnArc)
            {
                volcano.LifeMy = time_my - volcano.BornMy + k_ArcVolcanoRestMy;
            }
        }
    }

    void StartArcVolcanoes(const SphereMeshData& mesh,
                           const ArcCells& arcs,
                           double time_my,
                           uint64_t& random,
                           NearCells& near,
                           std::vector<Volcano>& io_volcanoes)
    {
        struct Candidate
        {
            double Order;
            uint32_t Cell;
        };

        std::vector<uint8_t> isTaken(static_cast<size_t>(mesh.CellCount), uint8_t{ 0u });
        const auto takePlace = [&](const Double3& place)
        {
            // The distance counts along the arc, or volcanoes would also fill the ground behind each other.
            const int32_t home = arcs.IndexOfCell[geo::HealpixNestedIndex(place, mesh.Order)];

            for (const NearCell& cell : near.Find(place, k_ArcVolcanoReachKm))
            {
                const int32_t arc = arcs.IndexOfCell[cell.Cell];
                const double acrossKm = (home >= 0 && arc >= 0)
                    ? arcs.BehindKm[static_cast<size_t>(arc)] - arcs.BehindKm[static_cast<size_t>(home)]
                    : 0.0;

                if ((cell.DistKm * cell.DistKm) - (acrossKm * acrossKm) < k_ArcVolcanoApartKm * k_ArcVolcanoApartKm)
                {
                    isTaken[cell.Cell] = uint8_t{ 1u };
                }
            }
        };

        for (const Volcano& volcano : io_volcanoes)
        {
            if (volcano.Hotspot == k_ArcVolcano)
            {
                takePlace(volcano.Direction);
            }
        }

        std::vector<Candidate> candidates;

        // scalar, SIMD exception (b): nearly all cells are taken already
        for (size_t i = 0u; i < arcs.Count; ++i)
        {
            const double behindKm = arcs.BehindKm[i];

            if (isTaken[arcs.Cell[i]] != 0u || arcs.GrowthKmPerMy[i] < k_LeastArcKmPerMy || behindKm < -0.5 * mesh.DxKm)
            {
                continue;
            }

            // The smallest of these is a fair draw with the odds exp(-behind / spread).
            const double wait = -std::log(1.0 - SeedUniform(random));
            const double order = wait * std::exp(std::max(behindKm, 0.0) / k_ArcVolcanoBehindKm);
            candidates.push_back(Candidate{ .Order = order, .Cell = arcs.Cell[i] });
        }

        const auto comesFirst = [](const Candidate& a, const Candidate& b) -> bool
        {
            return (a.Order != b.Order) ? (a.Order < b.Order) : (a.Cell < b.Cell);
        };
        std::ranges::sort(candidates, comesFirst);
        const size_t olderCount = io_volcanoes.size();

        for (const Candidate& candidate : candidates)
        {
            if (isTaken[candidate.Cell] != 0u)
            {
                continue;
            }

            const ConeAxes axes = AxesAt(mesh.CellDirs[candidate.Cell], 2.0 * std::numbers::pi * SeedUniform(random));
            const double offsetKm = 0.4 * mesh.DxKm * SeedUniform(random);
            const Double3 place = MovedBy(mesh.CellDirs[candidate.Cell], axes.Long, offsetKm / mesh.RadiusKm);
            const double size = RandomSize(random);
            const Double3 pattern = PatternAt(mesh, place, std::span<const Volcano>{ io_volcanoes }.first(olderCount));
            io_volcanoes.push_back(Volcano
            {
                .Direction = place,
                .Pattern = pattern,
                .BornMy = time_my,
                .LifeMy = k_ArcVolcanoRestMy,
                .Size = size,
                .Hotspot = k_ArcVolcano,
                .Shape = static_cast<uint32_t>(SeedUniform(random) * 4294967296.0),
            });
            takePlace(place);
        }
    }

    CollectedLava CollectArcLava(const ArcCells& arcs, std::span<const Volcano> volcanoes, std::span<const double> supply, NearCells& near)
    {
        struct Claim
        {
            uint32_t Arc;
            uint32_t Volcano;
            double Weight;
        };

        std::vector<Claim> claims;
        std::vector<double> weightOfArc(arcs.Count, 0.0);
        CollectedLava collected
        {
            .OfVolcano = std::vector<double>(volcanoes.size(), 0.0),
            .SupplyOfArc = std::vector<double>(arcs.Count, 0.0),
        };

        // scalar, SIMD exception (b): sums into cells that many volcanoes share
        for (size_t v = 0u; v < volcanoes.size(); ++v)
        {
            if (volcanoes[v].Hotspot != k_ArcVolcano)
            {
                continue;
            }

            for (const NearCell& cell : near.Find(volcanoes[v].Direction, k_ArcVolcanoReachKm))
            {
                const int32_t arc = arcs.IndexOfCell[cell.Cell];

                if (arc < 0)
                {
                    continue;
                }

                const double weight = volcanoes[v].Size * std::exp(-cell.DistKm / k_ArcVolcanoApartKm);
                weightOfArc[static_cast<size_t>(arc)] += weight;
                collected.SupplyOfArc[static_cast<size_t>(arc)] += weight * supply[v];
                claims.push_back(Claim{ .Arc = static_cast<uint32_t>(arc), .Volcano = static_cast<uint32_t>(v), .Weight = weight });
            }
        }

        for (const Claim& claim : claims)
        {
            collected.OfVolcano[claim.Volcano] += arcs.GrowthKmPerMy[claim.Arc] * claim.Weight / weightOfArc[claim.Arc] * supply[claim.Volcano];
        }

        for (size_t i = 0u; i < arcs.Count; ++i)
        {
            collected.SupplyOfArc[i] = (weightOfArc[i] > 0.0) ? collected.SupplyOfArc[i] / weightOfArc[i] : 1.0;
        }

        return collected;
    }

    void LayArcLava(const SphereMeshData& mesh,
                    const VolcanoFields& fields,
                    const ArcCells& arcs,
                    std::span<const Volcano> volcanoes,
                    const CollectedLava& collected,
                    NearCells& near,
                    VolcanoLava& io_lava)
    {
        double wanted = 0.0;
        double laid = 0.0;
        const auto lay = [&](uint32_t cell, double km_per_my)
        {
            io_lava.PerCell[size_t{ cell } * 4u] += static_cast<float>(km_per_my);
            laid += km_per_my;
        };

        for (size_t i = 0u; i < arcs.Count; ++i)
        {
            wanted += arcs.GrowthKmPerMy[i] * collected.SupplyOfArc[i];
            lay(arcs.Cell[i], (1.0 - k_ArcVolcanoShare) * arcs.ApronKmPerMy[i] * collected.SupplyOfArc[i]);
        }

        std::vector<double> heights;

        for (size_t v = 0u; v < volcanoes.size(); ++v)
        {
            if (collected.OfVolcano[v] <= 0.0)
            {
                continue;
            }

            const ConeShape cone
            {
                .Center = volcanoes[v].Direction,
                .Axes = AxesAt(volcanoes[v].Direction, 0.0),
                .RadiusKm = std::max(k_ArcVolcanoRadiusKm * std::cbrt(volcanoes[v].Size), k_LeastArcConeCells * mesh.DxKm),
                .Stretch = 1.0,
                .IsShield = false,
            };
            const std::span<const NearCell> cells = near.Find(cone.Center, k_ConeFoot * cone.RadiusKm);
            ConeHeights(mesh, cone, cells, heights);
            double sum = 0.0;

            for (size_t i = 0u; i < cells.size(); ++i)
            {
                const size_t cell = cells[i].Cell;
                const double thickKm = static_cast<double>(fields.ThicknessKm[cell]);
                const bool isOpen = thickKm > k_SeaBasinThickKm && fields.OceanState[(cell * 2u) + 1u] >= 0.0f;
                heights[i] = isOpen ? heights[i] * ArcTaper(thickKm) : 0.0;
                sum += heights[i];
            }

            for (size_t i = 0u; i < cells.size() && sum > 0.0; ++i)
            {
                lay(cells[i].Cell, k_ArcVolcanoShare * collected.OfVolcano[v] * heights[i] / sum);
            }
        }

        using FloatBatch = math::Batch<float, math::k_FloatLanes>;

        constexpr size_t k_Lanes = static_cast<size_t>(math::k_FloatLanes);
        // What found no place goes to the others, so the arcs keep the lava of the even band.
        const FloatBatch scale = FloatBatch::Replicate((laid > 0.0) ? static_cast<float>(wanted / laid) : 0.0f);

        for (size_t i = 0u; i < io_lava.PerCell.size(); i += k_Lanes)
        {
            (FloatBatch::Load(&io_lava.PerCell[i]) * scale).Store(&io_lava.PerCell[i]);
        }

        io_lava.ArcKmPerMy = (laid > 0.0) ? wanted : 0.0;
    }

    bool IsHotspot(const MantleSourceSpec& source) noexcept
    {
        return source.PulsePeriodMy > 0.0 && source.LipFactor == 0.0 && source.DepositKm3PerYr > 0.0;
    }

    Double3 PlumeAt(const MantleSourceSpec& hotspot, double time_my) noexcept
    {
        // Mantle.slang, MantlePointPos
        const math::DoubleVector start = math::ToDoubleVector(hotspot.Start);
        const math::DoubleVector side = math::ToDoubleVector(hotspot.DriftAxis).Cross(start);
        const math::DoubleSinCosResult trig = math::SinCos(math::DoubleVector::Replicate(hotspot.DriftRadPerMy * time_my));
        return math::FromDoubleVector<Double3>(((start * trig.Cos) + (side * trig.Sin)).Normalize<3>());
    }

    void StartHotspotVolcanoes(const SphereMeshData& mesh,
                               std::span<const MantleSourceSpec> sources,
                               const VolcanoLaw& law,
                               std::span<const float> vel_km_per_my,
                               double time_my,
                               uint64_t& random,
                               std::vector<Volcano>& io_volcanoes)
    {
        for (size_t s = 0u; s < sources.size(); ++s)
        {
            if (!IsHotspot(sources[s]))
            {
                continue;
            }

            const int32_t hotspot = static_cast<int32_t>(s);
            const Double3 plume = PlumeAt(sources[s], time_my);
            const auto isOfHotspot = [hotspot](const Volcano& volcano) -> bool
            {
                return volcano.Hotspot == hotspot;
            };
            const auto newest = std::ranges::find_last_if(io_volcanoes, isOfHotspot);
            const uint32_t newestShape = newest.empty() ? 0u : newest.front().Shape;

            if (!newest.empty())
            {
                // Its shape bits also say how far the next one stands from it.
                const double draw = (static_cast<double>(newestShape >> 16u) / 32768.0) - 1.0;
                const double apartKm = k_HotspotApartKm * (1.0 + (k_HotspotApartSpread * draw)) / law.HotspotFrequency;

                if (DistanceKm(mesh, plume, newest.front().Direction) < apartKm)
                {
                    continue;
                }
            }

            // Two rows, one on each side of the way that the crust goes
            const size_t home = static_cast<size_t>(geo::HealpixNestedIndex(plume, mesh.Order));
            const float* vel = &vel_km_per_my[home * 4u];
            const math::DoubleVector up = math::ToDoubleVector(plume);
            const math::DoubleVector way{ static_cast<double>(vel[0]), static_cast<double>(vel[1]), static_cast<double>(vel[2]), 0.0 };
            const math::DoubleVector across = up.Cross(way);
            const double speed = std::sqrt(across.Dot<3>(across));
            const Double3 side = (speed > 1.0e-3)
                ? math::FromDoubleVector<Double3>(across * (1.0 / speed))
                : AxesAt(plume, 0.0).Long;
            const uint32_t row = (newestShape & 1u) ^ 1u;
            const double sideKm = ((row != 0u) ? k_HotspotRowKm : -k_HotspotRowKm) * std::lerp(0.5, 1.5, SeedUniform(random));
            const uint32_t bits = static_cast<uint32_t>(SeedUniform(random) * 4294967296.0);
            const double size = RandomSize(random);
            io_volcanoes.push_back(Volcano
            {
                .Direction = MovedBy(plume, side, sideKm / mesh.RadiusKm),
                .Pattern = plume,
                .BornMy = time_my,
                .LifeMy = k_NoEndMy,
                .Size = size,
                .Hotspot = hotspot,
                .Shape = (bits & ~1u) | row,
            });

            // The one before still gets some lava. Older ones are dead.
            int32_t alive = 0;

            for (size_t v = io_volcanoes.size(); v-- > 0u;)
            {
                if (io_volcanoes[v].Hotspot == hotspot && ++alive > 2)
                {
                    io_volcanoes.erase(io_volcanoes.begin() + static_cast<std::ptrdiff_t>(v));
                }
            }
        }
    }

    void LayHotspotLava(const SphereMeshData& mesh,
                        std::span<const MantleSourceSpec> sources,
                        const VolcanoLaw& law,
                        std::span<const float> thickness_km,
                        std::span<const Volcano> volcanoes,
                        double time_my,
                        NearCells& near,
                        VolcanoLava& io_lava)
    {
        std::vector<double> heights;

        for (const Volcano& volcano : volcanoes)
        {
            if (volcano.Hotspot == k_ArcVolcano || static_cast<size_t>(volcano.Hotspot) >= sources.size())
            {
                continue;
            }

            // Mean of the pulses that this replaces (Mantle.slang): EruptionOceanShare of them, or 30 % on thick crust, are large
            const size_t home = static_cast<size_t>(geo::HealpixNestedIndex(volcano.Direction, mesh.Order));
            const bool isThin = thickness_km[home] <= 34.0f;
            const double extra = isThin ? 2.75 * law.EruptionOceanShare : 0.3 * 2.75 * law.EruptionLandScale;
            const MantleSourceSpec& hotspot = sources[static_cast<size_t>(volcano.Hotspot)];
            const double rateKm3PerMy = hotspot.DepositKm3PerYr * k_YearsPerMy * k_HotspotPulseMean * (1.0 + extra) * law.HotspotScale;
            const Double3 plume = PlumeAt(hotspot, time_my);
            const auto feedOf = [&](const Volcano& fed) -> double
            {
                const double far = DistanceKm(mesh, plume, fed.Direction) / k_HotspotFeedKm;
                return 1.0 / (1.0 + (far * far * far * far));
            };
            double allFeed = 0.0;

            for (const Volcano& other : volcanoes)
            {
                allFeed += (other.Hotspot == volcano.Hotspot) ? feedOf(other) : 0.0;
            }

            const double nowKm3PerMy = rateKm3PerMy * feedOf(volcano) / allFeed;
            const double turn = 2.0 * std::numbers::pi * static_cast<double>((volcano.Shape >> 1u) & 0xFFu) / 256.0;
            const double stretch = std::lerp(1.0, 1.5, static_cast<double>((volcano.Shape >> 9u) & 0x7Fu) / 128.0);
            const ConeShape cone
            {
                .Center = volcano.Direction,
                .Axes = AxesAt(volcano.Direction, turn),
                // the short side is the radius over the stretch
                .RadiusKm = std::max(k_HotspotShieldFootKm / k_ConeFoot * std::cbrt(volcano.Size), k_LeastHotspotConeCells * mesh.DxKm * stretch),
                .Stretch = stretch,
                .IsShield = true,
            };
            const std::span<const NearCell> cells = near.Find(cone.Center, k_ConeFoot * cone.RadiusKm * cone.Stretch);
            ConeHeights(mesh, cone, cells, heights);
            // The cell that is nearest to the vent gets the full height, or coarse cells would never see a top.
            const double tall = std::clamp(k_HotspotMeanHeight * std::cbrt(volcano.Size), k_HotspotLeastHeight, k_HotspotMostHeight);
            double sum = 0.0;
            double highest = 0.0;

            for (const double height : heights)
            {
                sum += height;
                highest = std::max(highest, height);
            }

            if (sum <= 0.0)
            {
                continue;
            }

            for (size_t i = 0u; i < cells.size(); ++i)
            {
                float* lava = &io_lava.PerCell[size_t{ cells[i].Cell } * 4u];
                const float height = static_cast<float>(tall * heights[i] / highest);
                lava[1] += static_cast<float>(nowKm3PerMy * heights[i] / (sum * mesh.CellAreaKm2));

                if (height > lava[2])
                {
                    lava[2] = height;
                    lava[3] = static_cast<float>(volcano.Hotspot + 1);
                }
            }

            io_lava.HotspotKmPerMy += nowKm3PerMy / mesh.CellAreaKm2;
        }
    }

    void ConeHeights(const SphereMeshData& mesh,
                     const ConeShape& cone,
                     std::span<const NearCell> cells,
                     std::vector<double>& out_heights)
    {
        const size_t padded = (cells.size() + 3u) & ~size_t{ 3u };
        out_heights.assign(padded, 0.0);
        const math::DoubleVector3x4 center = math::DoubleVector3x4::Replicate(cone.Center);
        const math::DoubleVector3x4 longAxis = math::DoubleVector3x4::Replicate(cone.Axes.Long);
        const math::DoubleVector3x4 shortAxis = math::DoubleVector3x4::Replicate(cone.Axes.Short);
        const math::DoubleVector perLong = math::DoubleVector::Replicate(mesh.RadiusKm / (cone.RadiusKm * cone.Stretch));
        const math::DoubleVector perShort = math::DoubleVector::Replicate(mesh.RadiusKm * cone.Stretch / cone.RadiusKm);
        const double foot = std::exp(-k_ConeFoot);
        const math::DoubleVector footLanes = math::DoubleVector::Replicate(foot);
        const math::DoubleVector scale = math::DoubleVector::Replicate(1.0 / (1.0 - foot));
        const math::DoubleVector none = math::DoubleVector::Replicate(0.0);
        const math::DoubleVector one = math::DoubleVector::Replicate(1.0);
        const math::DoubleVector perFoot = math::DoubleVector::Replicate(1.0 / k_ConeFoot);

        for (size_t base = 0u; base < cells.size(); base += 4u)
        {
            std::array<Double3, 4> places{ cone.Center, cone.Center, cone.Center, cone.Center };

            for (size_t lane = 0u; lane < std::min<size_t>(4u, cells.size() - base); ++lane)
            {
                places[lane] = mesh.CellDirs[cells[base + lane].Cell];
            }

            const math::DoubleVector3x4 apart = math::DoubleVector3x4::Load4Contiguous(places.data()) - center;
            const math::DoubleVector x = apart.Dot(longAxis) * perLong;
            const math::DoubleVector y = apart.Dot(shortAxis) * perShort;
            const math::DoubleVector radii = ((x * x) + (y * y)).Sqrt();
            const math::DoubleVector height = cone.IsShield
                ? (one - (radii * perFoot)).Max(none)
                : ((math::Exp(-radii) - footLanes) * scale).Max(none);
            height.Store(&out_heights[base]);
        }

        out_heights.resize(cells.size());

        // a cone smaller than its cell stands in that cell
        if (!out_heights.empty())
        {
            out_heights[0] = std::max(out_heights[0], 0.05);
        }
    }
}

}
