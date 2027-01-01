#include "SphereMud.hpp"
#include "PlanetConstants.hpp"
#include "SphereConstants.hpp"
#include "SphereTypes.hpp"
#include "math/Batch.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numeric>
#include <span>
#include <vector>

namespace continuum::sphere
{

namespace
{
    using FloatBatch = math::Batch<float, math::k_FloatLanes>;
    using IntBatch = math::Batch<int32_t, math::k_FloatLanes>;
    using FourSides = math::InterleavedInts4<math::k_FloatLanes>;

    constexpr uint32_t k_NoPiece = std::numeric_limits<uint32_t>::max();
    // Each round brings the placed mud nearer to all of it, never past it.
    constexpr int32_t k_SpillRounds = 32;
    constexpr double k_SpillDone = 0.999;

    // The rock that each cell sheds in a step, as WearStepCS finds it, but all rock is alike to the waves.
    void FindShedding(const SphereMeshData& mesh, const MudSurface& surface, const MudLaw& law, std::vector<float>& out_shed_km);

    // Crust that is thick, or stands dry: where mud comes from, and the margins that take it. Ocean.slang, DenudeMarginRoom.
    [[nodiscard]] bool IsPiece(const MudSurface& surface, size_t cell) noexcept;
    [[nodiscard]] bool IsSeaFloor(const MudSurface& surface, size_t cell) noexcept;
    [[nodiscard]] double TrenchKm(const MudSurface& surface, size_t cell) noexcept;
    [[nodiscard]] double RoomKm(const MudSurface& surface, const MudLaw& law, size_t cell) noexcept;
    [[nodiscard]] std::span<const uint32_t> SidesOf(const SphereMeshData& mesh, size_t cell) noexcept;

    // Walks over one piece of crust, and sums what it sheds and the room at its edges.
    void CollectPiece(const SphereMeshData& mesh,
                      const MudSurface& surface,
                      const MudLaw& law,
                      uint32_t first_cell,
                      MudMap& io_map);

    // The sea floor beside a piece belongs to it. Ocean.slang, DenudeFootRoom.
    void AddFeet(const SphereMeshData& mesh, const MudSurface& surface, const MudLaw& law, MudMap& io_map);

    // Gives each piece its own mud. What a full one leaves goes to the others, in proportion to the mud that they shed
    // themselves, so that a ridge in the open sea gets none.
    void SharePieces(MudMap& io_map);
}

double SlopeWearPerMy(const SphereMeshData& mesh, const RunOptions& options) noexcept
{
    return options.Wear * k_WearPerMy * std::pow(mesh.DxKm / k_WearCellKm, k_WearCellPower) * planet::GravityInEarths(options.World);
}

MudLaw MakeMudLaw(const SphereMeshData& mesh, const RunOptions& options, double step_my, double rain) noexcept
{
    return MudLaw
    {
        .StepMy = step_my,
        .SlopeWearPerMy = SlopeWearPerMy(mesh, options) * rain,
        .CrustBuoyancy = options.World.CrustBuoyancy,
    };
}

void SolveMud(const SphereMeshData& mesh, const MudSurface& surface, const MudLaw& law, MudMap& out_map)
{
    const size_t nCells = surface.ThicknessKm.size();
    FindShedding(mesh, surface, law, out_map.CellShedKm);
    out_map.PieceOf.assign(nCells, k_NoPiece);
    out_map.ShedKm.clear();
    out_map.RoomKm.clear();
    out_map.ShareOf.clear();

    // scalar, SIMD exception (b): a walk from cell to cell
    for (size_t cell = 0u; cell < nCells; ++cell)
    {
        if (out_map.PieceOf[cell] == k_NoPiece && IsPiece(surface, cell))
        {
            CollectPiece(mesh, surface, law, static_cast<uint32_t>(cell), out_map);
        }
    }

    AddFeet(mesh, surface, law, out_map);

    SharePieces(out_map);
    out_map.LargestShare = out_map.ShareOf.empty() ? 0.0f : std::ranges::max(out_map.ShareOf);
    // for the cells that belong to no piece
    out_map.ShareOf.push_back(0.0f);
    out_map.RoomShare.resize(nCells);
    constexpr size_t k_Lanes = static_cast<size_t>(math::k_FloatLanes);
    const IntBatch last = IntBatch::Replicate(static_cast<int32_t>(out_map.ShareOf.size() - 1u));

    for (size_t first = 0u; first < nCells; first += k_Lanes)
    {
        const IntBatch piece = IntBatch::Load(reinterpret_cast<const int32_t*>(&out_map.PieceOf[first]));
        const IntBatch known = Select(piece.CompareLess(IntBatch::Zero()), piece, last);
        FloatBatch::Gather(out_map.ShareOf.data(), known).Store(&out_map.RoomShare[first]);
    }
}

namespace
{
    void FindShedding(const SphereMeshData& mesh, const MudSurface& surface, const MudLaw& law, std::vector<float>& out_shed_km)
    {
        const size_t nCells = surface.ThicknessKm.size();
        out_shed_km.resize(nCells);
        constexpr size_t k_Lanes = static_cast<size_t>(math::k_FloatLanes);
        const FloatBatch none = FloatBatch::Zero();
        const FloatBatch floorKm = FloatBatch::Replicate(static_cast<float>(k_DenudeFloorKm));
        const FloatBatch slopeWear = FloatBatch::Replicate(static_cast<float>(law.SlopeWearPerMy));
        const FloatBatch quarter = FloatBatch::Replicate(0.25f);
        const FloatBatch stepMy = FloatBatch::Replicate(static_cast<float>(law.StepMy));
        const FloatBatch noBasin = FloatBatch::Replicate(0.1f * k_NoBasinTargetKm);
        const auto loadOr = [none](std::span<const float> field, size_t first)
        {
            return field.empty() ? none : FloatBatch::Load(&field[first]);
        };

        const int32_t* const neighbors = reinterpret_cast<const int32_t*>(mesh.CellNbrs.data());

        // a HEALPix sphere of order 1 or more has a multiple of k_Lanes cells
        for (size_t first = 0u; first < nCells; first += k_Lanes)
        {
            const FloatBatch height = FloatBatch::Load(&surface.AboveSeaKm[first]);
            FloatBatch sumSquares = none;

            const FourSides across = math::LoadInterleaved4<math::k_FloatLanes>(neighbors + (first * 4u));

            for (const IntBatch next : { across.First, across.Second, across.Third, across.Fourth })
            {
                const FloatBatch step = FloatBatch::Gather(surface.AboveSeaKm.data(), next).Max(none) - height;
                sumSquares = step.MultiplyAdd(step, sumSquares);
            }

            const FloatBatch slopes = slopeWear * (sumSquares * quarter).Sqrt();
            const FloatBatch onLand = Select(height.CompareGreater(floorKm), none, slopes.Max(loadOr(surface.RiverWearKmPerMy, first)));
            const FloatBatch wear = onLand.Max(loadOr(surface.WaveWearKmPerMy, first)) * stepMy;
            const FloatBatch basin = FloatBatch::Load(&surface.BasinTargetKm[first]);
            Select(basin.CompareGreater(noBasin), wear, none).Store(&out_shed_km[first]);
        }
    }

    bool IsPiece(const MudSurface& surface, size_t cell) noexcept
    {
        const float thickKm = surface.ThicknessKm[cell];
        return thickKm > static_cast<float>(k_SeaBasinThickKm)
            || (thickKm > static_cast<float>(k_EpsKm) && surface.AboveSeaKm[cell] > 0.0f);
    }

    bool IsSeaFloor(const MudSurface& surface, size_t cell) noexcept
    {
        // without the trench, as in Ocean.slang
        return surface.ThicknessKm[cell] <= static_cast<float>(k_SeaBasinThickKm)
            && static_cast<double>(surface.AboveSeaKm[cell]) + TrenchKm(surface, cell) < 0.0;
    }

    double TrenchKm(const MudSurface& surface, size_t cell) noexcept
    {
        const bool isThin = surface.ThicknessKm[cell] <= static_cast<float>(k_SeaBasinThickKm);
        return isThin ? std::max(static_cast<double>(surface.OceanState[(cell * 2u) + 1u]), 0.0) : 0.0;
    }

    double RoomKm(const MudSurface& surface, const MudLaw& law, size_t cell) noexcept
    {
        if (surface.BasinTargetKm[cell] > 0.1f * k_NoBasinTargetKm)
        {
            return 0.0;
        }

        // mud does not see the trench
        return std::max(-k_DenudeShelfKm - static_cast<double>(surface.AboveSeaKm[cell]) - TrenchKm(surface, cell), 0.0) / law.CrustBuoyancy;
    }

    void SharePieces(MudMap& io_map)
    {
        const size_t pieces = io_map.ShedKm.size();
        const double wantedKm = k_DenudeMarginShare * std::accumulate(io_map.ShedKm.begin(), io_map.ShedKm.end(), 0.0);
        io_map.ShareOf.assign(pieces, 0.0f);
        double ofOwn = 1.0;

        for (int32_t round = 0; round < k_SpillRounds; ++round)
        {
            double placed = 0.0;

            // scalar, SIMD exception (a): a few dozen pieces
            for (size_t piece = 0u; piece < pieces; ++piece)
            {
                const double mud = ofOwn * k_DenudeMarginShare * io_map.ShedKm[piece];
                const double room = io_map.RoomKm[piece];
                const double share = (mud < room) ? mud / room : ((mud > 0.0) ? 1.0 : 0.0);
                io_map.ShareOf[piece] = static_cast<float>(share);
                placed += share * room;
            }

            if (placed <= 0.0 || placed >= k_SpillDone * wantedKm)
            {
                break;
            }

            ofOwn *= wantedKm / placed;
        }
    }

    std::span<const uint32_t> SidesOf(const SphereMeshData& mesh, size_t cell) noexcept
    {
        return std::span{ mesh.CellNbrs }.subspan(cell * 4u, 4u);
    }

    void CollectPiece(const SphereMeshData& mesh,
                      const MudSurface& surface,
                      const MudLaw& law,
                      uint32_t first_cell,
                      MudMap& io_map)
    {
        const uint32_t piece = static_cast<uint32_t>(io_map.ShedKm.size());
        double shed = 0.0;
        double room = 0.0;
        io_map.PieceOf[first_cell] = piece;
        io_map.Front.assign(1u, first_cell);

        while (!io_map.Front.empty())
        {
            const uint32_t cell = io_map.Front.back();
            io_map.Front.pop_back();
            shed += static_cast<double>(io_map.CellShedKm[cell]);
            bool isMargin = false;

            for (const uint32_t next : SidesOf(mesh, cell))
            {
                isMargin = isMargin || IsSeaFloor(surface, next);

                if (io_map.PieceOf[next] == k_NoPiece && IsPiece(surface, next))
                {
                    io_map.PieceOf[next] = piece;
                    io_map.Front.push_back(next);
                }
            }

            const bool isThick = surface.ThicknessKm[cell] > static_cast<float>(k_SeaBasinThickKm);
            room += (isMargin && isThick) ? RoomKm(surface, law, cell) : 0.0;
        }

        io_map.ShedKm.push_back(shed);
        io_map.RoomKm.push_back(room);
    }

    void AddFeet(const SphereMeshData& mesh, const MudSurface& surface, const MudLaw& law, MudMap& io_map)
    {
        // scalar, SIMD exception (b): almost no cell is a foot
        for (uint32_t cell = 0u; cell < io_map.PieceOf.size(); ++cell)
        {
            if (io_map.PieceOf[cell] != k_NoPiece)
            {
                continue;
            }

            const auto isInPiece = [&](uint32_t next) { return io_map.PieceOf[next] != k_NoPiece && IsPiece(surface, next); };
            const std::span<const uint32_t> sides = SidesOf(mesh, cell);
            const auto owner = std::ranges::find_if(sides, isInPiece);

            if (owner == sides.end())
            {
                continue;
            }

            const uint32_t piece = io_map.PieceOf[*owner];
            io_map.PieceOf[cell] = piece;
            // Mud needs the foot only where crust as thick as a margin stands dry beside it.
            const double edgeAboveKm = static_cast<double>(surface.AboveSeaKm[cell])
                + TrenchKm(surface, cell)
                + ((k_SeaBasinThickKm - static_cast<double>(surface.ThicknessKm[cell])) * law.CrustBuoyancy);
            const bool isFoot = surface.ThicknessKm[cell] > static_cast<float>(k_EpsKm) && edgeAboveKm > -k_DenudeShelfKm;
            io_map.RoomKm[piece] += isFoot ? RoomKm(surface, law, cell) : 0.0;
        }
    }
}

}
