#include "ClimateGpuEnergyWinds.hpp"
#include "AnalyticRadiation.hpp"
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
#include "ShaderLibrary.host.hpp"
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
    namespace sc = planet_climate_shaders::ClimateSphere;

    constexpr double k_EarthOmega = 7.292115e-5;
    constexpr double k_EarthPressurePa = 101325.0;
    constexpr double k_EarthRadiusKm = 6371.0;
    constexpr double k_RadToDeg = 180.0 / std::numbers::pi;
    constexpr double k_HblM = 3000.0;
    constexpr double k_DeepLayerFactor = 3.0;
    constexpr double k_StefanBoltzmann = 5.670374419e-8;
    constexpr double k_Lv = 2.5e6;
    constexpr double k_Rv = 461.5;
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
    constexpr loom::ResourceKey<loom::Buffer> EwBeffKey{ "Climate.Thermal.Beff" };
    constexpr loom::ResourceKey<loom::Buffer> EwPrevT0Key{ "Climate.Thermal.PrevT0" };
    constexpr loom::ResourceKey<loom::Buffer> EwEkmanKey{ "Climate.Ocean.Ekman" };
    constexpr loom::ResourceKey<loom::Buffer> EwOceanFluxKey{ "Climate.Ocean.MassFlux" };
    constexpr loom::ResourceKey<loom::Buffer> EwOceanDeepTNextKey{ "Climate.Ocean.DeepTempNext" };
    constexpr loom::ResourceKey<loom::Buffer> EwUpwellingMSKey{ "Climate.Ocean.UpwellingMS" };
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

    void ImportBuffer(loom::GraphBuilder& graph, loom::ResourceKey<loom::Buffer> key, int64_t bytes);
    void DeclarePersistent(loom::GraphBuilder& graph, loom::ResourceKey<loom::Buffer> key, int64_t bytes);
    void AddEwDispatch(loom::GraphBuilder& graph,
                       loom::SequenceBuilder& seq,
                       std::string_view pass_name,
                       std::string_view entry,
                       std::span<const std::string_view> bindings,
                       int32_t threads);
    void EmitInitAndInsolationGroups(loom::GraphBuilder& graph,
                                     loom::SequenceBuilder& seq,
                                     int32_t cells,
                                     int32_t rings);
    void EmitOceanSlabGroups(loom::GraphBuilder& graph,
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

static_assert(sizeof(ClimateEnergyWindsUniforms) == 272u);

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
                                        ClimateEnergyWindsStaticInputs& out_inputs)
{
    const int32_t cellCount = mesh.CellCount;
    const int32_t ringCount = mesh.RingCount;
    const size_t n = static_cast<size_t>(cellCount);
    const bool hasLakes = !mask.FloodedLake.empty();

    // one output at a time: a single loop over all of them has more streams than the prefetcher follows
    InterleaveFour({ mesh.DirX, mesh.DirY, mesh.DirZ, mesh.SinLat }, out_inputs.CellDirSinLat);
    InterleaveFour({ mesh.EastX, mesh.EastY, mesh.EastZ, mesh.CosLat }, out_inputs.CellBasisEast);
    InterleaveFour({ mesh.NorthX, mesh.NorthY, mesh.NorthZ, mask.ElevKm }, out_inputs.CellBasisNorth);
    InterleaveFour({ mesh.EdgeNbr[0], mesh.EdgeNbr[1], mesh.EdgeNbr[2], mesh.EdgeNbr[3] }, out_inputs.EdgeNbr);
    InterleaveFour({ mesh.EdgeLenM[0], mesh.EdgeLenM[1], mesh.EdgeLenM[2], mesh.EdgeLenM[3] }, out_inputs.EdgeLenM);
    InterleaveFour({ mesh.EdgeDistM[0], mesh.EdgeDistM[1], mesh.EdgeDistM[2], mesh.EdgeDistM[3] }, out_inputs.EdgeDistM);
    InterleaveFour({ mesh.EdgeGeom[0], mesh.EdgeGeom[1], mesh.EdgeGeom[2], mesh.EdgeGeom[3] }, out_inputs.EdgeGeom);
    InterleaveFour({ mesh.EdgeNormX[0], mesh.EdgeNormX[1], mesh.EdgeNormX[2], mesh.EdgeNormX[3] }, out_inputs.EdgeNormX);
    InterleaveFour({ mesh.EdgeNormY[0], mesh.EdgeNormY[1], mesh.EdgeNormY[2], mesh.EdgeNormY[3] }, out_inputs.EdgeNormY);
    InterleaveFour({ mesh.EdgeNormZ[0], mesh.EdgeNormZ[1], mesh.EdgeNormZ[2], mesh.EdgeNormZ[3] }, out_inputs.EdgeNormZ);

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

        const uint32_t ring = static_cast<uint32_t>(mesh.RingIndex[si]);
        out_inputs.CellRingIdx[si] = ring;
        ++ringCounts[ring];
        out_inputs.CellMaskFlags[si] = oceanBit | lakeBit;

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
}

void PackClimateSurfaceProps(const ClimateMask& mask,
                             const GenotypeParams& params,
                             std::vector<float>& out_surface_props_f2)
{
    const size_t n = mask.ConnectedOcean.size();
    const ClimateConstants pc = MakeClimateConstants(params);
    const RadiationParams rad = MakeRadiationParams(pc, params);
    std::vector<float> landAlb(n);
    std::vector<float> canopyMask(n);

    ResolveCellSurfaceProps(mask, rad, params.UseCustomLandAlbedo, landAlb, canopyMask);
    out_surface_props_f2.resize(n * 2u);

    // Pure SoA-to-AoS interleave for float2 GPU upload (zero ALU ops).
    for (size_t i = 0u; i < n; ++i)
    {
        out_surface_props_f2[i * 2u + 0u] = landAlb[i];
        out_surface_props_f2[i * 2u + 1u] = canopyMask[i];
    }
}

ClimateEnergyWindsUniforms MakeClimateEnergyWindsUniforms(const SphereMeshFV& mesh,
                                                          const GenotypeParams& params)
{
    const ClimateConstants pc = MakeClimateConstants(params);
    const RadiationParams rad = MakeRadiationParams(pc, params);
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
    const double hS = std::max(params.OceanMixedLayerM, 10.0);

    uint32_t flags = k_EwFlagHasOcean | k_EwFlagHasWinds;

    if (pc.Spin == SpinMode::LockedToStar)
    {
        flags |= k_EwFlagTidalLock;
    }

    if (params.IceStartCold)
    {
        flags |= k_EwFlagIceStartCold;
    }

    if (params.Fidelity == FidelityTier::Fast)
    {
        flags |= k_EwFlagBroadcastAnnual;
    }

    return ClimateEnergyWindsUniforms
    {
        .CellCount = static_cast<uint32_t>(mesh.CellCount),
        .RingCount = static_cast<uint32_t>(mesh.RingCount),
        .PartialCount = static_cast<uint32_t>((mesh.CellCount + k_ClimateReduceThreads - 1) / k_ClimateReduceThreads),
        .MonthIndex = 0u,
        .Flags = flags,
        .BandCount = static_cast<uint32_t>(bandCount),
        .SeaIceFreezeC = static_cast<float>(params.SeaIceFreezeC),
        .OceanInitMode = 1.0f,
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
        .OceanMixedLayerM = static_cast<float>(hS),
        .LandHeatCapJPerM2K = static_cast<float>(params.LandHeatCapJPerM2K),
        .ShallowLakeM = static_cast<float>(params.ShallowLakeM),
        .DiffusivityScale = static_cast<float>(diffScale),
        .DiffusivityCap = static_cast<float>(diffCap),
        .OceanDeepLayerM = static_cast<float>(k_DeepLayerFactor * hS),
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
        .ClearSkyOceanAlbedo = static_cast<float>(rad.ClearSkyAlbedos.Ocean),
        .ClearSkyLandAlbedo = static_cast<float>(rad.ClearSkyAlbedos.Land),
        .ClearSkyBlueIceAlbedo = static_cast<float>(rad.ClearSkyAlbedos.BlueIce),
        .ClearSkySnowAlbedo = static_cast<float>(rad.ClearSkyAlbedos.Snow),
        .RadLnTauCo2Base = static_cast<float>(std::log(std::max(rad.TauCo2Scale * rad.Co2MassMixingRatio, 1.0e-30))),
        .RadLnTauH2oRh = static_cast<float>(std::log(std::max(rad.TauH2oScale * rad.RelHumidity, 1.0e-30))),
        .RadInvCntDenom = static_cast<float>(1.0 / std::max(rad.TauCntScale * rad.RelHumidity * rad.RelHumidity, 1.0e-12)),
        .RadGreyFloorEpsSigma = static_cast<float>(rad.GreyFloorEmissivity * k_StefanBoltzmann),
        .RadExtraLwWM2 = static_cast<float>(rad.ExtraLwForcingWM2),
        .RadAerosolSwTrans = static_cast<float>(rad.AerosolSwTransmittance),
        .RadMarineSulfateDelta = static_cast<float>(rad.MarineSulfateAlbedoDelta),
        .RadCloudLwMaxWM2 = static_cast<float>(rad.CloudLwMaxWM2),
        .RadSlowDeck = static_cast<float>(rad.SlowRotatorCloudDeck),
        .RadInvMaxTidalQ = static_cast<float>(rad.InvMaxTidalQ),
        .RadInvMidPressurePa = static_cast<float>(1.0 / std::max(0.80 * rad.SurfacePressurePa, 100.0)),
        .RadDryGammaLr = static_cast<float>(rad.BulkGammaLr),
        .RadLvOverRd = static_cast<float>(k_Lv / rad.GasConstantRd),
        .RadLv2OverCpRv = static_cast<float>((k_Lv * k_Lv) / (rad.SpecificHeatCp * k_Rv)),
        .RadInvAreaM2 = static_cast<float>(1.0 / std::max(mesh.CellAreaM2, 1.0)),
        .HadleyWindScale = static_cast<float>(std::clamp(params.HadleyWindScale, 0.1, 3.0)),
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

    // Static inputs (uploaded once per planet).
    ImportBuffer(graph, EwUniformsKey, static_cast<int64_t>(sizeof(ClimateEnergyWindsUniforms)));
    ImportBuffer(graph, EwCellDirSinLatKey, f4);
    ImportBuffer(graph, EwCellBasisEastKey, f4);
    ImportBuffer(graph, EwCellBasisNorthKey, f4);
    ImportBuffer(graph, EwCellRingIdxKey, f1);
    ImportBuffer(graph, EwCellMaskFlagsKey, f1);
    ImportBuffer(graph, EwSurfacePropsKey, f2);
    ImportBuffer(graph, EwEdgeNbrKey, f4);
    ImportBuffer(graph, EwEdgeLenMKey, f4);
    ImportBuffer(graph, EwEdgeDistMKey, f4);
    ImportBuffer(graph, EwEdgeGeomKey, f4);
    ImportBuffer(graph, EwEdgeNormXKey, f4);
    ImportBuffer(graph, EwEdgeNormYKey, f4);
    ImportBuffer(graph, EwEdgeNormZKey, f4);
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

    // GPU-only readback targets (imported so ClimateGpuContext can copy them to staging at end of M2).
    ImportBuffer(graph, EwT0Key, f1);
    ImportBuffer(graph, EwWindStressKey, f2);
    ImportBuffer(graph, EwAnnualWindKey, f2);
    ImportBuffer(graph, EwAnnualSurfaceTauKey, f2);
    ImportBuffer(graph, EwWindScalarsKey, static_cast<int64_t>(k_EwWindScalarsCount) * 4);
    ImportBuffer(graph, EwItczMonthlyKey, monthF1);
    ImportBuffer(graph, SeaIceFracKey, f1);
    ImportBuffer(graph, UpwellingMDayKey, f1);
    ImportBuffer(graph, EwOceanDeepTKey, f1);
    ImportBuffer(graph, EwOceanHeatFluxKey, f1);
    ImportBuffer(graph, EwOceanStatsKey, 32);
    ImportBuffer(graph, EwCloudFracKey, f1);
    ImportBuffer(graph, EwOlrMeanKey, f1);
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
    DeclarePersistent(graph, EwBeffKey, f1);
    DeclarePersistent(graph, EwPrevT0Key, f1);
    DeclarePersistent(graph, EwEkmanKey, f2);
    DeclarePersistent(graph, EwOceanFluxKey, f2);
    DeclarePersistent(graph, EwOceanDeepTNextKey, f1);
    DeclarePersistent(graph, EwUpwellingMSKey, f1);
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
}

void EmitClimateEnergyWindsPreSolveGroups(loom::GraphBuilder& graph,
                                          loom::SequenceBuilder& seq,
                                          const ClimateEnergyWindsConfig& config,
                                          const ClimateGpuGraphLayout& layout)
{
    const int32_t cells = config.CellCount;
    const ClimateScalarLevelKeys& s0 = layout.ScalarLevels[0];
    const ClimateBlock2LevelKeys& b0 = layout.Block2Levels[0];

    seq.SetBindPrefix("Climate.");
    EmitInitAndInsolationGroups(graph, seq, cells, config.RingCount);
    EmitOceanSlabGroups(graph, seq, cells);
    EmitEbmPreSolveGroups(graph, seq, cells, s0, b0);
    EmitWindsPreSolveGroups(graph, seq, cells, config.RingCount, config.LonBinCount, s0);
}

void EmitClimateEnergyWindsPostSolveGroups(loom::GraphBuilder& graph,
                                           loom::SequenceBuilder& seq,
                                           const ClimateEnergyWindsConfig& config)
{
    const int32_t cells = config.CellCount;
    const int32_t rings = config.RingCount;

    seq.SetBindPrefix("Climate.");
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

    void AddEwDispatch(loom::GraphBuilder& graph,
                       loom::SequenceBuilder& seq,
                       std::string_view pass_name,
                       std::string_view entry,
                       std::span<const std::string_view> bindings,
                       int32_t threads)
    {
        const auto build = [entry, bindings, threads](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", entry);
            pass.BindByName(bindings);
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.DispatchThreads(threads, 1, 1);
        };
        seq.AddDispatch(loom::PassKey::FromName(graph, pass_name), k_Trigger, k_Queue, build);
    }

    void EmitInitAndInsolationGroups(loom::GraphBuilder& graph,
                                     loom::SequenceBuilder& seq,
                                     int32_t cells,
                                     int32_t rings)
    {
        const auto buildInitState = [cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "EwInitStateCS");
            pass.BindByName(sc::EwInitStateCS::Bindings);
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("Thermal.AlbedoMonthlyRW", EwAlbedoMonthlyKey, loom::AccessModifier::WriteOnly);
            pass.Bind("Thermal.CloudFracMeanRW", EwCloudFracKey, loom::AccessModifier::WriteOnly);
            pass.Bind("Ocean.DeepTempCRW", EwOceanDeepTKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };

        const auto buildInitApply = [cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "WindsInitApplyCS");
            pass.BindByName(sc::WindsInitApplyCS::Bindings);
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("Winds.AnnualWindRW", EwAnnualWindKey, loom::AccessModifier::WriteOnly);
            pass.Bind("Winds.AnnualSurfaceTauRW", EwAnnualSurfaceTauKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };

        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateEwInitGroup);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.EnergyWinds.InitState"),
                            k_Trigger,
                            k_Queue,
                            buildInitState);
            AddEwDispatch(graph, seq, "Climate.Winds.InitRingTemp", "WindsInitRingTempCS",
                          sc::WindsInitRingTempCS::Bindings, rings);
            AddEwDispatch(graph, seq, "Climate.Winds.InitZonalMomentum", "WindsZonalMomentumCS",
                          sc::WindsZonalMomentumCS::Bindings, 1);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Winds.InitApply"),
                            k_Trigger,
                            k_Queue,
                            buildInitApply);
            AddEwDispatch(graph, seq, "Climate.Winds.AnnualRingMean", "WindsAnnualRingMeanCS",
                          sc::WindsAnnualRingMeanCS::Bindings, rings);
        }

        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateAnnualRingMeanGroup);
            AddEwDispatch(graph, seq, "Climate.Winds.AnnualRingMeanRefresh", "WindsAnnualRingMeanCS",
                          sc::WindsAnnualRingMeanCS::Bindings, rings);
        }

        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateInsolationGroup);
            AddEwDispatch(graph, seq, "Climate.Thermal.InsolationProject", "InsolationProjectCS",
                          sc::InsolationProjectCS::Bindings, cells);
        }
    }

    void EmitOceanSlabGroups(loom::GraphBuilder& graph,
                             loom::SequenceBuilder& seq,
                             int32_t cells)
    {
        const auto buildSverdrupBlend = [cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "OceanSverdrupBlendCS");
            pass.BindByName(sc::OceanSverdrupBlendCS::Bindings);
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("Ocean.MassFluxRW", EwOceanFluxKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };

        const auto buildStatsAndAbyss = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "OceanStatsAndAbyssCS");
            pass.BindByName(sc::OceanStatsAndAbyssCS::Bindings);
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("Ocean.StatsRW", EwOceanStatsKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(k_ClimateReduceThreads, 1, 1);
        };

        const auto buildSlabFluxDiv = [cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "OceanSlabFluxDivCS");
            pass.BindByName(sc::OceanSlabFluxDivCS::Bindings);
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("Ocean.HeatFluxWM2RW", EwOceanHeatFluxKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };

        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateOceanSlabGroup);
            AddEwDispatch(graph, seq, "Climate.Ocean.WindStressEkman", "OceanWindStressEkmanCS",
                          sc::OceanWindStressEkmanCS::Bindings, cells);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Ocean.SverdrupBlend"),
                            k_Trigger,
                            k_Queue,
                            buildSverdrupBlend);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Ocean.StatsAndAbyss"),
                            k_Trigger,
                            k_Queue,
                            buildStatsAndAbyss);
            AddEwDispatch(graph, seq, "Climate.Ocean.DeepInit", "OceanDeepInitCS",
                          sc::OceanDeepInitCS::Bindings, cells);
            AddEwDispatch(graph, seq, "Climate.Ocean.AddGmFlux", "OceanAddGmFluxCS",
                          sc::OceanAddGmFluxCS::Bindings, cells);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Ocean.SlabFluxDiv"),
                            k_Trigger,
                            k_Queue,
                            buildSlabFluxDiv);
            AddEwDispatch(graph, seq, "Climate.Ocean.MeanAndCopyDeep", "OceanMeanAndCopyDeepCS",
                          sc::OceanMeanAndCopyDeepCS::Bindings, k_ClimateReduceThreads);
            AddEwDispatch(graph, seq, "Climate.Ocean.ApplyMeanAndCopyDeep", "OceanApplyMeanAndCopyDeepCS",
                          sc::OceanApplyMeanAndCopyDeepCS::Bindings, cells);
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
            pass.BindByName(sc::EbmDiffHeatCapCS::Bindings);
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("Thermal.OlrMeanRW", EwOlrMeanKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };

        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateEbmPrepGroup);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Thermal.EbmDiffHeatCap"),
                            k_Trigger,
                            k_Queue,
                            buildDiffHeatCap);
        }

        const auto buildAssembleScalar = [cells, s0](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "EbmAssembleScalarCS");
            pass.BindByName(sc::EbmAssembleScalarCS::Bindings);
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("ScalarLevel.DiagOut", s0.Diag, loom::AccessModifier::WriteOnly);
            pass.Bind("ScalarLevel.Off03Out", s0.Off03, loom::AccessModifier::WriteOnly);
            pass.Bind("ScalarLevel.Off47Out", s0.Off47, loom::AccessModifier::WriteOnly);
            pass.Bind("ScalarLevel.ActiveMaskOut", s0.ActiveMask, loom::AccessModifier::WriteOnly);
            pass.Bind("ScalarBicg.OuterBOut", ClimateScalarOuterBKey, loom::AccessModifier::WriteOnly);
            pass.Bind("ScalarBicg.OuterXRW", ClimateScalarOuterXKey, loom::AccessModifier::WriteOnly);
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
            pass.BindByName(sc::EbmAssembleBlock2CS::Bindings);
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("BlockLevel.DiagOut", b0.Diag, loom::AccessModifier::WriteOnly);
            pass.Bind("BlockLevel.Off00_03Out", b0.Off00_03, loom::AccessModifier::WriteOnly);
            pass.Bind("BlockLevel.Off00_47Out", b0.Off00_47, loom::AccessModifier::WriteOnly);
            pass.Bind("BlockBicg.OuterBOut", ClimateBlock2OuterBKey, loom::AccessModifier::WriteOnly);
            pass.Bind("BlockBicg.OuterXRW", ClimateBlock2OuterXKey, loom::AccessModifier::WriteOnly);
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
            pass.BindByName(sc::EbmStoreT0CS::Bindings);
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("ScalarBicg.OuterXIn", ClimateScalarOuterXKey);
            pass.Bind("Thermal.OlrMeanRW", EwOlrMeanKey, loom::AccessModifier::WriteOnly);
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
            pass.BindByName(sc::EbmStoreT1CS::Bindings);
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("BlockBicg.OuterXIn", ClimateBlock2OuterXKey);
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
            pass.BindByName(sc::EbmStoreT2CS::Bindings);
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("BlockBicg.OuterXIn", ClimateBlock2OuterXKey);
            pass.DispatchThreads(cells, 1, 1);
        };

        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateEbmStoreT2Group);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Thermal.EbmStoreT2"),
                            k_Trigger,
                            k_Queue,
                            buildStoreT2);
        }

        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateMonthlyTempGroup);
            AddEwDispatch(graph, seq, "Climate.Thermal.EbmMonthlyTemp", "EbmMonthlyTempCS",
                          sc::EbmMonthlyTempCS::Bindings, cells);
        }

        const auto buildAlbedoPartial = [cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "AlbedoUpdatePartialCS");
            pass.BindByName(sc::AlbedoUpdatePartialCS::Bindings);
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("Thermal.CloudFracMeanRW", EwCloudFracKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };

        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateAlbedoUpdateGroup);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Thermal.AlbedoUpdatePartial"),
                            k_Trigger,
                            k_Queue,
                            buildAlbedoPartial);
            AddEwDispatch(graph, seq, "Climate.Thermal.AlbedoUpdateFinish", "AlbedoUpdateFinishCS",
                          sc::AlbedoUpdateFinishCS::Bindings, k_ClimateReduceThreads);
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
            pass.BindByName(sc::MatsunoGillAssembleScalarCS::Bindings);
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("ScalarLevel.DiagOut", s0.Diag, loom::AccessModifier::WriteOnly);
            pass.Bind("ScalarLevel.Off03Out", s0.Off03, loom::AccessModifier::WriteOnly);
            pass.Bind("ScalarLevel.Off47Out", s0.Off47, loom::AccessModifier::WriteOnly);
            pass.Bind("ScalarLevel.ActiveMaskOut", s0.ActiveMask, loom::AccessModifier::WriteOnly);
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
            pass.BindByName(sc::WindsGlobalPartialCS::Bindings);
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.BindFrameStart("Thermal.TempSlMonthlyIn", EwTempSlMonthlyKey);
            pass.DispatchThreads(cells, 1, 1);
        };

        const auto buildRingMean = [rings](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "WindsRingMeanCS");
            pass.BindByName(sc::WindsRingMeanCS::Bindings);
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.BindFrameStart("Thermal.TempSlMonthlyIn", EwTempSlMonthlyKey);
            pass.DispatchThreads(rings, 1, 1);
        };

        const auto buildRawItcz = [bins](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "WindsRawItczCS");
            pass.BindByName(sc::WindsRawItczCS::Bindings);
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.BindFrameStart("Thermal.TempSlMonthlyIn", EwTempSlMonthlyKey);
            pass.DispatchThreads(bins * k_ItczThreadsPerBin, 1, 1);
        };

        const auto buildMgRhs = [cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "MatsunoGillRhsCS");
            pass.BindByName(sc::MatsunoGillRhsCS::Bindings);
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.BindFrameStart("Thermal.TempSlMonthlyIn", EwTempSlMonthlyKey);
            pass.Bind("ScalarBicg.OuterBOut", ClimateScalarOuterBKey, loom::AccessModifier::WriteOnly);
            pass.Bind("ScalarBicg.OuterXRW", ClimateScalarOuterXKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        };

        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateWindsMonthPrepGroup);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Winds.GlobalPartial"),
                            k_Trigger,
                            k_Queue,
                            buildGlobalPartial);
            AddEwDispatch(graph, seq, "Climate.Winds.GlobalFinish", "WindsGlobalFinishCS",
                          sc::WindsGlobalFinishCS::Bindings, k_ClimateReduceThreads);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Winds.RingMean"),
                            k_Trigger,
                            k_Queue,
                            buildRingMean);
            AddEwDispatch(graph, seq, "Climate.Winds.ZonalMomentum", "WindsZonalMomentumCS",
                          sc::WindsZonalMomentumCS::Bindings, 1);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Winds.Pass.RawItcz"),
                            k_Trigger,
                            k_Queue,
                            buildRawItcz);
            AddEwDispatch(graph, seq, "Climate.Winds.Pass.SmoothItcz", "WindsSmoothItczCS",
                          sc::WindsSmoothItczCS::Bindings, bins);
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
        const auto buildMgRecover = [cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "MatsunoGillRecoverWindCS");
            pass.BindByName(sc::MatsunoGillRecoverWindCS::Bindings);
            pass.Bind("EwUniforms", EwUniformsKey);
            pass.Bind("ScalarBicg.OuterXIn", ClimateScalarOuterXKey);
            pass.DispatchThreads(cells, 1, 1);
        };

        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateWindsMonthPostGroup);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Winds.MatsunoGillRecoverWind"),
                            k_Trigger,
                            k_Queue,
                            buildMgRecover);
            AddEwDispatch(graph, seq, "Climate.Winds.Pass.RingRawTauMean", "WindsRingRawTauMeanCS",
                          sc::WindsRingRawTauMeanCS::Bindings, rings);
            AddEwDispatch(graph, seq, "Climate.Winds.GlobalTorquePartial", "WindsGlobalTorquePartialCS",
                          sc::WindsGlobalTorquePartialCS::Bindings, cells);
            AddEwDispatch(graph, seq, "Climate.Winds.GlobalTorqueFinish", "WindsGlobalTorqueFinishCS",
                          sc::WindsGlobalTorqueFinishCS::Bindings, k_ClimateReduceThreads);
            AddEwDispatch(graph, seq, "Climate.Winds.FinalizeMonth", "WindsFinalizeMonthCS",
                          sc::WindsFinalizeMonthCS::Bindings, cells);
        }
    }
}
}
