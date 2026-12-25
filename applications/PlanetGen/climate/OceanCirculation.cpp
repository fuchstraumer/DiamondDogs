#include "OceanCirculation.hpp"
#include "ClimateMath.hpp"
#include "ClimateTypes.hpp"
#include "ClimateConstants.hpp"
#include "SphereSolver.hpp"
#include "math/MathWide.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <thread>
#include <utility>
#include <vector>

namespace planet::climate
{
namespace
{
    constexpr double k_RhoAir = 1.25;
    constexpr double k_DragCoeff = 1.0e-3;
    constexpr double k_RhoOcean = 1025.0;
    constexpr double k_EkmanFriction = 2.5e-5;
    constexpr double k_MinStommelFriction = 2.0e-6;
    constexpr double k_MaxChannelVelMS = 0.3;
    constexpr double k_RefDepthM = 500.0;
    constexpr double k_SecondsPerDay = 86400.0;
    constexpr int32_t k_MinIslandCells = 4;
    constexpr int32_t k_MaxIslandConstants = 12;
    constexpr int32_t k_EdgeCount = 4;
    constexpr int32_t k_StommelStencil = 8;
    constexpr int32_t k_FloatLanes = 8;

    struct EdgeUnitField
    {
        std::array<std::vector<float>, k_EdgeCount> East;
        std::array<std::vector<float>, k_EdgeCount> North;
    };

    struct TangentField
    {
        std::span<const float> East;
        std::span<const float> North;
    };

    struct IslandBasis
    {
        std::vector<std::vector<double>> Psi;
        int32_t Count;
    };

    math::VectorMask8 OceanLanes(std::span<const uint8_t> ocean_mask, size_t first) noexcept;
    EdgeUnitField BuildEdgeUnitField(const SphereMeshFV& mesh);
    std::vector<int32_t> ToIntMask(std::span<const uint8_t> mask);
    void ComputeTangentDivergence(const SphereMeshFV& mesh,
                                  const EdgeUnitField& units,
                                  std::span<const uint8_t> ocean_mask,
                                  const TangentField& vec,
                                  bool zero_flux_coast,
                                  std::vector<float>& out_div);
    void ComputeTangentGradientOnOcean(const SphereMeshFV& mesh,
                                       std::span<const uint8_t> ocean_mask,
                                       std::span<const float> field,
                                       std::vector<float>& out_east,
                                       std::vector<float>& out_north);
    void ComputeEkmanTransport(const SphereMeshFV& mesh,
                               std::span<const uint8_t> connected_ocean,
                               double rotation_rate,
                               OceanState& state);
    void ComputeUpwelling(const SphereMeshFV& mesh,
                          const EdgeUnitField& units,
                          std::span<const uint8_t> connected_ocean,
                          OceanState& state);
    void ComputeWindStressCurl(const SphereMeshFV& mesh,
                               const EdgeUnitField& units,
                               const OceanState& state,
                               std::vector<float>& out_curl);
    void BuildStommelSystem(const SphereMeshFV& mesh,
                            std::span<const uint8_t> stommel_ocean,
                            double friction_r,
                            double rotation_rate,
                            ScalarLinearSystem& out_sys);
    void PinFirstCell(ScalarLinearSystem& sys) noexcept;
    void AssembleIslandSystem(const SphereMeshFV& mesh,
                              const OceanState& state,
                              const IslandBasis& basis,
                              double friction_r,
                              std::span<const double> psi0,
                              std::vector<double>& out_mat,
                              std::vector<double>& out_rhs);
    void AddIslandCirculation(const SphereMeshFV& mesh,
                              const OceanState& state,
                              const IslandBasis& basis,
                              double friction_r,
                              std::span<const double> psi0,
                              std::vector<double>& psi_final);
    void ComputeGyreVelocity(const SphereMeshFV& mesh,
                             std::span<const uint8_t> connected_ocean,
                             OceanState& state);
    bool SolveSmallDenseSystem(int32_t n,
                               std::vector<double>& mat,
                               std::vector<double>& rhs,
                               std::vector<double>& out_x);
}

void ComputeWindStress(const SphereMeshFV& mesh,
                       std::span<const uint8_t> connected_ocean,
                       std::span<const float> wind_east,
                       std::span<const float> wind_north,
                       double rho_air_kg_m3,
                       std::vector<float>& out_tau_east,
                       std::vector<float>& out_tau_north)
{
    const size_t n = static_cast<size_t>(mesh.CellCount);
    out_tau_east.assign(n, 0.0f);
    out_tau_north.assign(n, 0.0f);

    const float dragFactor = static_cast<float>(rho_air_kg_m3 * k_DragCoeff);
    const math::FloatVector8 factor = math::FloatVector8::Replicate(dragFactor);
    const math::FloatVector8 zero = math::FloatVector8::Zero();
    size_t i = 0;

    for (; i + k_FloatLanes <= n; i += k_FloatLanes)
    {
        const math::FloatVector8 ue = math::FloatVector8::Load(wind_east.data() + i);
        const math::FloatVector8 un = math::FloatVector8::Load(wind_north.data() + i);
        const math::FloatVector8 speed = ue.MultiplyAdd(ue, un * un).Sqrt();
        const math::FloatVector8 scale = factor * speed;
        const math::VectorMask8 ocean = OceanLanes(connected_ocean, i);

        math::Select(ocean, zero, scale * ue).Store(out_tau_east.data() + i);
        math::Select(ocean, zero, scale * un).Store(out_tau_north.data() + i);
    }

    for (; i < n; ++i)
    {
        if (connected_ocean[i] == 0u)
        {
            continue;
        }

        const double ue = static_cast<double>(wind_east[i]);
        const double un = static_cast<double>(wind_north[i]);
        const double scale = rho_air_kg_m3 * k_DragCoeff * std::hypot(ue, un);
        out_tau_east[i] = static_cast<float>(scale * ue);
        out_tau_north[i] = static_cast<float>(scale * un);
    }
}

void ComputeWindStress(const SphereMeshFV& mesh,
                       std::span<const uint8_t> connected_ocean,
                       std::span<const float> wind_east,
                       std::span<const float> wind_north,
                       std::vector<float>& out_tau_east,
                       std::vector<float>& out_tau_north)
{
    ComputeWindStress(mesh, connected_ocean, wind_east, wind_north, k_RhoAir, out_tau_east, out_tau_north);
}

int32_t BuildStommelMaskAndIslands(const SphereMeshFV& mesh,
                                   std::span<const uint8_t> connected_ocean,
                                   int32_t min_island_cells,
                                   std::vector<uint8_t>& out_stommel_ocean,
                                   std::vector<int32_t>& out_island_id)
{
    const int32_t cellCount = mesh.CellCount;
    const size_t n = static_cast<size_t>(cellCount);
    out_stommel_ocean.assign(connected_ocean.begin(), connected_ocean.end());
    out_island_id.assign(n, -1);

    std::vector<int32_t> compLabel(n, -1);
    std::vector<int32_t> compSize;
    std::vector<int32_t> members;
    members.reserve(n);

    // The members list doubles as the BFS queue: cells are appended once and read in order via head.
    for (int32_t start = 0; start < cellCount; ++start)
    {
        const size_t ss = static_cast<size_t>(start);

        if (out_stommel_ocean[ss] != 0u || compLabel[ss] >= 0)
        {
            continue;
        }

        const int32_t id = static_cast<int32_t>(compSize.size());
        members.clear();
        members.push_back(start);
        compLabel[ss] = id;

        for (size_t head = 0; head < members.size(); ++head)
        {
            const size_t cur = static_cast<size_t>(members[head]);

            for (size_t e = 0; e < k_EdgeCount; ++e)
            {
                const int32_t nb = mesh.EdgeNbr[e][cur];
                const size_t nbs = static_cast<size_t>(nb);

                if (out_stommel_ocean[nbs] == 0u && compLabel[nbs] < 0)
                {
                    compLabel[nbs] = id;
                    members.push_back(nb);
                }
            }
        }

        if (static_cast<int32_t>(members.size()) < min_island_cells)
        {
            for (int32_t cell : members)
            {
                out_stommel_ocean[static_cast<size_t>(cell)] = 1u;
            }

            compSize.push_back(0);
        }
        else
        {
            compSize.push_back(static_cast<int32_t>(members.size()));
        }
    }

    const auto largestIter = std::ranges::max_element(compSize);

    if (largestIter == compSize.end() || *largestIter <= 0)
    {
        return 0;
    }

    const int32_t largestComp = static_cast<int32_t>(largestIter - compSize.begin());

    // Sort non-largest islands by cell count descending so any cap keeps the largest landmasses.
    std::vector<int32_t> otherIslands;
    otherIslands.reserve(compSize.size());

    for (int32_t id = 0; id < static_cast<int32_t>(compSize.size()); ++id)
    {
        if (id != largestComp && compSize[static_cast<size_t>(id)] > 0)
        {
            otherIslands.push_back(id);
        }
    }

    const auto compareIslandSizeDesc = [&compSize](int32_t a, int32_t b)
    {
        return compSize[static_cast<size_t>(a)] > compSize[static_cast<size_t>(b)];
    };
    std::ranges::sort(otherIslands, compareIslandSizeDesc);

    std::vector<int32_t> remap(compSize.size(), -1);
    remap[static_cast<size_t>(largestComp)] = 0;
    int32_t islandCount = 0;

    for (int32_t id : otherIslands)
    {
        ++islandCount;
        remap[static_cast<size_t>(id)] = islandCount;
    }

    for (size_t i = 0; i < n; ++i)
    {
        if (out_stommel_ocean[i] == 0u && compLabel[i] >= 0)
        {
            out_island_id[i] = remap[static_cast<size_t>(compLabel[i])];
        }
    }

    return islandCount;
}

ClimateResult<OceanState> SolveOceanCirculation(const SphereMeshFV& mesh,
                                                const ClimateMask& mask,
                                                std::span<const float> wind_east,
                                                std::span<const float> wind_north,
                                                const GenotypeParams& params,
                                                const SolverParams& solver_params,
                                                bool use_island_constants)
{
    StommelOceanCache cache{};

    return SolveOceanCirculationWithCache(mesh,
                                          mask,
                                          wind_east,
                                          wind_north,
                                          params,
                                          solver_params,
                                          use_island_constants,
                                          cache);
}

ClimateResult<OceanState> SolveOceanCirculationWithCache(const SphereMeshFV& mesh,
                                                         const ClimateMask& mask,
                                                         std::span<const float> wind_east,
                                                         std::span<const float> wind_north,
                                                         const GenotypeParams& params,
                                                         const SolverParams& solver_params,
                                                         bool use_island_constants,
                                                         StommelOceanCache& io_cache)
{
    const size_t n = static_cast<size_t>(mesh.CellCount);

    if (mesh.CellCount <= 0
        || mask.ConnectedOcean.size() != n
        || wind_east.size() != n
        || wind_north.size() != n)
    {
        return std::unexpected(ClimateError::InvalidDimensions);
    }

    SolverParams sp = solver_params;
    sp.RelativeTolerance = std::min(sp.RelativeTolerance, 1e-6);
    sp.UseWCycle = true;
    sp.CoarsestOrder = 1;
    sp.CoarseSweeps = 40;
    sp.Label = "stommel";

    if (!io_cache.Built)
    {
        io_cache.IslandCount = BuildStommelMaskAndIslands(mesh,
                                                          mask.ConnectedOcean,
                                                          k_MinIslandCells,
                                                          io_cache.StommelOcean,
                                                          io_cache.IslandId);

        const double maxBeta = 2.0 * std::abs(params.RotationRateRadS) / std::max(mesh.RadiusM, 1.0);
        io_cache.FrictionR = std::max(k_MinStommelFriction, 2.5 * maxBeta * mesh.DxM);
        io_cache.BoundaryWidthCells = (maxBeta > 1e-18)
            ? (io_cache.FrictionR / (maxBeta * mesh.DxM))
            : 100.0;

        const EdgeUnitField builtUnits = BuildEdgeUnitField(mesh);
        io_cache.EdgeUnitEast = builtUnits.East;
        io_cache.EdgeUnitNorth = builtUnits.North;

        BuildStommelSystem(mesh, io_cache.StommelOcean, io_cache.FrictionR, params.RotationRateRadS, io_cache.Sys);
        io_cache.PinnedFirstCell =
            (std::ranges::find(io_cache.StommelOcean, uint8_t{ 0 }) == io_cache.StommelOcean.end());

        if (io_cache.PinnedFirstCell)
        {
            PinFirstCell(io_cache.Sys);
        }
        else
        {
            io_cache.Sys.ActiveMask = io_cache.StommelOcean;
        }

        io_cache.Hierarchy = BuildScalarMgHierarchy(io_cache.Sys, sp);
    }
    else
    {
        io_cache.Hierarchy.Finest = &io_cache.Sys;
    }

    OceanState state{};
    state.StommelOcean = io_cache.StommelOcean;
    state.IslandId = io_cache.IslandId;
    state.IslandCount = io_cache.IslandCount;
    state.FrictionR = io_cache.FrictionR;
    state.BoundaryWidthCells = io_cache.BoundaryWidthCells;

    const ClimateConstants pc = MakeClimateConstants(params);
    ComputeWindStress(mesh,
                      mask.ConnectedOcean,
                      wind_east,
                      wind_north,
                      pc.RhoAirKgM3,
                      state.WindStressEast,
                      state.WindStressNorth);

    const EdgeUnitField units{ io_cache.EdgeUnitEast, io_cache.EdgeUnitNorth };

    ComputeEkmanTransport(mesh, mask.ConnectedOcean, params.RotationRateRadS, state);
    ComputeUpwelling(mesh, units, mask.ConnectedOcean, state);

    std::vector<float> curlTau;
    ComputeWindStressCurl(mesh, units, state, curlTau);

    const double rowScale = mesh.CellAreaM2 / io_cache.FrictionR;
    std::vector<float> rhs0(n, 0.0f);

    for (size_t i = 0; i < n; ++i)
    {
        if (state.StommelOcean[i] != 0u)
        {
            rhs0[i] = static_cast<float>((static_cast<double>(curlTau[i]) / k_RhoOcean) * rowScale);
        }
    }

    if (io_cache.PinnedFirstCell)
    {
        rhs0[0] = 0.0f;
    }

    std::vector<double> psi0(n, 0.0);
    const int32_t cappedIslands = use_island_constants
        ? std::min(state.IslandCount, k_MaxIslandConstants)
        : 0;

    if (!io_cache.Built && cappedIslands > 0)
    {
        io_cache.IslandPsi.assign(static_cast<size_t>(cappedIslands), {});
        const int32_t totalTasks = 1 + cappedIslands;
        const bool hasExternalBackend = (sp.Backend != nullptr && sp.Backend->SolveScalar != nullptr);
        const int32_t hwThreads = std::max(1, static_cast<int32_t>(std::thread::hardware_concurrency()));
        const int32_t workerCount = hasExternalBackend ? 1 : std::min(totalTasks, hwThreads);
        std::vector<ScalarSolverWorkspace> workspaces(static_cast<size_t>(workerCount));
        SolveStats psi0Stats{};

        const auto runStommelTask = [&](int32_t worker_idx, int32_t task_idx)
        {
            ScalarSolverWorkspace& ws = workspaces[static_cast<size_t>(worker_idx)];
            SolverParams taskParams = sp;
            taskParams.ReuseHierarchy = hasExternalBackend && (task_idx > 0);

            if (task_idx == 0)
            {
                psi0Stats = SolveScalarWithHierarchy(io_cache.Hierarchy, rhs0, psi0, taskParams, ws);
                return;
            }

            const int32_t islandId = task_idx;
            std::vector<float> rhsK(n, 0.0f);
            std::vector<double> pk(n, 0.0);

            for (size_t i = 0; i < n; ++i)
            {
                if (state.IslandId[i] == islandId)
                {
                    // Start from the exact Dirichlet value on island cells so r0 = b - A*x is ocean-only
                    // and BiCGStab cannot suffer shadow-residual breakdown when masked R/P decouples land.
                    rhsK[i] = 1.0f;
                    pk[i] = 1.0;
                }
            }

            if (SolveScalarWithHierarchy(io_cache.Hierarchy, rhsK, pk, taskParams, ws).Status
                == ClimateError::Success)
            {
                io_cache.IslandPsi[static_cast<size_t>(islandId - 1)] = std::move(pk);
            }
        };

        ParallelFor(totalTasks, workerCount, runStommelTask);
        io_cache.Built = true;

        if (psi0Stats.Status != ClimateError::Success)
        {
            return std::unexpected(psi0Stats.Status);
        }
    }
    else
    {
        sp.ReuseHierarchy = io_cache.Built && (sp.Backend != nullptr && sp.Backend->SolveScalar != nullptr);
        io_cache.Built = true;
        const SolveStats st0 = SolveScalarWithHierarchy(io_cache.Hierarchy,
                                                        rhs0,
                                                        psi0,
                                                        sp,
                                                        io_cache.Workspace);

        if (st0.Status != ClimateError::Success)
        {
            return std::unexpected(st0.Status);
        }
    }

    std::vector<double> psiFinal = psi0;

    if (use_island_constants && cappedIslands > 0)
    {
        const IslandBasis basis{ io_cache.IslandPsi, cappedIslands };
        AddIslandCirculation(mesh, state, basis, io_cache.FrictionR, psi0, psiFinal);
    }

    state.Psi.assign(n, 0.0f);
    double psiMaxAbs = 0.0;

    for (size_t i = 0; i < n; ++i)
    {
        if (state.StommelOcean[i] != 0u)
        {
            state.Psi[i] = static_cast<float>(psiFinal[i]);
            psiMaxAbs = std::max(psiMaxAbs, std::abs(psiFinal[i]));
        }
    }

    state.PsiMaxAbsSv = psiMaxAbs * 1.0e-6;
    ComputeGyreVelocity(mesh, mask.ConnectedOcean, state);

    return state;
}

namespace
{
    math::VectorMask8 OceanLanes(std::span<const uint8_t> ocean_mask, size_t first) noexcept
    {
        return math::VectorMask8::LoadBytes(ocean_mask.data() + first);
    }

    EdgeUnitField BuildEdgeUnitField(const SphereMeshFV& mesh)
    {
        const size_t n = static_cast<size_t>(mesh.CellCount);
        EdgeUnitField units{};

        for (size_t e = 0; e < k_EdgeCount; ++e)
        {
            units.East[e].resize(n);
            units.North[e].resize(n);

            for (size_t i = 0; i < n; ++i)
            {
                const int32_t neighbor = mesh.EdgeNbr[e][i];
                const EdgeOutwardUnit unit = ComputeEdgeOutwardUnit(mesh, static_cast<int32_t>(i), neighbor);
                units.East[e][i] = static_cast<float>(unit.East);
                units.North[e][i] = static_cast<float>(unit.North);
            }
        }

        return units;
    }

    std::vector<int32_t> ToIntMask(std::span<const uint8_t> mask)
    {
        std::vector<int32_t> out(mask.size());

        for (size_t i = 0; i < mask.size(); ++i)
        {
            out[i] = (mask[i] != 0u) ? 1 : 0;
        }

        return out;
    }

    void ComputeTangentDivergence(const SphereMeshFV& mesh,
                                  const EdgeUnitField& units,
                                  std::span<const uint8_t> ocean_mask,
                                  const TangentField& vec,
                                  bool zero_flux_coast,
                                  std::vector<float>& out_div)
    {
        const size_t n = static_cast<size_t>(mesh.CellCount);
        out_div.assign(n, 0.0f);

        const std::vector<int32_t> oceanInt = ToIntMask(ocean_mask);
        const float invAreaF = static_cast<float>(1.0 / mesh.CellAreaM2);
        const math::FloatVector8 invArea = math::FloatVector8::Replicate(invAreaF);
        const math::FloatVector8 half = math::FloatVector8::Replicate(0.5f);
        const math::FloatVector8 zero = math::FloatVector8::Zero();
        const math::IntVector8 zeroInt = math::IntVector8::Zero();
        size_t i = 0;

        for (; i + k_FloatLanes <= n; i += k_FloatLanes)
        {
            const math::FloatVector8 ve = math::FloatVector8::Load(vec.East.data() + i);
            const math::FloatVector8 vn = math::FloatVector8::Load(vec.North.data() + i);
            math::FloatVector8 fluxSum = zero;

            for (size_t e = 0; e < k_EdgeCount; ++e)
            {
                const math::IntVector8 nb = math::IntVector8::Load(mesh.EdgeNbr[e].data() + i);
                const math::FloatVector8 nbEast = math::FloatVector8::Gather(vec.East.data(), nb);
                const math::FloatVector8 nbNorth = math::FloatVector8::Gather(vec.North.data(), nb);
                const math::FloatVector8 midEast = half * (ve + nbEast);
                const math::FloatVector8 midNorth = half * (vn + nbNorth);
                const math::FloatVector8 uEast = math::FloatVector8::Load(units.East[e].data() + i);
                const math::FloatVector8 uNorth = math::FloatVector8::Load(units.North[e].data() + i);
                const math::FloatVector8 normal = midEast.MultiplyAdd(uEast, midNorth * uNorth);
                const math::FloatVector8 edgeLen = math::FloatVector8::Load(mesh.EdgeLenM[e].data() + i);
                math::FloatVector8 flux = normal * edgeLen;

                if (zero_flux_coast)
                {
                    const math::IntVector8 nbOcean = math::IntVector8::Gather(oceanInt.data(), nb);
                    flux = math::Select(nbOcean.CompareNotEqual(zeroInt), zero, flux);
                }

                fluxSum = fluxSum + flux;
            }

            math::Select(OceanLanes(ocean_mask, i), zero, fluxSum * invArea).Store(out_div.data() + i);
        }

        for (; i < n; ++i)
        {
            if (ocean_mask[i] == 0u)
            {
                continue;
            }

            double fluxSum = 0.0;

            for (size_t e = 0; e < k_EdgeCount; ++e)
            {
                const size_t nb = static_cast<size_t>(mesh.EdgeNbr[e][i]);

                if (zero_flux_coast && ocean_mask[nb] == 0u)
                {
                    continue;
                }

                const double ve = 0.5 * (static_cast<double>(vec.East[i])
                                         + static_cast<double>(vec.East[nb]));
                const double vn = 0.5 * (static_cast<double>(vec.North[i])
                                         + static_cast<double>(vec.North[nb]));
                const double edgeLen = static_cast<double>(mesh.EdgeLenM[e][i]);
                fluxSum += (ve * units.East[e][i] + vn * units.North[e][i]) * edgeLen;
            }

            out_div[i] = static_cast<float>(fluxSum / mesh.CellAreaM2);
        }
    }

    void ComputeTangentGradientOnOcean(const SphereMeshFV& mesh,
                                       std::span<const uint8_t> ocean_mask,
                                       std::span<const float> field,
                                       std::vector<float>& out_east,
                                       std::vector<float>& out_north)
    {
        const size_t n = static_cast<size_t>(mesh.CellCount);
        out_east.assign(n, 0.0f);
        out_north.assign(n, 0.0f);

        for (size_t i = 0; i < n; ++i)
        {
            if (ocean_mask[i] == 0u)
            {
                continue;
            }

            double a00 = 0.0;
            double a01 = 0.0;
            double a11 = 0.0;
            double b0 = 0.0;
            double b1 = 0.0;
            const double f0 = static_cast<double>(field[i]);

            for (size_t e = 0; e < k_EdgeCount; ++e)
            {
                const int32_t nb = mesh.EdgeNbr[e][i];
                const EdgeOutwardUnit unit = ComputeEdgeOutwardUnit(mesh, static_cast<int32_t>(i), nb);
                const double dx = unit.East * unit.DistanceM;
                const double dy = unit.North * unit.DistanceM;
                const double df = static_cast<double>(field[static_cast<size_t>(nb)]) - f0;
                const double w = 1.0 / std::max(unit.DistanceM * unit.DistanceM, 1.0);
                a00 += w * dx * dx;
                a01 += w * dx * dy;
                a11 += w * dy * dy;
                b0 += w * dx * df;
                b1 += w * dy * df;
            }

            const double det = a00 * a11 - a01 * a01;

            if (det > 1e-18)
            {
                out_east[i] = static_cast<float>((a11 * b0 - a01 * b1) / det);
                out_north[i] = static_cast<float>((-a01 * b0 + a00 * b1) / det);
            }
        }
    }

    void ComputeEkmanTransport(const SphereMeshFV& mesh,
                               std::span<const uint8_t> connected_ocean,
                               double rotation_rate,
                               OceanState& state)
    {
        // Ekman transport M_E = (r_E * tau + f * (tau x n)) / (rho_0 * (r_E^2 + f^2))
        // where tau x n = (tau_north, -tau_east) in (east, north) basis.
        const size_t n = static_cast<size_t>(mesh.CellCount);
        state.EkmanEast.assign(n, 0.0f);
        state.EkmanNorth.assign(n, 0.0f);

        const float twoOmegaF = static_cast<float>(2.0 * rotation_rate);
        const math::FloatVector8 twoOmega = math::FloatVector8::Replicate(twoOmegaF);
        const math::FloatVector8 friction =
            math::FloatVector8::Replicate(static_cast<float>(k_EkmanFriction));
        const math::FloatVector8 rhoOcean = math::FloatVector8::Replicate(static_cast<float>(k_RhoOcean));
        const math::FloatVector8 zero = math::FloatVector8::Zero();
        size_t i = 0;

        for (; i + k_FloatLanes <= n; i += k_FloatLanes)
        {
            const math::FloatVector8 f = twoOmega * math::FloatVector8::Load(mesh.SinLat.data() + i);
            const math::FloatVector8 denom = rhoOcean * f.MultiplyAdd(f, friction * friction);
            const math::FloatVector8 te = math::FloatVector8::Load(state.WindStressEast.data() + i);
            const math::FloatVector8 tn = math::FloatVector8::Load(state.WindStressNorth.data() + i);
            const math::FloatVector8 east = friction.MultiplyAdd(te, f * tn) / denom;
            const math::FloatVector8 north = (friction * tn - f * te) / denom;
            const math::VectorMask8 ocean = OceanLanes(connected_ocean, i);

            math::Select(ocean, zero, east).Store(state.EkmanEast.data() + i);
            math::Select(ocean, zero, north).Store(state.EkmanNorth.data() + i);
        }

        for (; i < n; ++i)
        {
            if (connected_ocean[i] == 0u)
            {
                continue;
            }

            const double f = 2.0 * rotation_rate * static_cast<double>(mesh.SinLat[i]);
            const double denom = k_RhoOcean * (k_EkmanFriction * k_EkmanFriction + f * f);
            const double te = static_cast<double>(state.WindStressEast[i]);
            const double tn = static_cast<double>(state.WindStressNorth[i]);

            state.EkmanEast[i] = static_cast<float>((k_EkmanFriction * te + f * tn) / denom);
            state.EkmanNorth[i] = static_cast<float>((k_EkmanFriction * tn - f * te) / denom);
        }
    }

    void ComputeUpwelling(const SphereMeshFV& mesh,
                          const EdgeUnitField& units,
                          std::span<const uint8_t> connected_ocean,
                          OceanState& state)
    {
        const TangentField ekman{ state.EkmanEast, state.EkmanNorth };
        ComputeTangentDivergence(mesh, units, connected_ocean, ekman, true, state.UpwellingMS);

        double maxUpwellMS = 0.0;

        for (size_t i = 0; i < connected_ocean.size(); ++i)
        {
            maxUpwellMS = std::max(maxUpwellMS, static_cast<double>(state.UpwellingMS[i]));
        }

        state.UpwellingMaxMDay = maxUpwellMS * k_SecondsPerDay;
    }

    void ComputeWindStressCurl(const SphereMeshFV& mesh,
                               const EdgeUnitField& units,
                               const OceanState& state,
                               std::vector<float>& out_curl)
    {
        // curl_z(tau) = div(tau x n) = div(tau_north, -tau_east).
        const size_t n = static_cast<size_t>(mesh.CellCount);
        std::vector<float> tauCrossNorth(n);

        for (size_t i = 0; i < n; ++i)
        {
            tauCrossNorth[i] = -state.WindStressEast[i];
        }

        const TangentField tauCross{ state.WindStressNorth, tauCrossNorth };
        ComputeTangentDivergence(mesh, units, state.StommelOcean, tauCross, false, out_curl);
    }

    void BuildStommelSystem(const SphereMeshFV& mesh,
                            std::span<const uint8_t> stommel_ocean,
                            double friction_r,
                            double rotation_rate,
                            ScalarLinearSystem& out_sys)
    {
        const int32_t cellCount = mesh.CellCount;
        const size_t n = static_cast<size_t>(cellCount);
        out_sys.Order = mesh.Order;
        out_sys.CellCount = cellCount;
        out_sys.StencilSize = k_StommelStencil;
        out_sys.CoarseOffScale = 1.0f;
        out_sys.Diag.assign(n, 1.0f);

        for (size_t e = 0; e < k_StommelStencil; ++e)
        {
            out_sys.Nbr[e].resize(n);
            out_sys.Off[e].assign(n, 0.0f);
        }

        const double twoOmegaOverR = 2.0 * rotation_rate / std::max(mesh.RadiusM, 1.0);
        const double rowScale = mesh.CellAreaM2 / friction_r;

        for (int32_t i = 0; i < cellCount; ++i)
        {
            const size_t si = static_cast<size_t>(i);

            if (stommel_ocean[si] == 0u)
            {
                for (size_t e = 0; e < k_StommelStencil; ++e)
                {
                    out_sys.Nbr[e][si] = i;
                }

                continue;
            }

            double diag = 0.0;

            for (size_t e = 0; e < k_StommelStencil; ++e)
            {
                const float wLap =
                    static_cast<float>(friction_r * static_cast<double>(mesh.LapGeom[e][si]) * rowScale);
                out_sys.Nbr[e][si] = mesh.LapNbr[e][si];
                out_sys.Off[e][si] = -wLap;
                diag += static_cast<double>(wLap);
            }

            // Central-difference beta * dpsi/dx mapped onto the matching LapNbr slots.
            const double beta = twoOmegaOverR * static_cast<double>(mesh.CosLat[si]);
            double a00 = 0.0;
            double a01 = 0.0;
            double a11 = 0.0;
            std::array<double, k_EdgeCount> dxArr{};
            std::array<double, k_EdgeCount> dyArr{};
            std::array<double, k_EdgeCount> wArr{};

            for (size_t e = 0; e < k_EdgeCount; ++e)
            {
                const EdgeOutwardUnit unit = ComputeEdgeOutwardUnit(mesh, i, mesh.EdgeNbr[e][si]);
                const double dx = unit.East * unit.DistanceM;
                const double dy = unit.North * unit.DistanceM;
                const double w = 1.0 / std::max(unit.DistanceM * unit.DistanceM, 1.0);
                dxArr[e] = dx;
                dyArr[e] = dy;
                wArr[e] = w;
                a00 += w * dx * dx;
                a01 += w * dx * dy;
                a11 += w * dy * dy;
            }

            const double det = a00 * a11 - a01 * a01;

            // Upwind beta * dpsi/dx mapped onto matching LapNbr slots so every MG level stays an M-matrix.
            if (det > 1e-18)
            {
                for (size_t e = 0; e < k_EdgeCount; ++e)
                {
                    const int32_t nb = mesh.EdgeNbr[e][si];
                    const double gradCoeff = (a11 * dxArr[e] - a01 * dyArr[e]) * wArr[e] / det;
                    const double c = beta * gradCoeff * rowScale;

                    if (c >= 0.0)
                    {
                        continue;
                    }

                    const double upwindC = 2.0 * c;

                    for (size_t s = 0; s < k_StommelStencil; ++s)
                    {
                        if (out_sys.Nbr[s][si] == nb)
                        {
                            out_sys.Off[s][si] += static_cast<float>(upwindC);
                            diag -= upwindC;
                            break;
                        }
                    }
                }
            }

            out_sys.Diag[si] = static_cast<float>(diag);
        }
    }

    void PinFirstCell(ScalarLinearSystem& sys) noexcept
    {
        sys.Diag[0] = 1.0f;

        for (size_t e = 0; e < static_cast<size_t>(sys.StencilSize); ++e)
        {
            sys.Nbr[e][0] = 0;
            sys.Off[e][0] = 0.0f;
        }
    }

    void AssembleIslandSystem(const SphereMeshFV& mesh,
                              const OceanState& state,
                              const IslandBasis& basis,
                              double friction_r,
                              std::span<const double> psi0,
                              std::vector<double>& out_mat,
                              std::vector<double>& out_rhs)
    {
        const size_t count = static_cast<size_t>(basis.Count);
        out_mat.assign(count * count, 0.0);
        out_rhs.assign(count, 0.0);

        for (int32_t i = 0; i < mesh.CellCount; ++i)
        {
            const size_t si = static_cast<size_t>(i);

            if (state.StommelOcean[si] == 0u)
            {
                continue;
            }

            for (size_t e = 0; e < k_EdgeCount; ++e)
            {
                const int32_t nb = mesh.EdgeNbr[e][si];
                const size_t snb = static_cast<size_t>(nb);
                const int32_t island = state.IslandId[snb];

                if (island < 1 || island > basis.Count)
                {
                    continue;
                }

                const size_t row = static_cast<size_t>(island - 1);
                const double edgeLen = static_cast<double>(mesh.EdgeLenM[e][si]);
                const double edgeDist = std::max(static_cast<double>(mesh.EdgeDistM[e][si]), 1.0);
                const double geom = friction_r * (edgeLen / edgeDist);

                // Coast tangent dl = n_edge x r_hat = (n_north, -n_east).
                const EdgeOutwardUnit unit = ComputeEdgeOutwardUnit(mesh, i, nb);
                const double tauEast = static_cast<double>(state.WindStressEast[si]);
                const double tauNorth = static_cast<double>(state.WindStressNorth[si]);
                const double tauDotDl = (tauEast * unit.North - tauNorth * unit.East)
                    * (edgeLen / k_RhoOcean);

                out_rhs[row] += tauDotDl - geom * (psi0[si] - psi0[snb]);

                for (size_t k = 0; k < count; ++k)
                {
                    const std::vector<double>& pk = basis.Psi[k];

                    if (!pk.empty())
                    {
                        out_mat[row * count + k] += geom * (pk[si] - pk[snb]);
                    }
                }
            }
        }
    }

    void AddIslandCirculation(const SphereMeshFV& mesh,
                              const OceanState& state,
                              const IslandBasis& basis,
                              double friction_r,
                              std::span<const double> psi0,
                              std::vector<double>& psi_final)
    {
        if (basis.Count <= 0)
        {
            return;
        }

        std::vector<double> mat;
        std::vector<double> rhsC;
        std::vector<double> islandPsi;
        AssembleIslandSystem(mesh, state, basis, friction_r, psi0, mat, rhsC);

        if (!SolveSmallDenseSystem(basis.Count, mat, rhsC, islandPsi))
        {
            return;
        }

        // Circumpolar channel velocity cap (F11).
        const double maxAllowedPsi = k_MaxChannelVelMS * k_RefDepthM * (mesh.DxM * 4.0);

        for (size_t k = 0; k < static_cast<size_t>(basis.Count); ++k)
        {
            const std::vector<double>& pk = basis.Psi[k];

            if (pk.empty())
            {
                continue;
            }

            AxpyDouble(psi_final, std::clamp(islandPsi[k], -maxAllowedPsi, maxAllowedPsi), pk);
        }
    }

    void ComputeGyreVelocity(const SphereMeshFV& mesh,
                             std::span<const uint8_t> connected_ocean,
                             OceanState& state)
    {
        // Gyre transport velocity u_T = k x grad(psi) = (-dpsi/dy, dpsi/dx).
        const size_t n = static_cast<size_t>(mesh.CellCount);
        std::vector<float> gradEast;
        std::vector<float> gradNorth;
        ComputeTangentGradientOnOcean(mesh, state.StommelOcean, state.Psi, gradEast, gradNorth);
        state.GyreVelEast.assign(n, 0.0f);
        state.GyreVelNorth.assign(n, 0.0f);
        constexpr double k_MaxTransport = k_MaxChannelVelMS * k_RefDepthM;

        for (size_t i = 0; i < n; ++i)
        {
            if (connected_ocean[i] == 0u)
            {
                continue;
            }

            const double ve = -static_cast<double>(gradNorth[i]);
            const double vn = static_cast<double>(gradEast[i]);
            const double speed = std::hypot(ve, vn);
            const double scale = (speed > k_MaxTransport && speed > 1e-12) ? (k_MaxTransport / speed) : 1.0;

            state.GyreVelEast[i] = static_cast<float>(ve * scale);
            state.GyreVelNorth[i] = static_cast<float>(vn * scale);
        }
    }

    bool SolveSmallDenseSystem(int32_t n,
                               std::vector<double>& mat,
                               std::vector<double>& rhs,
                               std::vector<double>& out_x)
    {
        const size_t ns = static_cast<size_t>(n);
        out_x.assign(ns, 0.0);

        for (size_t col = 0; col < ns; ++col)
        {
            size_t pivotRow = col;
            double maxAbs = std::abs(mat[col * ns + col]);

            for (size_t row = col + 1u; row < ns; ++row)
            {
                const double val = std::abs(mat[row * ns + col]);

                if (val > maxAbs)
                {
                    maxAbs = val;
                    pivotRow = row;
                }
            }

            if (maxAbs <= 1e-24)
            {
                return false;
            }

            if (pivotRow != col)
            {
                for (size_t j = col; j < ns; ++j)
                {
                    std::swap(mat[col * ns + j], mat[pivotRow * ns + j]);
                }

                std::swap(rhs[col], rhs[pivotRow]);
            }

            const double pivot = mat[col * ns + col];

            for (size_t row = col + 1u; row < ns; ++row)
            {
                const double factor = mat[row * ns + col] / pivot;

                for (size_t j = col; j < ns; ++j)
                {
                    mat[row * ns + j] -= factor * mat[col * ns + j];
                }

                rhs[row] -= factor * rhs[col];
            }
        }

        for (size_t row = ns; row-- > 0u;)
        {
            double sum = rhs[row];

            for (size_t j = row + 1u; j < ns; ++j)
            {
                sum -= mat[row * ns + j] * out_x[j];
            }

            out_x[row] = sum / mat[row * ns + row];
        }

        return true;
    }
}
}
