#include "SphereLava.hpp"
#include "SphereMesh.hpp"
#include "SphereNoise.hpp"
#include "SphereRifts.hpp"
#include "SphereTypes.hpp"
#include "geo/Healpix.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <numbers>
#include <queue>
#include <tuple>

namespace continuum::sphere
{
    using math::Double3;

    namespace
    {
        // The surface of a flow falls this much on its way from the vent: about the thickness over the radius of real provinces
        constexpr double k_LavaSlope = 3.0e-3;
        constexpr double k_LeastVolumeShare = 0.05;
        constexpr size_t k_FlowCount = 6u;
        constexpr int32_t k_HeadingCount = 24;
        constexpr double k_HeadingLookKm = 400.0;
        constexpr int32_t k_GroundOctaves = 4;
        constexpr double k_GroundRoughness = 8.0;
        // The order of the cell that seeds a vent, so that a vent does the same at all orders
        constexpr uint32_t k_VentOrder = 6u;

        // Level is the lowest surface at the vent that brings lava to the cell, Path the fall on the way there.
        struct FrontCell
        {
            double Level;
            double Path;
            uint32_t Cell;

            bool operator>(const FrontCell& other) const noexcept
            {
                return std::tie(Level, Path, Cell) > std::tie(other.Level, other.Path, other.Cell);
            }
        };

        struct LavaScratch
        {
            std::vector<double> BestLevel;
            std::vector<uint8_t> IsDone;
            std::vector<uint32_t> Touched;
            std::vector<uint32_t> Covered;
            std::vector<double> BaseKm;
        };

        uint64_t VentSeed(const Double3& vent) noexcept
        {
            return MixSeed64(geo::HealpixNestedIndex(NormalizedOrPole(vent), k_VentOrder) ^ 0x6c617661ull);
        }

        // The radius of a cone with the slope of lava
        double ConeRadiusKm(double volume_km3) noexcept
        {
            return std::cbrt(3.0 * volume_km3 / (std::numbers::pi * k_LavaSlope));
        }

        std::vector<Double3> FindCracks(const SphereMeshData& mesh, const LavaGround& ground, const Double3& vent, double length_km)
        {
            const Double3 reference = (std::abs(vent.z) < 0.9) ? Double3{ 0.0, 0.0, 1.0 } : Double3{ 1.0, 0.0, 0.0 };
            const Double3 east = NormalizedOrPole(reference.Cross(vent));
            const Double3 north = vent.Cross(east);
            std::array<Double3, k_HeadingCount> headings{};
            std::array<double, k_HeadingCount> stiffness{};

            for (size_t h = 0u; h < headings.size(); ++h)
            {
                const double angle = 2.0 * std::numbers::pi * static_cast<double>(h) / static_cast<double>(k_HeadingCount);
                headings[h] = (east * std::cos(angle)) + (north * std::sin(angle));
                stiffness[h] = StiffnessAhead(mesh, ground.ThicknessKm, ground.TraitMass, vent, headings[h], k_HeadingLookKm);
            }

            // Two arms in line along the weakest crust, and a third one between 60 and 120 degrees from them
            constexpr size_t k_Quarter = static_cast<size_t>(k_HeadingCount) / 4u;
            constexpr size_t k_Spread = static_cast<size_t>(k_HeadingCount) / 12u;
            const size_t first = static_cast<size_t>(std::ranges::min_element(stiffness) - stiffness.begin());
            size_t third = (first + k_Quarter) % headings.size();

            for (const size_t side : { k_Quarter, 3u * k_Quarter })
            {
                for (size_t turn = side - k_Spread; turn <= side + k_Spread; ++turn)
                {
                    const size_t candidate = (first + turn) % headings.size();
                    third = (stiffness[candidate] < stiffness[third]) ? candidate : third;
                }
            }

            std::vector<Double3> cracks{ vent };

            for (const size_t arm : { first, (first + (2u * k_Quarter)) % headings.size(), third })
            {
                const std::vector<Double3> points =
                    TraceWeakLine(mesh, ground.ThicknessKm, ground.TraitMass, vent, headings[arm], length_km);
                cracks.insert(cracks.end(), points.begin(), points.end());
            }

            return cracks;
        }

        // Lava takes the lowest way: cells join in the order of the level that reaches them, until the flow is used up.
        void LayFlow(const SphereMeshData& mesh,
                     std::span<const float> height_km,
                     uint32_t vent_cell,
                     double volume_km3,
                     double ground_scale,
                     uint32_t ground_seed,
                     LavaScratch& scratch,
                     std::vector<float>& io_lava_km)
        {
            const auto surfaceKm = [&height_km, &io_lava_km](uint32_t cell)
            {
                return static_cast<double>(height_km[cell]) + static_cast<double>(io_lava_km[cell]);
            };
            const double wantedKm = volume_km3 / mesh.CellAreaKm2;
            double baseSumKm = 0.0;
            std::priority_queue<FrontCell, std::vector<FrontCell>, std::greater<FrontCell>> front;
            scratch.BestLevel[vent_cell] = surfaceKm(vent_cell);
            scratch.Touched.push_back(vent_cell);
            front.push(FrontCell{ .Level = surfaceKm(vent_cell), .Path = 0.0, .Cell = vent_cell });

            while (!front.empty())
            {
                const FrontCell at = front.top();

                if ((static_cast<double>(scratch.Covered.size()) * at.Level) - baseSumKm >= wantedKm)
                {
                    break;
                }

                front.pop();

                if (scratch.IsDone[at.Cell] != 0u)
                {
                    continue;
                }

                scratch.IsDone[at.Cell] = 1u;
                scratch.Covered.push_back(at.Cell);
                scratch.BaseKm.push_back(surfaceKm(at.Cell) + at.Path);
                baseSumKm += scratch.BaseKm.back();
                // Ground between the cells that the grid does not see makes the way up to about three times as long or as short
                const double rough = std::exp2(k_GroundRoughness * (Fbm3D(mesh.CellDirs[at.Cell] * ground_scale, ground_seed, k_GroundOctaves) - 0.5));

                for (const int64_t neighbor : geo::HealpixNeighbors8(at.Cell, mesh.Order))
                {
                    if (neighbor < 0 || scratch.IsDone[static_cast<size_t>(neighbor)] != 0u)
                    {
                        continue;
                    }

                    const uint32_t cell = static_cast<uint32_t>(neighbor);
                    const double wayKm = GeodesicKm(mesh.CellDirs[at.Cell], mesh.CellDirs[cell], mesh.RadiusKm) * rough;
                    const double path = at.Path + (k_LavaSlope * wayKm);
                    const double level = std::max(at.Level, surfaceKm(cell) + path);

                    if (level < scratch.BestLevel[cell])
                    {
                        scratch.BestLevel[cell] = level;
                        scratch.Touched.push_back(cell);
                        front.push(FrontCell{ .Level = level, .Path = path, .Cell = cell });
                    }
                }
            }

            const double levelKm = (wantedKm + baseSumKm) / static_cast<double>(scratch.Covered.size());

            for (size_t i = 0u; i < scratch.Covered.size(); ++i)
            {
                io_lava_km[scratch.Covered[i]] += static_cast<float>(std::max(levelKm - scratch.BaseKm[i], 0.0));
            }

            for (const uint32_t cell : scratch.Touched)
            {
                scratch.BestLevel[cell] = std::numeric_limits<double>::max();
                scratch.IsDone[cell] = 0u;
            }

            scratch.Touched.clear();
            scratch.Covered.clear();
            scratch.BaseKm.clear();
        }
    }

    double FloodLavaVolumeKm3(const Double3& vent, double most_km3) noexcept
    {
        uint64_t state = VentSeed(vent);
        return most_km3 * std::pow(k_LeastVolumeShare, SeedUniform(state));
    }

    void LayFloodLava(const SphereMeshData& mesh,
                      const LavaGround& ground,
                      const Double3& vent,
                      double volume_km3,
                      std::vector<float>& out_lava_km)
    {
        const size_t cells = static_cast<size_t>(mesh.CellCount);
        out_lava_km.assign(cells, 0.0f);

        if (volume_km3 <= 0.0 || cells == 0u)
        {
            return;
        }

        // the first number of this state is the volume
        uint64_t state = VentSeed(vent);
        static_cast<void>(SeedUniform(state));
        const uint32_t groundSeed = static_cast<uint32_t>(MixSeed64(state));
        const double flowKm3 = volume_km3 / static_cast<double>(k_FlowCount);
        const double groundScale = 2.0 * mesh.RadiusKm / ConeRadiusKm(flowKm3);
        const std::vector<Double3> cracks = FindCracks(mesh, ground, NormalizedOrPole(vent), ConeRadiusKm(volume_km3));
        LavaScratch scratch
        {
            .BestLevel = std::vector<double>(cells, std::numeric_limits<double>::max()),
            .IsDone = std::vector<uint8_t>(cells, 0u),
            .Touched = {},
            .Covered = {},
            .BaseKm = {},
        };

        for (size_t flow = 0u; flow < k_FlowCount; ++flow)
        {
            const size_t place = static_cast<size_t>(SeedUniform(state) * static_cast<double>(cracks.size()));
            const uint32_t cell = static_cast<uint32_t>(geo::HealpixNestedIndex(cracks[place], mesh.Order));
            LayFlow(mesh, ground.HeightKm, cell, flowKm3, groundScale, groundSeed, scratch, out_lava_km);
        }
    }
}
