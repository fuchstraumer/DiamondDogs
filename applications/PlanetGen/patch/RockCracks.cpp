#include "RockCracks.hpp"
#include "geo/Healpix.hpp"
#include "math/MathDouble.hpp"
#include "math/MathWide.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace
{
    // plates that do not break move apart slower than this
    constexpr float k_BreakingPerMy = 1.0e-3f;
    // rock breaks above the first depth, flows below the second
    constexpr float k_BrittleKm = 10.0f;
    constexpr float k_DuctileKm = 20.0f;
    // a rise of the magma in one step, and in all, that counts as a new granite
    constexpr float k_MagmaStepKm = 0.3f;
    constexpr float k_GraniteKm = 2.0f;
    // the granite stands at the surface when its roof is gone
    constexpr float k_RoofKm = 2.0f;
    constexpr int32_t k_StepsPerFrame = 8;

    // massive rock at this strain and less, crushed rock at the other and more
    constexpr float k_MassiveStrain = 0.02f;
    constexpr float k_CrushedStrain = 2.0f;
    constexpr float k_MassiveJointsLog10 = -1.0f;
    constexpr float k_CrushedJointsLog10 = 1.398f;

    // Moves each point back by one frame along the velocity of the crust, and gives the cells where they come out.
    void WalkBack(uint32_t healpix_order,
                  double radius_km,
                  const planet::patch::CrackFrame& late,
                  const planet::patch::CrackFrame& early,
                  std::span<math::Double3> io_points,
                  std::span<int32_t> io_cells);
}

namespace planet::patch
{
    std::vector<float> SurfaceRockStrain(uint32_t healpix_order,
                                         double radius_km,
                                         std::span<const CrackFrame> frames,
                                         std::span<const int32_t> cells)
    {
        // whole groups of 8; the last ones repeat the last cell
        const size_t cellCount = cells.size();
        const size_t laneCount = (cellCount + 7u) / 8u * 8u;
        std::vector<int32_t> late(laneCount);
        std::vector<math::Double3> points(laneCount);

        if (cellCount == 0u || frames.empty())
        {
            return std::vector<float>(cellCount, 0.0f);
        }

        for (size_t i = 0u; i < laneCount; ++i)
        {
            late[i] = cells[std::min(i, cellCount - 1u)];
            points[i] = geo::HealpixPixelCenter(static_cast<uint64_t>(late[i]), healpix_order);
        }

        std::vector<int32_t> early = late;
        std::vector<float> strain(laneCount, 0.0f);
        std::vector<float> strainSinceMagma(laneCount, 0.0f);
        std::vector<float> magma(laneCount, 0.0f);
        std::vector<float> roof(laneCount, 0.0f);
        const std::vector<int32_t> now = late;

        const math::FloatVector8 zero = math::FloatVector8::Zero();
        const math::FloatVector8 one = math::FloatVector8::Replicate(1.0f);
        const math::FloatVector8 half = math::FloatVector8::Replicate(0.5f);
        const math::FloatVector8 breaking = math::FloatVector8::Replicate(k_BreakingPerMy);
        const math::FloatVector8 ductile = math::FloatVector8::Replicate(k_DuctileKm);
        const math::FloatVector8 perBlend = math::FloatVector8::Replicate(1.0f / (k_DuctileKm - k_BrittleKm));
        const math::FloatVector8 magmaStep = math::FloatVector8::Replicate(k_MagmaStepKm);
        const float* wornNow = frames.back().WornKm.data();

        for (size_t f = frames.size() - 1u; f > 0u; --f)
        {
            const CrackFrame& after = frames[f];
            const CrackFrame& before = frames[f - 1u];
            WalkBack(healpix_order, radius_km, after, before, points, early);
            const math::FloatVector8 stepMy = math::FloatVector8::Replicate(static_cast<float>(after.TimeMy - before.TimeMy));

            for (size_t i = 0u; i < laneCount; i += 8u)
            {
                const math::IntVector8 atLate = math::IntVector8::Load(late.data() + i);
                const math::IntVector8 atEarly = math::IntVector8::Load(early.data() + i);
                const math::FloatVector8 worn = math::FloatVector8::Gather(wornNow, math::IntVector8::Load(now.data() + i));
                const math::FloatVector8 depth = (worn - math::FloatVector8::Gather(after.WornKm.data(), atLate)).Max(zero);
                const math::FloatVector8 cold = ((ductile - depth) * perBlend).Max(zero).Min(one);
                const math::FloatVector8 rate = half * (math::FloatVector8::Gather(after.StrainPerMy.data(), atLate) +
                                                        math::FloatVector8::Gather(before.StrainPerMy.data(), atEarly));
                const math::FloatVector8 added = math::Select(rate.CompareGreater(breaking), zero, rate * stepMy * cold);

                // magma that comes in at this step is younger than all the strain before it
                const math::FloatVector8 rise = math::FloatVector8::Gather(after.MagmaKm.data(), atLate) -
                                                math::FloatVector8::Gather(before.MagmaKm.data(), atEarly);
                const math::VectorMask8 isRise = rise.CompareGreater(magmaStep);
                const math::FloatVector8 magmaSoFar = math::FloatVector8::Load(magma.data() + i);
                const math::VectorMask8 isLast = isRise & magmaSoFar.CompareEqual(zero);
                const math::FloatVector8 total = math::FloatVector8::Load(strain.data() + i);
                math::Select(isLast, math::FloatVector8::Load(strainSinceMagma.data() + i), total).Store(strainSinceMagma.data() + i);
                math::Select(isLast, math::FloatVector8::Load(roof.data() + i), depth).Store(roof.data() + i);
                math::Select(isRise, magmaSoFar, magmaSoFar + rise).Store(magma.data() + i);
                (total + added).Store(strain.data() + i);
            }

            late = early;
        }

        const math::FloatVector8 graniteKm = math::FloatVector8::Replicate(k_GraniteKm);
        const math::FloatVector8 roofKm = math::FloatVector8::Replicate(k_RoofKm);

        for (size_t i = 0u; i < laneCount; i += 8u)
        {
            const math::VectorMask8 isGranite = math::FloatVector8::Load(magma.data() + i).CompareGreater(graniteKm) &
                                                math::FloatVector8::Load(roof.data() + i).CompareGreater(roofKm);
            math::Select(isGranite,
                         math::FloatVector8::Load(strain.data() + i),
                         math::FloatVector8::Load(strainSinceMagma.data() + i)).Store(strain.data() + i);
        }

        strain.resize(cellCount);
        return strain;
    }

    std::vector<float> JointsPerMetreLog10(std::span<const float> strain)
    {
        std::vector<float> joints(strain.size());
        const float massiveLog10 = std::log10(k_MassiveStrain);
        const float slope = (k_CrushedJointsLog10 - k_MassiveJointsLog10) / (std::log10(k_CrushedStrain) - massiveLog10);
        const auto law = [massiveLog10, slope](math::FloatVector8 value) noexcept
        {
            const math::FloatVector8 bounded = value.Max(math::FloatVector8::Replicate(k_MassiveStrain)).Min(math::FloatVector8::Replicate(k_CrushedStrain));
            const math::FloatVector8 over = bounded.Log10() - math::FloatVector8::Replicate(massiveLog10);
            return over.MultiplyAdd(math::FloatVector8::Replicate(slope), math::FloatVector8::Replicate(k_MassiveJointsLog10));
        };
        size_t i = 0u;

        for (; i + 8u <= strain.size(); i += 8u)
        {
            law(math::FloatVector8::Load(strain.data() + i)).Store(joints.data() + i);
        }

        if (i < strain.size())
        {
            std::array<float, 8> tail{};
            std::ranges::copy(strain.subspan(i), tail.begin());
            law(math::FloatVector8::Load(tail.data())).Store(tail.data());
            std::copy_n(tail.begin(), strain.size() - i, joints.begin() + static_cast<std::ptrdiff_t>(i));
        }

        return joints;
    }
}

namespace
{
    void WalkBack(uint32_t healpix_order,
                  double radius_km,
                  const planet::patch::CrackFrame& late,
                  const planet::patch::CrackFrame& early,
                  std::span<math::Double3> io_points,
                  std::span<int32_t> io_cells)
    {
        const double stepRad = (late.TimeMy - early.TimeMy) / (static_cast<double>(k_StepsPerFrame) * radius_km);

        // SIMD exception (b): each step looks up the cell under the point, and that map has branches and no wide form
        for (size_t i = 0u; i < io_points.size(); ++i)
        {
            math::Double3 at = io_points[i];
            size_t cell = static_cast<size_t>(io_cells[i]);

            for (int32_t step = 0; step < k_StepsPerFrame; ++step)
            {
                const double share = (static_cast<double>(step) + 0.5) / static_cast<double>(k_StepsPerFrame);
                const double east = std::lerp(static_cast<double>(late.VelEastMmYr[cell]), static_cast<double>(early.VelEastMmYr[cell]), share);
                const double north = std::lerp(static_cast<double>(late.VelNorthMmYr[cell]), static_cast<double>(early.VelNorthMmYr[cell]), share);
                const math::Double3 toEast = math::Double3{ -at.y, at.x, 0.0 } / std::max(std::hypot(at.x, at.y), 1.0e-9);
                const math::Double3 toNorth = at.Cross(toEast);
                at = (at - (((toEast * east) + (toNorth * north)) * stepRad)).Normalized();
                cell = static_cast<size_t>(geo::HealpixNestedIndex(at, healpix_order));
            }

            io_points[i] = at;
            io_cells[i] = static_cast<int32_t>(cell);
        }
    }
}
