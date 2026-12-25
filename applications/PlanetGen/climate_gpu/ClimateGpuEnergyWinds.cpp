#include "ClimateGpuEnergyWinds.hpp"
#include "AtmosphereWinds.hpp"
#include "ClimateGpuOps.hpp"
#include "ClimateGpuTypes.hpp"
#include "ClimateMath.hpp"
#include "ClimateTypes.hpp"
#include "Declarations.hpp"
#include "GraphBuilder.hpp"
#include "Insolation.hpp"
#include "LoomKeys.hpp"
#include "OceanCirculation.hpp"
#include "PassBuilders.hpp"
#include "ClimateConstants.hpp"
#include "SeasonalEbm.hpp"
#include "SequenceBuilder.hpp"
#include "SphereMeshFV.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <utility>
#include <vector>

namespace planet::climate::gpu
{
namespace
{
    constexpr double k_EarthOmega = 7.292115e-5;
    constexpr double k_EarthPressurePa = 101325.0;
    constexpr double k_EarthRadiusKm = 6371.0;
    constexpr double k_MinStommelFriction = 2.0e-6;
    constexpr double k_RhoOcean = 1025.0;
    constexpr double k_RadToDeg = 180.0 / std::numbers::pi;
    constexpr double k_HblM = 3000.0;
    constexpr int32_t k_MinIslandCells = 4;
    constexpr int32_t k_ItczThreadsPerBin = 64;
    constexpr loom::RunPolicy k_Trigger = loom::RunPolicy::OnTrigger;
    constexpr loom::QueueAffinity k_Queue = loom::QueueAffinity::Graphics;

    constexpr loom::ResourceKey<loom::Buffer> EwAlbedoMonthlyKey{ "Climate.Thermal.AlbedoMonthly" };
    constexpr loom::ResourceKey<loom::Buffer> EwF0Key{ "Climate.Thermal.F0" };
    constexpr loom::ResourceKey<loom::Buffer> EwF1Key{ "Climate.Thermal.F1" };
    constexpr loom::ResourceKey<loom::Buffer> EwF2Key{ "Climate.Thermal.F2" };
    constexpr loom::ResourceKey<loom::Buffer> EwT1Key{ "Climate.Thermal.T1" };
    constexpr loom::ResourceKey<loom::Buffer> EwT2Key{ "Climate.Thermal.T2" };
    constexpr loom::ResourceKey<loom::Buffer> EwCellDKey{ "Climate.Thermal.CellD" };
    constexpr loom::ResourceKey<loom::Buffer> EwHeatCapKey{ "Climate.Thermal.HeatCap" };
    constexpr loom::ResourceKey<loom::Buffer> EwEkmanKey{ "Climate.Ocean.Ekman" };
    constexpr loom::ResourceKey<loom::Buffer> EwGyreVelKey{ "Climate.Ocean.GyreVel" };
    constexpr loom::ResourceKey<loom::Buffer> EwUpwellingMSKey{ "Climate.Ocean.UpwellingMS" };
    constexpr loom::ResourceKey<loom::Buffer> EwUpwellRhsKey{ "Climate.Ocean.UpwellRhs" };
    constexpr loom::ResourceKey<loom::Buffer> EwUpwellReturnWKey{ "Climate.Ocean.UpwellReturnW" };
    constexpr loom::ResourceKey<loom::Buffer> EwUpwellSumsKey{ "Climate.Ocean.UpwellSums" };
    constexpr loom::ResourceKey<loom::Buffer> EwPartialF4Key{ "Climate.EnergyWinds.PartialF4" };
    constexpr loom::ResourceKey<loom::Buffer> EwTempSlMonthlyKey{ "Climate.Thermal.TempSlMonthly" };
    constexpr loom::ResourceKey<loom::Buffer> EwRingMeanTKey{ "Climate.Winds.RingMeanT" };
    constexpr loom::ResourceKey<loom::Buffer> EwRawItczKey{ "Climate.Winds.RawItcz" };
    constexpr loom::ResourceKey<loom::Buffer> EwSmoothItczKey{ "Climate.Winds.SmoothItcz" };
    constexpr loom::ResourceKey<loom::Buffer> EwRingZonalTauVKey{ "Climate.Winds.RingZonalTauV" };
    constexpr loom::ResourceKey<loom::Buffer> EwRingRawTauMeanKey{ "Climate.Winds.RingRawTauMean" };
    constexpr loom::ResourceKey<loom::Buffer> EwAnnualZonalWindKey{ "Climate.Winds.AnnualZonalWind" };
    constexpr loom::ResourceKey<loom::Buffer> EwRawStressKey{ "Climate.Winds.RawStress" };
    constexpr loom::ResourceKey<loom::Buffer> EwMonthlySeaIceKey{ "Climate.Thermal.MonthlySeaIce" };
    constexpr loom::ResourceKey<loom::Buffer> EwStommelBasisKey{ "Climate.Ocean.StommelBasis" };

    void ImportBuffer(loom::GraphBuilder& graph, loom::ResourceKey<loom::Buffer> key, int64_t bytes);
    void DeclarePersistent(loom::GraphBuilder& graph, loom::ResourceKey<loom::Buffer> key, int64_t bytes);
    void BindEbmCommonInputs(loom::DispatchBuilder& pass);
    void EmitInitAndInsolationGroups(loom::GraphBuilder& graph,
                                     loom::SequenceBuilder& seq,
                                     int32_t cells,
                                     int32_t rings);
    void EmitStommelPreSolveGroups(loom::GraphBuilder& graph,
                                   loom::SequenceBuilder& seq,
                                   int32_t cells,
                                   const ClimateScalarLevelKeys& s0);
    void EmitStommelPostSolveGroups(loom::GraphBuilder& graph,
                                    loom::SequenceBuilder& seq,
                                    int32_t cells);
    void EmitEbmPreSolveGroups(loom::GraphBuilder& graph,
                               loom::SequenceBuilder& seq,
                               int32_t cells,
                               const ClimateScalarLevelKeys& s0,
                               const ClimateBlock2LevelKeys& b0);
    void EmitEbmPostSolveGroups(loom::GraphBuilder& graph,
                                loom::SequenceBuilder& seq,
                                int32_t cells);
    void EmitWindsPreSolveGroups(loom::GraphBuilder& graph,
                                 loom::SequenceBuilder& seq,
                                 int32_t cells,
                                 int32_t rings,
                                 int32_t bins,
                                 const ClimateScalarLevelKeys& s0);
    void EmitWindsPostSolveGroups(loom::GraphBuilder& graph,
                                  loom::SequenceBuilder& seq,
                                  int32_t cells,
                                  int32_t rings);
}

static_assert(sizeof(ClimateEnergyWindsUniforms) == 192u);

bool BuildClimateRingWeights(const InsolationHarmonics& harmonics,
                             ClimateEnergyWindsRingWeights& out_weights)
{
    const int32_t ringCount = harmonics.RingCount;
    const int32_t sampleCount = harmonics.SamplesPerYear;

    if (ringCount <= 0 || sampleCount <= 0)
    {
        return false;
    }

    const size_t tableSize = static_cast<size_t>(ringCount) * static_cast<size_t>(k_EwMonthCount);
    out_weights.RingCount = ringCount;
    out_weights.W0.assign(tableSize, 0.0f);
    out_weights.W1Re.assign(tableSize, 0.0f);
    out_weights.W1Im.assign(tableSize, 0.0f);
    out_weights.W2Re.assign(tableSize, 0.0f);
    out_weights.W2Im.assign(tableSize, 0.0f);

    if (harmonics.DailyQ.empty())
    {
        return true;
    }

    const size_t nSamples = static_cast<size_t>(sampleCount);
    const double invN = 1.0 / static_cast<double>(sampleCount);
    const double twoInvN = 2.0 * invN;
    const double twoPi = 2.0 * std::numbers::pi;

    std::vector<double> cos1(nSamples);
    std::vector<double> sin1(nSamples);
    std::vector<double> cos2(nSamples);
    std::vector<double> sin2(nSamples);
    std::vector<size_t> m0Idx(nSamples);
    std::vector<size_t> m1Idx(nSamples);
    std::vector<double> mFrac(nSamples);

    for (size_t n = 0u; n < nSamples; ++n)
    {
        const double u = static_cast<double>(n) * invN;
        const double phase = twoPi * u;
        cos1[n] = std::cos(phase);
        sin1[n] = std::sin(phase);
        cos2[n] = std::cos(2.0 * phase);
        sin2[n] = std::sin(2.0 * phase);

        const double mf = u * 12.0;
        const int32_t m0 = static_cast<int32_t>(std::floor(mf)) % k_EwMonthCount;
        m0Idx[n] = static_cast<size_t>(m0);
        m1Idx[n] = static_cast<size_t>((m0 + 1) % k_EwMonthCount);
        mFrac[n] = mf - std::floor(mf);
    }

    for (int32_t r = 0; r < ringCount; ++r)
    {
        const size_t rowBase = static_cast<size_t>(r) * nSamples;
        const size_t outBase = static_cast<size_t>(r) * static_cast<size_t>(k_EwMonthCount);

        for (size_t n = 0u; n < nSamples; ++n)
        {
            const double q = static_cast<double>(harmonics.DailyQ[rowBase + n]);
            const double f1 = mFrac[n];
            const double f0 = 1.0 - f1;
            const double q0 = q * f0;
            const double q1 = q * f1;
            const size_t i0 = outBase + m0Idx[n];
            const size_t i1 = outBase + m1Idx[n];

            out_weights.W0[i0] += static_cast<float>(q0 * invN);
            out_weights.W1Re[i0] += static_cast<float>(q0 * cos1[n] * twoInvN);
            out_weights.W1Im[i0] -= static_cast<float>(q0 * sin1[n] * twoInvN);
            out_weights.W2Re[i0] += static_cast<float>(q0 * cos2[n] * twoInvN);
            out_weights.W2Im[i0] -= static_cast<float>(q0 * sin2[n] * twoInvN);

            out_weights.W0[i1] += static_cast<float>(q1 * invN);
            out_weights.W1Re[i1] += static_cast<float>(q1 * cos1[n] * twoInvN);
            out_weights.W1Im[i1] -= static_cast<float>(q1 * sin1[n] * twoInvN);
            out_weights.W2Re[i1] += static_cast<float>(q1 * cos2[n] * twoInvN);
            out_weights.W2Im[i1] -= static_cast<float>(q1 * sin2[n] * twoInvN);
        }
    }

    return true;
}

void PackClimateEnergyWindsStaticInputs(const SphereMeshFV& mesh,
                                        const ClimateMask& mask,
                                        const GenotypeParams& params,
                                        ClimateEnergyWindsStaticInputs& out_inputs)
{
    const int32_t cellCount = mesh.CellCount;
    const int32_t ringCount = mesh.RingCount;
    const size_t n = static_cast<size_t>(cellCount);
    const bool hasLakes = !mask.FloodedLake.empty();

    out_inputs.IslandCount = BuildStommelMaskAndIslands(mesh,
                                                        mask.ConnectedOcean,
                                                        k_MinIslandCells,
                                                        out_inputs.StommelOcean,
                                                        out_inputs.IslandId);
    out_inputs.CappedIslands = std::min(out_inputs.IslandCount, k_EwMaxIslandConstants);

    const double maxBeta = 2.0 * std::abs(params.RotationRateRadS) / std::max(mesh.RadiusM, 1.0);
    out_inputs.FrictionR = std::max(k_MinStommelFriction, 2.5 * maxBeta * mesh.DxM);
    out_inputs.BoundaryWidthCells = (maxBeta > 1e-18)
        ? (out_inputs.FrictionR / (maxBeta * mesh.DxM))
        : 100.0;
    out_inputs.PinnedFirstCell =
        (std::ranges::find(out_inputs.StommelOcean, uint8_t{ 0 }) == out_inputs.StommelOcean.end());

    // one output at a time: a single loop over all of them has more streams than the prefetcher follows
    InterleaveFour({ mesh.DirX, mesh.DirY, mesh.DirZ, mesh.SinLat }, out_inputs.CellDirSinLat);
    InterleaveFour({ mesh.EastX, mesh.EastY, mesh.EastZ, mesh.CosLat }, out_inputs.CellBasisEast);
    InterleaveFour({ mesh.NorthX, mesh.NorthY, mesh.NorthZ, mask.ElevKm }, out_inputs.CellBasisNorth);
    InterleaveFour({ mesh.EdgeNbr[0], mesh.EdgeNbr[1], mesh.EdgeNbr[2], mesh.EdgeNbr[3] }, out_inputs.EdgeNbr);
    InterleaveFour({ mesh.EdgeLenM[0], mesh.EdgeLenM[1], mesh.EdgeLenM[2], mesh.EdgeLenM[3] }, out_inputs.EdgeLenM);

    const std::span neighbors{ mesh.LapNbr };
    const std::span weights{ mesh.LapGeom };
    InterleaveLaplacian(neighbors.first<4>(), weights.first<4>(), out_inputs.LapNbr03, out_inputs.LapGeom03);
    InterleaveLaplacian(neighbors.last<4>(), weights.last<4>(), out_inputs.LapNbr47, out_inputs.LapGeom47);

    out_inputs.CellRingIdx.resize(n);
    out_inputs.CellMaskFlags.resize(n);
    out_inputs.CellLonFracLat.resize(n * 2u);

    std::vector<uint32_t> ringCounts(static_cast<size_t>(ringCount), 0u);
    std::vector<uint32_t> binCounts(static_cast<size_t>(k_EwLonBinCount), 0u);
    std::vector<int32_t> cellBin(n, 0);

    // One-time cell flags, map coordinates & CSR bucket counts (SIMD exception (a): startup marshaling).
    for (int32_t i = 0; i < cellCount; ++i)
    {
        const size_t si = static_cast<size_t>(i);
        const uint32_t oceanBit = (mask.ConnectedOcean[si] != 0u) ? 1u : 0u;
        const uint32_t lakeBit = (hasLakes && mask.FloodedLake[si] != 0u) ? 2u : 0u;
        const uint32_t stommelBit = (out_inputs.StommelOcean[si] != 0u) ? 4u : 0u;

        const uint32_t ring = static_cast<uint32_t>(mesh.RingIndex[si]);
        out_inputs.CellRingIdx[si] = ring;
        ++ringCounts[ring];
        out_inputs.CellMaskFlags[si] = oceanBit | lakeBit | stommelBit;

        double lon = std::atan2(static_cast<double>(mesh.DirY[si]), static_cast<double>(mesh.DirX[si]));

        if (lon < 0.0)
        {
            lon += 2.0 * std::numbers::pi;
        }

        const double binFloat = (lon / (2.0 * std::numbers::pi)) * static_cast<double>(k_EwLonBinCount);
        const int32_t bin = std::clamp(static_cast<int32_t>(std::floor(binFloat)), 0, k_EwLonBinCount - 1);
        const double sinLat = std::clamp(static_cast<double>(mesh.SinLat[si]), -1.0, 1.0);
        const double latDeg = std::asin(sinLat) * k_RadToDeg;

        cellBin[si] = bin;
        ++binCounts[static_cast<size_t>(bin)];
        out_inputs.CellLonFracLat[si * 2u + 0u] = static_cast<float>(binFloat - 0.5);
        out_inputs.CellLonFracLat[si * 2u + 1u] = static_cast<float>(latDeg);
    }

    out_inputs.RingStart.assign(static_cast<size_t>(ringCount) + 1u, 0u);
    out_inputs.RingSinLat = mesh.RingSinLat;

    for (size_t r = 0u; r < static_cast<size_t>(ringCount); ++r)
    {
        out_inputs.RingStart[r + 1u] = out_inputs.RingStart[r] + ringCounts[r];
    }

    out_inputs.LonBinStart.assign(static_cast<size_t>(k_EwLonBinCount) + 1u, 0u);

    for (size_t b = 0u; b < static_cast<size_t>(k_EwLonBinCount); ++b)
    {
        out_inputs.LonBinStart[b + 1u] = out_inputs.LonBinStart[b] + binCounts[b];
    }

    std::vector<uint32_t> ringCursor = out_inputs.RingStart;
    std::vector<uint32_t> binCursor = out_inputs.LonBinStart;
    out_inputs.RingCells.resize(n);
    out_inputs.LonBinCells.resize(n);

    for (int32_t i = 0; i < cellCount; ++i)
    {
        const size_t si = static_cast<size_t>(i);
        const uint32_t r = out_inputs.CellRingIdx[si];
        const size_t b = static_cast<size_t>(cellBin[si]);
        out_inputs.RingCells[ringCursor[r]++] = static_cast<uint32_t>(i);
        out_inputs.LonBinCells[binCursor[b]++] = static_cast<uint32_t>(i);
    }

    // Sparse coastal edges for exact double-precision island circulation solve (K <= 12).
    out_inputs.CoastalEdges.clear();

    if (out_inputs.CappedIslands > 0)
    {
        for (int32_t i = 0; i < cellCount; ++i)
        {
            const size_t si = static_cast<size_t>(i);

            if (out_inputs.StommelOcean[si] == 0u)
            {
                continue;
            }

            for (size_t e = 0u; e < 4u; ++e)
            {
                const int32_t nb = mesh.EdgeNbr[e][si];
                const int32_t island = out_inputs.IslandId[static_cast<size_t>(nb)];

                if (island < 1 || island > out_inputs.CappedIslands)
                {
                    continue;
                }

                const double edgeLen = static_cast<double>(mesh.EdgeLenM[e][si]);
                const double edgeDist = std::max(static_cast<double>(mesh.EdgeDistM[e][si]), 1.0);
                const EdgeOutwardUnit unit = ComputeEdgeOutwardUnit(mesh, i, nb);
                out_inputs.CoastalEdges.push_back(CoastalIslandEdge
                {
                    .OceanCell = i,
                    .IslandCell = nb,
                    .IslandRow = island - 1,
                    .Geom = out_inputs.FrictionR * (edgeLen / edgeDist),
                    .TauEastCoeff = unit.North * (edgeLen / k_RhoOcean),
                    .TauNorthCoeff = -unit.East * (edgeLen / k_RhoOcean),
                });
            }
        }
    }
}

bool SolveIslandDenseSystem(int32_t count,
                            std::span<const double> mat,
                            std::span<const double> rhs,
                            std::span<double> out_x)
{
    const size_t ns = static_cast<size_t>(count);

    if (count <= 0 || mat.size() < ns * ns || rhs.size() < ns || out_x.size() < ns)
    {
        return false;
    }

    std::vector<double> a(mat.begin(), mat.begin() + static_cast<std::ptrdiff_t>(ns * ns));
    std::vector<double> b(rhs.begin(), rhs.begin() + static_cast<std::ptrdiff_t>(ns));
    std::ranges::fill(out_x.subspan(0u, ns), 0.0);

    for (size_t col = 0u; col < ns; ++col)
    {
        size_t pivotRow = col;
        double maxAbs = std::abs(a[col * ns + col]);

        for (size_t row = col + 1u; row < ns; ++row)
        {
            const double val = std::abs(a[row * ns + col]);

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
                std::swap(a[col * ns + j], a[pivotRow * ns + j]);
            }

            std::swap(b[col], b[pivotRow]);
        }

        const double pivot = a[col * ns + col];

        for (size_t row = col + 1u; row < ns; ++row)
        {
            const double factor = a[row * ns + col] / pivot;

            for (size_t j = col; j < ns; ++j)
            {
                a[row * ns + j] -= factor * a[col * ns + j];
            }

            b[row] -= factor * b[col];
        }
    }

    for (size_t row = ns; row-- > 0u;)
    {
        double sum = b[row];

        for (size_t j = row + 1u; j < ns; ++j)
        {
            sum -= a[row * ns + j] * out_x[j];
        }

        out_x[row] = sum / a[row * ns + row];
    }

    return true;
}

ClimateEnergyWindsUniforms MakeClimateEnergyWindsUniforms(const SphereMeshFV& mesh,
                                                          const GenotypeParams& params,
                                                          int32_t island_count,
                                                          double friction_r,
                                                          bool pin_first_cell)
{
    const ClimateConstants pc = MakeClimateConstants(params);
    const MatsunoGillParams mg = ComputeMatsunoGillParams(pc);
    const double omega = std::max(std::abs(params.RotationRateRadS), 1.0e-12);
    const double hadleyDeg = std::min(30.0 * std::sqrt(k_EarthOmega / omega), 90.0);
    const int32_t bandCount = std::clamp(static_cast<int32_t>(std::llround(3.0 * std::sqrt(omega / k_EarthOmega))), 1, 9);
    const double binWidthKm = (2.0 * std::numbers::pi * params.RadiusKm) / static_cast<double>(k_EwLonBinCount);
    const double sigmaBins = std::max(2500.0 / std::max(binWidthKm, 1.0), 1.0);
    const int32_t itczRadius = std::min(static_cast<int32_t>(std::ceil(3.0 * sigmaBins)), k_EwLonBinCount / 2);

    const double pRatio = std::max(params.SurfacePressurePa, 100.0) / k_EarthPressurePa;
    const double oRatio = omega / k_EarthOmega;
    const double rRatio = std::max(params.RadiusKm, 100.0) / k_EarthRadiusKm;
    const double diffScale = std::pow(pRatio, 0.4) * std::pow(oRatio, -0.8) * std::pow(rRatio, -1.2);
    const double diffCap = 1.44 * std::max(params.OlrB, 0.1);
    const double thermalLowPaPerK = (pc.RhoAirKgM3 * pc.GravityMS2 * k_HblM) / pc.ReferenceTempK;

    uint32_t flags = k_EwFlagHasOcean | k_EwFlagHasWinds;

    if (pin_first_cell)
    {
        flags |= k_EwFlagPinFirstCell;
    }

    if (pc.Spin == SpinMode::LockedToStar)
    {
        flags |= k_EwFlagTidalLock;
    }

    if (params.IceStartCold)
    {
        flags |= k_EwFlagIceStartCold;
    }

    return ClimateEnergyWindsUniforms
    {
        .CellCount = static_cast<uint32_t>(mesh.CellCount),
        .RingCount = static_cast<uint32_t>(mesh.RingCount),
        .PartialCount = static_cast<uint32_t>((mesh.CellCount + k_ClimateReduceThreads - 1) / k_ClimateReduceThreads),
        .MonthIndex = 0u,
        .Flags = flags,
        .BandCount = static_cast<uint32_t>(bandCount),
        .IslandCount = static_cast<uint32_t>(std::max(0, island_count)),
        .ActiveIslandId = 0u,
        .RadiusM = static_cast<float>(mesh.RadiusM),
        .CellAreaM2 = static_cast<float>(mesh.CellAreaM2),
        .DxM = static_cast<float>(mesh.DxM),
        .RotationRateRadS = static_cast<float>(params.RotationRateRadS),
        .SurfacePressurePa = static_cast<float>(pc.SurfacePressurePa),
        .GreenhouseA = static_cast<float>(params.GreenhouseA),
        .OlrB = static_cast<float>(params.OlrB),
        .RelHumidity = static_cast<float>(params.RelHumidity),
        .BaseDiffusivity = static_cast<float>(params.BaseDiffusivityWPerM2K),
        .DryDiffusivityForMoist = static_cast<float>(params.DryDiffusivityForMoistWPerM2K),
        .OceanMixedLayerM = static_cast<float>(params.OceanMixedLayerM),
        .LandHeatCapJPerM2K = static_cast<float>(params.LandHeatCapJPerM2K),
        .ShallowLakeM = static_cast<float>(params.ShallowLakeM),
        .DiffusivityScale = static_cast<float>(diffScale),
        .DiffusivityCap = static_cast<float>(diffCap),
        .FrictionR = static_cast<float>(friction_r),
        .HadleyWidthDeg = static_cast<float>(hadleyDeg),
        .ItczSigmaBins = static_cast<float>(sigmaBins),
        .Harmonic = 1.0f,
        .AlbedoRelax = 1.0f,
        .UseMoistD = params.UseMoistD ? 1u : 0u,
        .ItczRadius = itczRadius,
        .LandAlbedo = static_cast<float>(params.LandAlbedo),
        .IceAlbedo = static_cast<float>(ComputeIceAlbedo(params.StarTemperatureK)),
        .OmegaOrbRadS = static_cast<float>(pc.OmegaOrbRadS),
        .GravityMS2 = static_cast<float>(pc.GravityMS2),
        .RhoAirKgM3 = static_cast<float>(pc.RhoAirKgM3),
        .SpecificHeatCp = static_cast<float>(pc.SpecificHeatCp),
        .WaterAirMolarRatio = static_cast<float>(pc.WaterAirMolarRatio),
        .LapseRateKPerKm = static_cast<float>(pc.LapseRateKPerKm),
        .ReferenceTempK = static_cast<float>(pc.ReferenceTempK),
        .ThermalLowPaPerK = static_cast<float>(thermalLowPaPerK),
        .ObliquityDeg = static_cast<float>(pc.ObliquityDeg),
        .ScaleHeightM = static_cast<float>(pc.ScaleHeightM),
        .DryLapseRateKPerKm = static_cast<float>(pc.DryLapseRateKPerKm),
        .EadyThermalWindCoeff = static_cast<float>(pc.EadyThermalWindCoeff),
        .GasConstantRd = static_cast<float>(pc.GasConstantRd),
        .MgC2TauRad = static_cast<float>(mg.C2TauRadM2),
        .MgAlphaOcean = static_cast<float>(mg.AlphaOceanS),
        .MgAlphaLand = static_cast<float>(mg.AlphaLandS),
    };
}

void DeclareClimateEnergyWindsBuffers(loom::GraphBuilder& graph, const ClimateEnergyWindsConfig& config)
{
    const int64_t n = static_cast<int64_t>(config.CellCount);
    const int64_t rings = static_cast<int64_t>(config.RingCount);
    const int64_t partials = static_cast<int64_t>(config.PartialCount);
    const int64_t f1 = n * 4;
    const int64_t f2 = n * 8;
    const int64_t f4 = n * 16;
    const int64_t monthF1 = n * k_EwMonthCount * 4;
    const int64_t ringTableF1 = rings * k_EwMonthCount * 4;
    const int64_t basisF1 = n * k_EwMaxIslandConstants * 4;

    // Static inputs (uploaded once per planet).
    ImportBuffer(graph, EwUniformsKey, static_cast<int64_t>(sizeof(ClimateEnergyWindsUniforms)));
    ImportBuffer(graph, EwCellDirSinLatKey, f4);
    ImportBuffer(graph, EwCellBasisEastKey, f4);
    ImportBuffer(graph, EwCellBasisNorthKey, f4);
    ImportBuffer(graph, EwCellRingIdxKey, f1);
    ImportBuffer(graph, EwCellMaskFlagsKey, f1);
    ImportBuffer(graph, EwIslandIdKey, f1);
    ImportBuffer(graph, EwEdgeNbrKey, f4);
    ImportBuffer(graph, EwEdgeLenMKey, f4);
    ImportBuffer(graph, EwLapNbr03Key, f4);
    ImportBuffer(graph, EwLapNbr47Key, f4);
    ImportBuffer(graph, EwLapGeom03Key, f4);
    ImportBuffer(graph, EwLapGeom47Key, f4);
    ImportBuffer(graph, EwRingW0Key, ringTableF1);
    ImportBuffer(graph, EwRingW1ReKey, ringTableF1);
    ImportBuffer(graph, EwRingW1ImKey, ringTableF1);
    ImportBuffer(graph, EwRingW2ReKey, ringTableF1);
    ImportBuffer(graph, EwRingW2ImKey, ringTableF1);
    ImportBuffer(graph, EwTidalQKey, f1);
    ImportBuffer(graph, EwRingStartKey, (rings + 1) * 4);
    ImportBuffer(graph, EwRingCellsKey, f1);
    ImportBuffer(graph, EwRingSinLatKey, rings * 4);
    ImportBuffer(graph, EwLonBinStartKey, static_cast<int64_t>(k_EwLonBinCount + 1) * 4);
    ImportBuffer(graph, EwLonBinCellsKey, f1);
    ImportBuffer(graph, EwCellLonFracLatKey, f2);
    ImportBuffer(graph, EwStommelCoeffKey, static_cast<int64_t>(k_EwMaxIslandConstants) * 4);

    // GPU-only readback targets (imported so ClimateGpuContext can copy them to staging at end of M2).
    ImportBuffer(graph, EwT0Key, f1);
    ImportBuffer(graph, EwWindStressKey, f2);
    ImportBuffer(graph, EwAnnualWindKey, f2);
    ImportBuffer(graph, EwAnnualSurfaceTauKey, f2);
    ImportBuffer(graph, EwWindScalarsKey, static_cast<int64_t>(k_EwWindScalarsCount) * 4);
    ImportBuffer(graph, EwItczMonthlyKey, monthF1);
    ImportBuffer(graph, SeaIceFracKey, f1);
    ImportBuffer(graph, UpwellingMDayKey, f1);
    ImportBuffer(graph, StommelPsiKey, f1);
    ImportBuffer(graph, TempMeanCKey, f1);
    ImportBuffer(graph, TempAmpCKey, f1);

    // Persistent GPU-only intermediates (MonthlyTempC / MonthlyWindEast / MonthlyWindNorth are imported by Moisture).
    DeclarePersistent(graph, EwAlbedoMonthlyKey, monthF1);
    DeclarePersistent(graph, EwF0Key, f1);
    DeclarePersistent(graph, EwF1Key, f2);
    DeclarePersistent(graph, EwF2Key, f2);
    DeclarePersistent(graph, EwT1Key, f2);
    DeclarePersistent(graph, EwT2Key, f2);
    DeclarePersistent(graph, EwCellDKey, f1);
    DeclarePersistent(graph, EwHeatCapKey, f1);
    DeclarePersistent(graph, EwEkmanKey, f2);
    DeclarePersistent(graph, EwGyreVelKey, f2);
    DeclarePersistent(graph, EwUpwellingMSKey, f1);
    DeclarePersistent(graph, EwUpwellRhsKey, f1);
    DeclarePersistent(graph, EwUpwellReturnWKey, f1);
    DeclarePersistent(graph, EwUpwellSumsKey, 8);
    DeclarePersistent(graph, EwPartialF4Key, partials * 16);
    DeclarePersistent(graph, EwTempSlMonthlyKey, monthF1);
    DeclarePersistent(graph, EwRingMeanTKey, rings * 4);
    DeclarePersistent(graph, EwRawItczKey, static_cast<int64_t>(k_EwLonBinCount) * 4);
    DeclarePersistent(graph, EwSmoothItczKey, static_cast<int64_t>(k_EwLonBinCount) * 4);
    DeclarePersistent(graph, EwRingZonalTauVKey, rings * 8);
    DeclarePersistent(graph, EwRingRawTauMeanKey, rings * 4);
    DeclarePersistent(graph, EwAnnualZonalWindKey, rings * 16);
    DeclarePersistent(graph, EwRawStressKey, f2);
    DeclarePersistent(graph, EwMonthlySeaIceKey, monthF1);
    DeclarePersistent(graph, EwStommelBasisKey, basisF1);
}

void EmitClimateEnergyWindsPreSolveGroups(loom::GraphBuilder& graph,
                                          loom::SequenceBuilder& seq,
                                          const ClimateEnergyWindsConfig& config,
                                          const ClimateGpuGraphLayout& layout)
{
    const int32_t cells = config.CellCount;
    const ClimateScalarLevelKeys& s0 = layout.ScalarLevels[0];
    const ClimateBlock2LevelKeys& b0 = layout.Block2Levels[0];

    EmitInitAndInsolationGroups(graph, seq, cells, config.RingCount);
    EmitStommelPreSolveGroups(graph, seq, cells, s0);
    EmitEbmPreSolveGroups(graph, seq, cells, s0, b0);
    EmitWindsPreSolveGroups(graph, seq, cells, config.RingCount, config.LonBinCount, s0);
}

void EmitClimateEnergyWindsPostSolveGroups(loom::GraphBuilder& graph,
                                           loom::SequenceBuilder& seq,
                                           const ClimateEnergyWindsConfig& config)
{
    const int32_t cells = config.CellCount;
    const int32_t rings = config.RingCount;

    EmitStommelPostSolveGroups(graph, seq, cells);
    EmitEbmPostSolveGroups(graph, seq, cells);
    EmitWindsPostSolveGroups(graph, seq, cells, rings);
}

namespace
{
    void ImportBuffer(loom::GraphBuilder& graph, loom::ResourceKey<loom::Buffer> key, int64_t bytes)
    {
        graph.Import(loom::BufferImportDeclaration
        {
            .Key = key,
            .ByteSize = bytes,
        });
    }

    void DeclarePersistent(loom::GraphBuilder& graph, loom::ResourceKey<loom::Buffer> key, int64_t bytes)
    {
        graph.Declare(loom::BufferDeclaration
        {
            .Key = key,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Size = loom::SizeSource::Bytes(bytes),
            .Cpu = loom::CpuAccess::None,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid,
        });
    }

    void BindEbmCommonInputs(loom::DispatchBuilder& pass)
    {
        pass.Bind("EwUniforms", EwUniformsKey);
        pass.Bind("EwCellDIn", EwCellDKey);
        pass.Bind("EwLapNbr03In", EwLapNbr03Key);
        pass.Bind("EwLapNbr47In", EwLapNbr47Key);
        pass.Bind("EwLapGeom03In", EwLapGeom03Key);
        pass.Bind("EwLapGeom47In", EwLapGeom47Key);
        pass.Bind("EwCellMaskFlagsIn", EwCellMaskFlagsKey);
        pass.Bind("SeaIceFracIn", SeaIceFracKey);
        pass.Bind("EwEdgeNbrIn", EwEdgeNbrKey);
        pass.Bind("EwEdgeLenMIn", EwEdgeLenMKey);
        pass.Bind("EwCellDirSinLatIn", EwCellDirSinLatKey);
        pass.Bind("EwCellBasisEastIn", EwCellBasisEastKey);
        pass.Bind("EwCellBasisNorthIn", EwCellBasisNorthKey);
        pass.Bind("EwCellRingIdxIn", EwCellRingIdxKey);
        pass.Bind("EwAnnualWindIn", EwAnnualWindKey);
        pass.Bind("EwAnnualZonalWindIn", EwAnnualZonalWindKey);
        pass.BindFrameStart("EwGyreVelIn", EwGyreVelKey);
    }

    void EmitInitAndInsolationGroups(loom::GraphBuilder& graph,
                                     loom::SequenceBuilder& seq,
                                     int32_t cells,
                                     int32_t rings)
    {
        const auto buildInitState = [cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "EwInitStateCS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("EwCellMaskFlagsIn", EwCellMaskFlagsKey);
            pass.Bind("EwAlbedoMonthlyRW", EwAlbedoMonthlyKey, loom::AccessModifier::WriteOnly);
            pass.Bind("SeaIceFracOut", SeaIceFracKey, loom::AccessModifier::WriteOnly);
            pass.Bind("EwT0Out", EwT0Key, loom::AccessModifier::WriteOnly);
            pass.Bind("EwT1Out", EwT1Key, loom::AccessModifier::WriteOnly);
            pass.Bind("EwT2Out", EwT2Key, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };

        const auto buildInitRingTemp = [rings](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "WindsInitRingTempCS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("EwRingSinLatIn", EwRingSinLatKey);
            pass.Bind("EwRingMeanTOut", EwRingMeanTKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(rings, 1, 1);
        };

        const auto buildInitZonalMomentum = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "WindsZonalMomentumCS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("EwRingSinLatIn", EwRingSinLatKey);
            pass.Bind("EwRingStartIn", EwRingStartKey);
            pass.Bind("EwRingMeanTIn", EwRingMeanTKey);
            pass.Bind("EwRingZonalTauVOut", EwRingZonalTauVKey, loom::AccessModifier::WriteOnly);
            pass.Bind("EwWindScalarsRW", EwWindScalarsKey);
            pass.DispatchThreads(1, 1, 1);
        };

        const auto buildInitApply = [cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "WindsInitApplyCS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("EwCellRingIdxIn", EwCellRingIdxKey);
            pass.Bind("EwRingZonalTauVIn", EwRingZonalTauVKey);
            pass.Bind("EwCellMaskFlagsIn", EwCellMaskFlagsKey);
            pass.Bind("EwAnnualWindRW", EwAnnualWindKey, loom::AccessModifier::WriteOnly);
            pass.Bind("EwAnnualSurfaceTauRW", EwAnnualSurfaceTauKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };

        const auto buildAnnualRingMean = [rings](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "WindsAnnualRingMeanCS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("EwRingStartIn", EwRingStartKey);
            pass.Bind("EwRingCellsIn", EwRingCellsKey);
            pass.Bind("EwCellMaskFlagsIn", EwCellMaskFlagsKey);
            pass.Bind("EwAnnualWindIn", EwAnnualWindKey);
            pass.Bind("EwAnnualZonalWindOut", EwAnnualZonalWindKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(rings, 1, 1);
        };

        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateEwInitGroup);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.EnergyWinds.InitState"),
                            k_Trigger,
                            k_Queue,
                            buildInitState);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Winds.InitRingTemp"),
                            k_Trigger,
                            k_Queue,
                            buildInitRingTemp);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Winds.InitZonalMomentum"),
                            k_Trigger,
                            k_Queue,
                            buildInitZonalMomentum);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Winds.InitApply"),
                            k_Trigger,
                            k_Queue,
                            buildInitApply);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Winds.AnnualRingMean"),
                            k_Trigger,
                            k_Queue,
                            buildAnnualRingMean);
        }

        const auto buildInsolation = [cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "InsolationProjectCS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("EwAlbedoMonthlyIn", EwAlbedoMonthlyKey);
            pass.Bind("EwTidalQIn", EwTidalQKey);
            pass.Bind("EwCellRingIdxIn", EwCellRingIdxKey);
            pass.Bind("EwRingW0In", EwRingW0Key);
            pass.Bind("EwRingW1ReIn", EwRingW1ReKey);
            pass.Bind("EwRingW1ImIn", EwRingW1ImKey);
            pass.Bind("EwRingW2ReIn", EwRingW2ReKey);
            pass.Bind("EwRingW2ImIn", EwRingW2ImKey);
            pass.Bind("EwF0Out", EwF0Key, loom::AccessModifier::WriteOnly);
            pass.Bind("EwF1Out", EwF1Key, loom::AccessModifier::WriteOnly);
            pass.Bind("EwF2Out", EwF2Key, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };

        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateInsolationGroup);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Thermal.InsolationProject"),
                            k_Trigger,
                            k_Queue,
                            buildInsolation);
        }
    }

    void EmitStommelPreSolveGroups(loom::GraphBuilder& graph,
                                   loom::SequenceBuilder& seq,
                                   int32_t cells,
                                   const ClimateScalarLevelKeys& s0)
    {
        const auto buildWindStressEkman = [cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "StommelWindStressEkmanCS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("EwCellMaskFlagsIn", EwCellMaskFlagsKey);
            pass.Bind("EwAnnualWindIn", EwAnnualWindKey);
            pass.Bind("EwCellDirSinLatIn", EwCellDirSinLatKey);
            pass.Bind("EwWindStressOut", EwWindStressKey, loom::AccessModifier::WriteOnly);
            pass.Bind("EwEkmanOut", EwEkmanKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };

        const auto buildCurlAndUpwell = [cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "StommelCurlAndUpwellCS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("EwCellMaskFlagsIn", EwCellMaskFlagsKey);
            pass.Bind("EwEkmanIn", EwEkmanKey);
            pass.Bind("EwEdgeNbrIn", EwEdgeNbrKey);
            pass.Bind("EwEdgeLenMIn", EwEdgeLenMKey);
            pass.Bind("EwCellDirSinLatIn", EwCellDirSinLatKey);
            pass.Bind("EwCellBasisEastIn", EwCellBasisEastKey);
            pass.Bind("EwCellBasisNorthIn", EwCellBasisNorthKey);
            pass.Bind("EwWindStressIn", EwWindStressKey);
            pass.Bind("EwUpwellingMSOut", EwUpwellingMSKey, loom::AccessModifier::WriteOnly);
            pass.Bind("UpwellingMDayOut", UpwellingMDayKey, loom::AccessModifier::WriteOnly);
            pass.Bind("ScalarOuterBOut", ClimateScalarOuterBKey, loom::AccessModifier::WriteOnly);
            pass.Bind("ScalarOuterXRW", ClimateScalarOuterXKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };

        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateStommelPrepGroup);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Ocean.StommelWindStressEkman"),
                            k_Trigger,
                            k_Queue,
                            buildWindStressEkman);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Ocean.StommelCurlAndUpwell"),
                            k_Trigger,
                            k_Queue,
                            buildCurlAndUpwell);
        }

        const auto buildStommelAssemble = [cells, s0](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "StommelAssembleCS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("EwCellMaskFlagsIn", EwCellMaskFlagsKey);
            pass.Bind("EwLapNbr03In", EwLapNbr03Key);
            pass.Bind("EwLapNbr47In", EwLapNbr47Key);
            pass.Bind("EwLapGeom03In", EwLapGeom03Key);
            pass.Bind("EwLapGeom47In", EwLapGeom47Key);
            pass.Bind("EwCellBasisEastIn", EwCellBasisEastKey);
            pass.Bind("EwCellBasisNorthIn", EwCellBasisNorthKey);
            pass.Bind("EwCellDirSinLatIn", EwCellDirSinLatKey);
            pass.Bind("EwEdgeNbrIn", EwEdgeNbrKey);
            pass.Bind("ScalarDiagOut", s0.Diag, loom::AccessModifier::WriteOnly);
            pass.Bind("Nbr03Out", s0.Nbr03, loom::AccessModifier::WriteOnly);
            pass.Bind("Nbr47Out", s0.Nbr47, loom::AccessModifier::WriteOnly);
            pass.Bind("ScalarOff03Out", s0.Off03, loom::AccessModifier::WriteOnly);
            pass.Bind("ScalarOff47Out", s0.Off47, loom::AccessModifier::WriteOnly);
            pass.Bind("ActiveMaskOut", s0.ActiveMask, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };

        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateStommelAssembleGroup);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Ocean.StommelAssemble"),
                            k_Trigger,
                            k_Queue,
                            buildStommelAssemble);
        }

        const auto buildInitBasis = [cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "StommelInitBasisCS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("EwIslandIdIn", EwIslandIdKey);
            pass.Bind("ScalarOuterXRW", ClimateScalarOuterXKey, loom::AccessModifier::WriteOnly);
            pass.Bind("ScalarOuterBOut", ClimateScalarOuterBKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };

        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateStommelInitBasisGroup);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Ocean.StommelInitBasis"),
                            k_Trigger,
                            k_Queue,
                            buildInitBasis);
        }
    }

    void EmitStommelPostSolveGroups(loom::GraphBuilder& graph,
                                    loom::SequenceBuilder& seq,
                                    int32_t cells)
    {
        const auto buildCopyPsi0 = [cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "StommelCopyPsi0CS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("EwCellMaskFlagsIn", EwCellMaskFlagsKey);
            pass.Bind("ScalarOuterXIn", ClimateScalarOuterXKey);
            pass.Bind("StommelPsiRW", StommelPsiKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };

        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateStommelCopyPsi0Group);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Ocean.StommelCopyPsi0"),
                            k_Trigger,
                            k_Queue,
                            buildCopyPsi0);
        }

        const auto buildStoreBasis = [cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "StommelStoreBasisCS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("ScalarOuterXIn", ClimateScalarOuterXKey);
            pass.Bind("EwStommelBasisRW", EwStommelBasisKey);
            pass.DispatchThreads(cells, 1, 1);
        };

        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateStommelStoreBasisGroup);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Ocean.StommelStoreBasis"),
                            k_Trigger,
                            k_Queue,
                            buildStoreBasis);
        }

        const auto buildCombineBasis = [cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "StommelCombineBasisCS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("EwCellMaskFlagsIn", EwCellMaskFlagsKey);
            pass.Bind("EwStommelCoeffIn", EwStommelCoeffKey);
            pass.Bind("EwStommelBasisIn", EwStommelBasisKey);
            pass.Bind("StommelPsiRW", StommelPsiKey);
            pass.DispatchThreads(cells, 1, 1);
        };

        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateStommelCombineBasisGroup);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Ocean.StommelCombineBasis"),
                            k_Trigger,
                            k_Queue,
                            buildCombineBasis);
        }

        const auto buildOceanVel = [cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "OceanVelUpwellCS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("EwCellMaskFlagsIn", EwCellMaskFlagsKey);
            pass.Bind("StommelPsiIn", StommelPsiKey);
            pass.Bind("EwEdgeNbrIn", EwEdgeNbrKey);
            pass.Bind("EwCellDirSinLatIn", EwCellDirSinLatKey);
            pass.Bind("EwCellBasisEastIn", EwCellBasisEastKey);
            pass.Bind("EwCellBasisNorthIn", EwCellBasisNorthKey);
            pass.Bind("EwUpwellingMSIn", EwUpwellingMSKey);
            pass.Bind("EwGyreVelOut", EwGyreVelKey, loom::AccessModifier::WriteOnly);
            pass.Bind("UpwellingMDayOut", UpwellingMDayKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };

        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateOceanVelGroup);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Ocean.OceanVelUpwell"),
                            k_Trigger,
                            k_Queue,
                            buildOceanVel);
        }
    }

    void EmitEbmPreSolveGroups(loom::GraphBuilder& graph,
                               loom::SequenceBuilder& seq,
                               int32_t cells,
                               const ClimateScalarLevelKeys& s0,
                               const ClimateBlock2LevelKeys& b0)
    {
        const auto buildDiffHeatCap = [cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "EbmDiffHeatCapCS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("EwT0In", EwT0Key);
            pass.Bind("EwCellMaskFlagsIn", EwCellMaskFlagsKey);
            pass.Bind("SeaIceFracIn", SeaIceFracKey);
            pass.Bind("EwCellDOut", EwCellDKey, loom::AccessModifier::WriteOnly);
            pass.Bind("EwHeatCapOut", EwHeatCapKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };

        const auto buildUpwellPartial = [cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "EbmUpwellPartialCS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("EwCellMaskFlagsIn", EwCellMaskFlagsKey);
            pass.Bind("SeaIceFracIn", SeaIceFracKey);
            pass.Bind("EwUpwellingMSIn", EwUpwellingMSKey);
            pass.Bind("EwUpwellRhsOut", EwUpwellRhsKey, loom::AccessModifier::WriteOnly);
            pass.Bind("EwUpwellReturnWOut", EwUpwellReturnWKey, loom::AccessModifier::WriteOnly);
            pass.Bind("EwPartialF4Out", EwPartialF4Key, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };

        const auto buildUpwellFinish = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "EbmUpwellFinishCS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("EwPartialF4In", EwPartialF4Key);
            pass.Bind("EwUpwellSumsOut", EwUpwellSumsKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(k_ClimateReduceThreads, 1, 1);
        };

        const auto buildUpwellApply = [cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "EbmUpwellApplyCS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("EwUpwellSumsIn", EwUpwellSumsKey);
            pass.Bind("EwUpwellReturnWIn", EwUpwellReturnWKey);
            pass.Bind("EwUpwellRhsOut", EwUpwellRhsKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };

        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateEbmPrepGroup);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Thermal.EbmDiffHeatCap"),
                            k_Trigger,
                            k_Queue,
                            buildDiffHeatCap);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Thermal.EbmUpwellPartial"),
                            k_Trigger,
                            k_Queue,
                            buildUpwellPartial);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Thermal.EbmUpwellFinish"),
                            k_Trigger,
                            k_Queue,
                            buildUpwellFinish);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Thermal.EbmUpwellApply"),
                            k_Trigger,
                            k_Queue,
                            buildUpwellApply);
        }

        const auto buildAssembleScalar = [cells, s0](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "EbmAssembleScalarCS");
            BindEbmCommonInputs(pass);
            pass.Bind("EwF0In", EwF0Key);
            pass.Bind("EwUpwellRhsIn", EwUpwellRhsKey);
            pass.Bind("EwT0In", EwT0Key);
            pass.Bind("ScalarDiagOut", s0.Diag, loom::AccessModifier::WriteOnly);
            pass.Bind("Nbr03Out", s0.Nbr03, loom::AccessModifier::WriteOnly);
            pass.Bind("Nbr47Out", s0.Nbr47, loom::AccessModifier::WriteOnly);
            pass.Bind("ScalarOff03Out", s0.Off03, loom::AccessModifier::WriteOnly);
            pass.Bind("ScalarOff47Out", s0.Off47, loom::AccessModifier::WriteOnly);
            pass.Bind("ActiveMaskOut", s0.ActiveMask, loom::AccessModifier::WriteOnly);
            pass.Bind("ScalarOuterBOut", ClimateScalarOuterBKey, loom::AccessModifier::WriteOnly);
            pass.Bind("ScalarOuterXRW", ClimateScalarOuterXKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };

        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateEbmAssembleScalarGroup);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Thermal.EbmAssembleScalar"),
                            k_Trigger,
                            k_Queue,
                            buildAssembleScalar);
        }

        const auto buildAssembleBlock2 = [cells, b0](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "EbmAssembleBlock2CS");
            BindEbmCommonInputs(pass);
            pass.Bind("EwHeatCapIn", EwHeatCapKey);
            pass.Bind("EwF1In", EwF1Key);
            pass.Bind("EwF2In", EwF2Key);
            pass.Bind("EwT1In", EwT1Key);
            pass.Bind("EwT2In", EwT2Key);
            pass.Bind("BlockDiagOut", b0.Diag, loom::AccessModifier::WriteOnly);
            pass.Bind("Nbr03Out", b0.Nbr03, loom::AccessModifier::WriteOnly);
            pass.Bind("Nbr47Out", b0.Nbr47, loom::AccessModifier::WriteOnly);
            pass.Bind("BlockOff00_03Out", b0.Off00_03, loom::AccessModifier::WriteOnly);
            pass.Bind("BlockOff00_47Out", b0.Off00_47, loom::AccessModifier::WriteOnly);
            pass.Bind("BlockOuterBOut", ClimateBlock2OuterBKey, loom::AccessModifier::WriteOnly);
            pass.Bind("BlockOuterXRW", ClimateBlock2OuterXKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };

        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateEbmAssembleBlock2Group);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Thermal.EbmAssembleBlock2"),
                            k_Trigger,
                            k_Queue,
                            buildAssembleBlock2);
        }
    }

    void EmitEbmPostSolveGroups(loom::GraphBuilder& graph,
                                loom::SequenceBuilder& seq,
                                int32_t cells)
    {
        const auto buildStoreT0 = [cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "EbmStoreT0CS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("ScalarOuterXIn", ClimateScalarOuterXKey);
            pass.Bind("EwT0Out", EwT0Key, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };

        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateEbmStoreT0Group);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Thermal.EbmStoreT0"),
                            k_Trigger,
                            k_Queue,
                            buildStoreT0);
        }

        const auto buildStoreT1 = [cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "EbmStoreT1CS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("BlockOuterXIn", ClimateBlock2OuterXKey);
            pass.Bind("EwT1Out", EwT1Key, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };

        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateEbmStoreT1Group);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Thermal.EbmStoreT1"),
                            k_Trigger,
                            k_Queue,
                            buildStoreT1);
        }

        const auto buildStoreT2 = [cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "EbmStoreT2CS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("BlockOuterXIn", ClimateBlock2OuterXKey);
            pass.Bind("EwT2Out", EwT2Key, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };

        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateEbmStoreT2Group);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Thermal.EbmStoreT2"),
                            k_Trigger,
                            k_Queue,
                            buildStoreT2);
        }

        const auto buildMonthlyTemp = [cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "EbmMonthlyTempCS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("EwT0In", EwT0Key);
            pass.Bind("EwT1In", EwT1Key);
            pass.Bind("EwT2In", EwT2Key);
            pass.Bind("EwCellBasisNorthIn", EwCellBasisNorthKey);
            pass.Bind("TempMeanCOut", TempMeanCKey, loom::AccessModifier::WriteOnly);
            pass.Bind("TempAmpCOut", TempAmpCKey, loom::AccessModifier::WriteOnly);
            pass.Bind("EwTempSlMonthlyOut", EwTempSlMonthlyKey, loom::AccessModifier::WriteOnly);
            pass.Bind("MonthlyTempCOut", MonthlyTempCKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };

        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateMonthlyTempGroup);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Thermal.EbmMonthlyTemp"),
                            k_Trigger,
                            k_Queue,
                            buildMonthlyTemp);
        }

        const auto buildAlbedoPartial = [cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "AlbedoUpdatePartialCS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("EwCellMaskFlagsIn", EwCellMaskFlagsKey);
            pass.Bind("MonthlyTempCIn", MonthlyTempCKey);
            pass.Bind("EwAlbedoMonthlyRW", EwAlbedoMonthlyKey);
            pass.Bind("MonthlySeaIceOut", EwMonthlySeaIceKey, loom::AccessModifier::WriteOnly);
            pass.Bind("SeaIceFracOut", SeaIceFracKey, loom::AccessModifier::WriteOnly);
            pass.Bind("EwPartialF4Out", EwPartialF4Key, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };

        const auto buildAlbedoFinish = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "AlbedoUpdateFinishCS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("EwPartialF4In", EwPartialF4Key);
            pass.Bind("EwWindScalarsRW", EwWindScalarsKey);
            pass.DispatchThreads(k_ClimateReduceThreads, 1, 1);
        };

        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateAlbedoUpdateGroup);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Thermal.AlbedoUpdatePartial"),
                            k_Trigger,
                            k_Queue,
                            buildAlbedoPartial);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Thermal.AlbedoUpdateFinish"),
                            k_Trigger,
                            k_Queue,
                            buildAlbedoFinish);
        }
    }

    void EmitWindsPreSolveGroups(loom::GraphBuilder& graph,
                                 loom::SequenceBuilder& seq,
                                 int32_t cells,
                                 int32_t rings,
                                 int32_t bins,
                                 const ClimateScalarLevelKeys& s0)
    {
        const auto buildMgAssemble = [cells, s0](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "MatsunoGillAssembleScalarCS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("EwCellMaskFlagsIn", EwCellMaskFlagsKey);
            pass.Bind("EwCellDirSinLatIn", EwCellDirSinLatKey);
            pass.Bind("EwCellBasisEastIn", EwCellBasisEastKey);
            pass.Bind("EwCellBasisNorthIn", EwCellBasisNorthKey);
            pass.Bind("EwEdgeNbrIn", EwEdgeNbrKey);
            pass.Bind("EwEdgeLenMIn", EwEdgeLenMKey);
            pass.Bind("EwLapNbr03In", EwLapNbr03Key);
            pass.Bind("EwLapNbr47In", EwLapNbr47Key);
            pass.Bind("EwLapGeom03In", EwLapGeom03Key);
            pass.Bind("EwLapGeom47In", EwLapGeom47Key);
            pass.Bind("ScalarDiagOut", s0.Diag, loom::AccessModifier::WriteOnly);
            pass.Bind("Nbr03Out", s0.Nbr03, loom::AccessModifier::WriteOnly);
            pass.Bind("Nbr47Out", s0.Nbr47, loom::AccessModifier::WriteOnly);
            pass.Bind("ScalarOff03Out", s0.Off03, loom::AccessModifier::WriteOnly);
            pass.Bind("ScalarOff47Out", s0.Off47, loom::AccessModifier::WriteOnly);
            pass.Bind("ActiveMaskOut", s0.ActiveMask, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };

        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateMatsunoGillAssembleGroup);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Winds.MatsunoGillAssemble"),
                            k_Trigger,
                            k_Queue,
                            buildMgAssemble);
        }

        const auto buildGlobalPartial = [cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "WindsGlobalPartialCS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.BindFrameStart("EwTempSlMonthlyIn", EwTempSlMonthlyKey);
            pass.Bind("EwPartialF4Out", EwPartialF4Key, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };

        const auto buildGlobalFinish = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "WindsGlobalFinishCS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("EwPartialF4In", EwPartialF4Key);
            pass.Bind("EwWindScalarsRW", EwWindScalarsKey);
            pass.DispatchThreads(k_ClimateReduceThreads, 1, 1);
        };

        const auto buildRingMean = [rings](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "WindsRingMeanCS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("EwRingStartIn", EwRingStartKey);
            pass.Bind("EwRingCellsIn", EwRingCellsKey);
            pass.BindFrameStart("EwTempSlMonthlyIn", EwTempSlMonthlyKey);
            pass.Bind("EwRingMeanTOut", EwRingMeanTKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(rings, 1, 1);
        };

        const auto buildZonalMomentum = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "WindsZonalMomentumCS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("EwRingSinLatIn", EwRingSinLatKey);
            pass.Bind("EwRingStartIn", EwRingStartKey);
            pass.Bind("EwRingMeanTIn", EwRingMeanTKey);
            pass.Bind("EwRingZonalTauVOut", EwRingZonalTauVKey, loom::AccessModifier::WriteOnly);
            pass.Bind("EwWindScalarsRW", EwWindScalarsKey);
            pass.DispatchThreads(1, 1, 1);
        };

        const auto buildRawItcz = [bins](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "WindsRawItczCS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("EwLonBinStartIn", EwLonBinStartKey);
            pass.Bind("EwLonBinCellsIn", EwLonBinCellsKey);
            pass.BindFrameStart("EwTempSlMonthlyIn", EwTempSlMonthlyKey);
            pass.Bind("EwCellLonFracLatIn", EwCellLonFracLatKey);
            pass.Bind("EwRawItczOut", EwRawItczKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(bins * k_ItczThreadsPerBin, 1, 1);
        };

        const auto buildSmoothItcz = [bins](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "WindsSmoothItczCS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("EwRawItczIn", EwRawItczKey);
            pass.Bind("EwSmoothItczOut", EwSmoothItczKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(bins, 1, 1);
        };

        const auto buildMgRhs = [cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "MatsunoGillRhsCS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("EwCellLonFracLatIn", EwCellLonFracLatKey);
            pass.Bind("EwSmoothItczIn", EwSmoothItczKey);
            pass.Bind("EwWindScalarsIn", EwWindScalarsKey);
            pass.Bind("EwRingMeanTIn", EwRingMeanTKey);
            pass.Bind("EwCellRingIdxIn", EwCellRingIdxKey);
            pass.BindFrameStart("EwTempSlMonthlyIn", EwTempSlMonthlyKey);
            pass.Bind("EwItczMonthlyOut", EwItczMonthlyKey, loom::AccessModifier::WriteOnly);
            pass.Bind("ScalarOuterBOut", ClimateScalarOuterBKey, loom::AccessModifier::WriteOnly);
            pass.Bind("ScalarOuterXRW", ClimateScalarOuterXKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };

        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateWindsMonthPrepGroup);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Winds.GlobalPartial"),
                            k_Trigger,
                            k_Queue,
                            buildGlobalPartial);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Winds.GlobalFinish"),
                            k_Trigger,
                            k_Queue,
                            buildGlobalFinish);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Winds.RingMean"),
                            k_Trigger,
                            k_Queue,
                            buildRingMean);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Winds.ZonalMomentum"),
                            k_Trigger,
                            k_Queue,
                            buildZonalMomentum);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Winds.Pass.RawItcz"),
                            k_Trigger,
                            k_Queue,
                            buildRawItcz);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Winds.Pass.SmoothItcz"),
                            k_Trigger,
                            k_Queue,
                            buildSmoothItcz);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Winds.MatsunoGillRhs"),
                            k_Trigger,
                            k_Queue,
                            buildMgRhs);
        }
    }

    void EmitWindsPostSolveGroups(loom::GraphBuilder& graph,
                                  loom::SequenceBuilder& seq,
                                  int32_t cells,
                                  int32_t rings)
    {
        const auto buildMgRecoverWind = [cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "MatsunoGillRecoverWindCS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("ScalarOuterXIn", ClimateScalarOuterXKey);
            pass.Bind("EwEdgeNbrIn", EwEdgeNbrKey);
            pass.Bind("EwCellDirSinLatIn", EwCellDirSinLatKey);
            pass.Bind("EwCellBasisEastIn", EwCellBasisEastKey);
            pass.Bind("EwCellBasisNorthIn", EwCellBasisNorthKey);
            pass.Bind("EwCellMaskFlagsIn", EwCellMaskFlagsKey);
            pass.Bind("EwCellRingIdxIn", EwCellRingIdxKey);
            pass.Bind("EwRingZonalTauVIn", EwRingZonalTauVKey);
            pass.Bind("EwWindScalarsIn", EwWindScalarsKey);
            pass.Bind("EwRawStressOut", EwRawStressKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };

        const auto buildRingRawTauMean = [rings](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "WindsRingRawTauMeanCS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("EwRingStartIn", EwRingStartKey);
            pass.Bind("EwRingCellsIn", EwRingCellsKey);
            pass.Bind("EwRawStressIn", EwRawStressKey);
            pass.Bind("EwRingRawTauMeanOut", EwRingRawTauMeanKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(rings, 1, 1);
        };

        const auto buildGlobalTorquePartial = [cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "WindsGlobalTorquePartialCS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("EwCellBasisEastIn", EwCellBasisEastKey);
            pass.Bind("EwRawStressIn", EwRawStressKey);
            pass.Bind("EwPartialF4Out", EwPartialF4Key, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };

        const auto buildGlobalTorqueFinish = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "WindsGlobalTorqueFinishCS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("EwPartialF4In", EwPartialF4Key);
            pass.Bind("EwWindScalarsRW", EwWindScalarsKey);
            pass.DispatchThreads(k_ClimateReduceThreads, 1, 1);
        };

        const auto buildFinalizeMonth = [cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "WindsFinalizeMonthCS");
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("EwCellMaskFlagsIn", EwCellMaskFlagsKey);
            pass.Bind("EwCellRingIdxIn", EwCellRingIdxKey);
            pass.Bind("EwCellBasisEastIn", EwCellBasisEastKey);
            pass.Bind("EwRawStressIn", EwRawStressKey);
            pass.Bind("EwRingZonalTauVIn", EwRingZonalTauVKey);
            pass.Bind("EwRingRawTauMeanIn", EwRingRawTauMeanKey);
            pass.Bind("EwWindScalarsIn", EwWindScalarsKey);
            pass.Bind("MonthlyWindEastOut", MonthlyWindEastKey, loom::AccessModifier::WriteOnly);
            pass.Bind("MonthlyWindNorthOut", MonthlyWindNorthKey, loom::AccessModifier::WriteOnly);
            pass.Bind("EwAnnualWindRW", EwAnnualWindKey);
            pass.Bind("EwAnnualSurfaceTauRW", EwAnnualSurfaceTauKey);
            pass.DispatchThreads(cells, 1, 1);
        };

        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateWindsMonthPostGroup);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Winds.MatsunoGillRecoverWind"),
                            k_Trigger,
                            k_Queue,
                            buildMgRecoverWind);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Winds.Pass.RingRawTauMean"),
                            k_Trigger,
                            k_Queue,
                            buildRingRawTauMean);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Winds.GlobalTorquePartial"),
                            k_Trigger,
                            k_Queue,
                            buildGlobalTorquePartial);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Winds.GlobalTorqueFinish"),
                            k_Trigger,
                            k_Queue,
                            buildGlobalTorqueFinish);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Winds.FinalizeMonth"),
                            k_Trigger,
                            k_Queue,
                            buildFinalizeMonth);
        }
    }
}
}
