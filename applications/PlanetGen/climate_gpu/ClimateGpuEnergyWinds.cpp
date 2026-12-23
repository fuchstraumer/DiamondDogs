#include "ClimateGpuEnergyWinds.hpp"
#include "ClimateGpuTypes.hpp"
#include "ClimateTypes.hpp"
#include "Declarations.hpp"
#include "GraphBuilder.hpp"
#include "Insolation.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "SequenceBuilder.hpp"
#include "SphereMeshFV.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <string_view>
#include <vector>

namespace planet::climate::gpu
{
namespace
{
    constexpr int32_t k_MonthCount = 12;
    constexpr int32_t k_LonBins = 72;
    constexpr double k_EarthOmega = 7.292115e-5;
    constexpr double k_EarthPressurePa = 101325.0;
    constexpr double k_EarthRadiusKm = 6371.0;
    constexpr loom::RunPolicy k_Trigger = loom::RunPolicy::OnTrigger;
    constexpr loom::QueueAffinity k_Queue = loom::QueueAffinity::Graphics;

    constexpr loom::ResourceKey<loom::Buffer> EwUniformsKey{ "Climate.EnergyWinds.Uniforms" };
    constexpr loom::ResourceKey<loom::Buffer> EwCellDirSinLatKey{ "Climate.EnergyWinds.CellDirSinLat" };
    constexpr loom::ResourceKey<loom::Buffer> EwCellBasisEastKey{ "Climate.EnergyWinds.CellBasisEast" };
    constexpr loom::ResourceKey<loom::Buffer> EwCellBasisNorthKey{ "Climate.EnergyWinds.CellBasisNorth" };
    constexpr loom::ResourceKey<loom::Buffer> EwCellRingIdxKey{ "Climate.EnergyWinds.CellRingIdx" };
    constexpr loom::ResourceKey<loom::Buffer> EwCellMaskFlagsKey{ "Climate.EnergyWinds.CellMaskFlags" };
    constexpr loom::ResourceKey<loom::Buffer> EwIslandIdKey{ "Climate.EnergyWinds.IslandId" };
    constexpr loom::ResourceKey<loom::Buffer> EwEdgeNbrKey{ "Climate.EnergyWinds.EdgeNbr" };
    constexpr loom::ResourceKey<loom::Buffer> EwEdgeLenMKey{ "Climate.EnergyWinds.EdgeLenM" };
    constexpr loom::ResourceKey<loom::Buffer> EwLapNbr03Key{ "Climate.EnergyWinds.LapNbr03" };
    constexpr loom::ResourceKey<loom::Buffer> EwLapNbr47Key{ "Climate.EnergyWinds.LapNbr47" };
    constexpr loom::ResourceKey<loom::Buffer> EwLapGeom03Key{ "Climate.EnergyWinds.LapGeom03" };
    constexpr loom::ResourceKey<loom::Buffer> EwLapGeom47Key{ "Climate.EnergyWinds.LapGeom47" };

    constexpr loom::ResourceKey<loom::Buffer> EwRingW0Key{ "Climate.Thermal.RingW0" };
    constexpr loom::ResourceKey<loom::Buffer> EwRingW1ReKey{ "Climate.Thermal.RingW1Re" };
    constexpr loom::ResourceKey<loom::Buffer> EwRingW1ImKey{ "Climate.Thermal.RingW1Im" };
    constexpr loom::ResourceKey<loom::Buffer> EwRingW2ReKey{ "Climate.Thermal.RingW2Re" };
    constexpr loom::ResourceKey<loom::Buffer> EwRingW2ImKey{ "Climate.Thermal.RingW2Im" };
    constexpr loom::ResourceKey<loom::Buffer> EwTidalQKey{ "Climate.Thermal.TidalQ" };
    constexpr loom::ResourceKey<loom::Buffer> EwRingStartKey{ "Climate.Winds.RingStart" };
    constexpr loom::ResourceKey<loom::Buffer> EwRingCellsKey{ "Climate.Winds.RingCells" };
    constexpr loom::ResourceKey<loom::Buffer> EwLonBinStartKey{ "Climate.Winds.LonBinStart" };
    constexpr loom::ResourceKey<loom::Buffer> EwLonBinCellsKey{ "Climate.Winds.LonBinCells" };
    constexpr loom::ResourceKey<loom::Buffer> EwCellLonFracLatKey{ "Climate.Winds.CellLonFracLat" };

    constexpr loom::ResourceKey<loom::Buffer> EwAlbedoMonthlyKey{ "Climate.Thermal.AlbedoMonthly" };
    constexpr loom::ResourceKey<loom::Buffer> EwF0Key{ "Climate.Thermal.F0" };
    constexpr loom::ResourceKey<loom::Buffer> EwF1Key{ "Climate.Thermal.F1" };
    constexpr loom::ResourceKey<loom::Buffer> EwF2Key{ "Climate.Thermal.F2" };
    constexpr loom::ResourceKey<loom::Buffer> EwT0Key{ "Climate.Thermal.T0" };
    constexpr loom::ResourceKey<loom::Buffer> EwT1Key{ "Climate.Thermal.T1" };
    constexpr loom::ResourceKey<loom::Buffer> EwT2Key{ "Climate.Thermal.T2" };
    constexpr loom::ResourceKey<loom::Buffer> EwCellDKey{ "Climate.Thermal.CellD" };
    constexpr loom::ResourceKey<loom::Buffer> EwHeatCapKey{ "Climate.Thermal.HeatCap" };
    constexpr loom::ResourceKey<loom::Buffer> EwWindStressKey{ "Climate.Ocean.WindStress" };
    constexpr loom::ResourceKey<loom::Buffer> EwEkmanKey{ "Climate.Ocean.Ekman" };
    constexpr loom::ResourceKey<loom::Buffer> EwGyreVelKey{ "Climate.Ocean.GyreVel" };
    constexpr loom::ResourceKey<loom::Buffer> EwUpwellingMSKey{ "Climate.Ocean.UpwellingMS" };
    constexpr loom::ResourceKey<loom::Buffer> EwUpwellRhsKey{ "Climate.Ocean.UpwellRhs" };
    constexpr loom::ResourceKey<loom::Buffer> EwUpwellReturnWKey{ "Climate.Ocean.UpwellReturnW" };
    constexpr loom::ResourceKey<loom::Buffer> EwUpwellSumsKey{ "Climate.Ocean.UpwellSums" };
    constexpr loom::ResourceKey<loom::Buffer> EwPartialF2Key{ "Climate.EnergyWinds.PartialF2" };
    constexpr loom::ResourceKey<loom::Buffer> EwTempSlMonthlyKey{ "Climate.Thermal.TempSlMonthly" };
    constexpr loom::ResourceKey<loom::Buffer> EwAnnualWindKey{ "Climate.Winds.AnnualWind" };
    constexpr loom::ResourceKey<loom::Buffer> EwPressureKey{ "Climate.Winds.Pressure" };
    constexpr loom::ResourceKey<loom::Buffer> EwRingMeanTKey{ "Climate.Winds.RingMeanT" };
    constexpr loom::ResourceKey<loom::Buffer> EwRawItczKey{ "Climate.Winds.RawItcz" };
    constexpr loom::ResourceKey<loom::Buffer> EwSmoothItczKey{ "Climate.Winds.SmoothItcz" };
    constexpr loom::ResourceKey<loom::Buffer> EwWindScalarsKey{ "Climate.Winds.Scalars" };
    constexpr loom::ResourceKey<loom::Buffer> EwStommelCoeffKey{ "Climate.Ocean.StommelCoeff" };

    void ImportBuffer(loom::GraphBuilder& graph, loom::ResourceKey<loom::Buffer> key, int64_t bytes);
    void DeclarePersistent(loom::GraphBuilder& graph, loom::ResourceKey<loom::Buffer> key, int64_t bytes);
    void AddEnergyWindsDispatch(loom::SequenceBuilder& seq,
                                loom::PassKey pass_key,
                                std::string_view entry,
                                int32_t threads);
}

bool BuildClimateRingWeights(const InsolationHarmonics& harmonics,
                             ClimateEnergyWindsRingWeights& out_weights)
{
    const int32_t ringCount = harmonics.RingCount;
    const int32_t sampleCount = harmonics.SamplesPerYear;

    if (ringCount <= 0 || sampleCount <= 0)
    {
        return false;
    }

    const size_t tableSize = static_cast<size_t>(ringCount) * static_cast<size_t>(k_MonthCount);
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
        const int32_t m0 = static_cast<int32_t>(std::floor(mf)) % k_MonthCount;
        m0Idx[n] = static_cast<size_t>(m0);
        m1Idx[n] = static_cast<size_t>((m0 + 1) % k_MonthCount);
        mFrac[n] = mf - std::floor(mf);
    }

    for (int32_t r = 0; r < ringCount; ++r)
    {
        const size_t rowBase = static_cast<size_t>(r) * nSamples;
        const size_t outBase = static_cast<size_t>(r) * static_cast<size_t>(k_MonthCount);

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

ClimateEnergyWindsUniforms MakeClimateEnergyWindsUniforms(const SphereMeshFV& mesh,
                                                          const GenotypeParams& params,
                                                          int32_t island_count,
                                                          double friction_r)
{
    const double omega = std::max(std::abs(params.RotationRateRadS), 1.0e-12);
    const double hadleyDeg = std::min(30.0 * std::sqrt(k_EarthOmega / omega), 90.0);
    const int32_t bandCount = std::clamp(static_cast<int32_t>(std::llround(3.0 * std::sqrt(omega / k_EarthOmega))), 1, 9);
    const double binWidthKm = (2.0 * std::numbers::pi * params.RadiusKm) / static_cast<double>(k_LonBins);
    const double sigmaBins = std::max(2500.0 / std::max(binWidthKm, 1.0), 1.0);
    const int32_t itczRadius = std::min(static_cast<int32_t>(std::ceil(3.0 * sigmaBins)), k_LonBins / 2);

    const double pRatio = std::max(params.SurfacePressurePa, 100.0) / k_EarthPressurePa;
    const double oRatio = omega / k_EarthOmega;
    const double rRatio = std::max(params.RadiusKm, 100.0) / k_EarthRadiusKm;
    const double diffScale = std::pow(pRatio, 0.4) * std::pow(oRatio, -0.8) * std::pow(rRatio, -1.2);
    const double diffCap = 1.44 * std::max(params.OlrB, 0.1);
    const uint32_t flags = params.TidalLock ? 2u : 0u;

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
        .SurfacePressurePa = static_cast<float>(params.SurfacePressurePa),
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
        .Pad0 = 0.0f,
        .Pad1 = 0.0f,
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
    const int64_t monthF1 = n * k_MonthCount * 4;
    const int64_t ringTableF1 = rings * k_MonthCount * 4;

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
    ImportBuffer(graph, EwLonBinStartKey, static_cast<int64_t>(k_LonBins + 1) * 4);
    ImportBuffer(graph, EwLonBinCellsKey, f1);
    ImportBuffer(graph, EwCellLonFracLatKey, f2);
    ImportBuffer(graph, EwStommelCoeffKey, static_cast<int64_t>(k_MonthCount) * 4);

    DeclarePersistent(graph, EwAlbedoMonthlyKey, monthF1);
    DeclarePersistent(graph, EwF0Key, f1);
    DeclarePersistent(graph, EwF1Key, f2);
    DeclarePersistent(graph, EwF2Key, f2);
    DeclarePersistent(graph, EwT0Key, f1);
    DeclarePersistent(graph, EwT1Key, f2);
    DeclarePersistent(graph, EwT2Key, f2);
    DeclarePersistent(graph, EwCellDKey, f1);
    DeclarePersistent(graph, EwHeatCapKey, f1);
    DeclarePersistent(graph, EwWindStressKey, f2);
    DeclarePersistent(graph, EwEkmanKey, f2);
    DeclarePersistent(graph, EwGyreVelKey, f2);
    DeclarePersistent(graph, EwUpwellingMSKey, f1);
    DeclarePersistent(graph, EwUpwellRhsKey, f1);
    DeclarePersistent(graph, EwUpwellReturnWKey, f1);
    DeclarePersistent(graph, EwUpwellSumsKey, 8);
    DeclarePersistent(graph, EwPartialF2Key, partials * 8);
    DeclarePersistent(graph, EwTempSlMonthlyKey, monthF1);
    DeclarePersistent(graph, EwAnnualWindKey, f2);
    DeclarePersistent(graph, EwPressureKey, f1);
    DeclarePersistent(graph, EwRingMeanTKey, rings * 4);
    DeclarePersistent(graph, EwRawItczKey, static_cast<int64_t>(k_LonBins) * 4);
    DeclarePersistent(graph, EwSmoothItczKey, static_cast<int64_t>(k_LonBins) * 4);
    DeclarePersistent(graph, EwWindScalarsKey, 16);

    // Shared Thermal/Winds/Ocean -> Moisture contract buffers.
    DeclarePersistent(graph, MonthlyTempCKey, monthF1);
    DeclarePersistent(graph, MonthlyWindEastKey, monthF1);
    DeclarePersistent(graph, MonthlyWindNorthKey, monthF1);
    DeclarePersistent(graph, MonthlySeaIceKey, monthF1);
    DeclarePersistent(graph, SeaIceFracKey, f1);
    DeclarePersistent(graph, UpwellingMDayKey, f1);
    DeclarePersistent(graph, StommelPsiKey, f1);
    DeclarePersistent(graph, TempMeanCKey, f1);
    DeclarePersistent(graph, TempAmpCKey, f1);
}

void BuildClimateEnergyWindsPassGroups(loom::GraphBuilder& graph,
                                       loom::SequenceBuilder& seq,
                                       const ClimateEnergyWindsConfig& config,
                                       const ClimateGpuGraphLayout& layout)
{
    const int32_t cells = config.CellCount;
    const int32_t rings = config.RingCount;
    const int32_t bins = config.LonBinCount;
    (void)layout;

    {
        loom::PassGroupScope scope = seq.OpenGroup(ClimateInsolationGroup);
        AddEnergyWindsDispatch(seq, loom::PassKey::FromName(graph, "Climate.Thermal.InsolationProject"), "InsolationProjectCS", cells);
    }

    {
        loom::PassGroupScope scope = seq.OpenGroup(ClimateStommelPrepGroup);
        AddEnergyWindsDispatch(seq, loom::PassKey::FromName(graph, "Climate.Ocean.StommelWindStressEkman"), "StommelWindStressEkmanCS", cells);
        AddEnergyWindsDispatch(seq, loom::PassKey::FromName(graph, "Climate.Ocean.StommelCurlAndUpwell"), "StommelCurlAndUpwellCS", cells);
    }

    {
        loom::PassGroupScope scope = seq.OpenGroup(ClimateStommelAssembleGroup);
        AddEnergyWindsDispatch(seq, loom::PassKey::FromName(graph, "Climate.Ocean.StommelAssemble"), "StommelAssembleCS", cells);
    }

    {
        loom::PassGroupScope scope = seq.OpenGroup(ClimateOceanVelGroup);
        AddEnergyWindsDispatch(seq, loom::PassKey::FromName(graph, "Climate.Ocean.OceanVelUpwell"), "OceanVelUpwellCS", cells);
    }

    {
        loom::PassGroupScope scope = seq.OpenGroup(ClimateEbmPrepGroup);
        AddEnergyWindsDispatch(seq, loom::PassKey::FromName(graph, "Climate.Thermal.EbmDiffHeatCap"), "EbmDiffHeatCapCS", cells);
        AddEnergyWindsDispatch(seq, loom::PassKey::FromName(graph, "Climate.Thermal.EbmUpwellPartial"), "EbmUpwellPartialCS", cells);
        AddEnergyWindsDispatch(seq, loom::PassKey::FromName(graph, "Climate.Thermal.EbmUpwellFinish"), "EbmUpwellFinishCS", k_ClimateReduceThreads);
        AddEnergyWindsDispatch(seq, loom::PassKey::FromName(graph, "Climate.Thermal.EbmUpwellApply"), "EbmUpwellApplyCS", cells);
    }

    {
        loom::PassGroupScope scope = seq.OpenGroup(ClimateEbmAssembleScalarGroup);
        AddEnergyWindsDispatch(seq, loom::PassKey::FromName(graph, "Climate.Thermal.EbmAssembleScalar"), "EbmAssembleScalarCS", cells);
    }

    {
        loom::PassGroupScope scope = seq.OpenGroup(ClimateEbmAssembleBlock2Group);
        AddEnergyWindsDispatch(seq, loom::PassKey::FromName(graph, "Climate.Thermal.EbmAssembleBlock2"), "EbmAssembleBlock2CS", cells);
    }

    {
        loom::PassGroupScope scope = seq.OpenGroup(ClimateMonthlyTempGroup);
        AddEnergyWindsDispatch(seq, loom::PassKey::FromName(graph, "Climate.Thermal.EbmMonthlyTemp"), "EbmMonthlyTempCS", cells);
    }

    {
        loom::PassGroupScope scope = seq.OpenGroup(ClimateAlbedoUpdateGroup);
        AddEnergyWindsDispatch(seq, loom::PassKey::FromName(graph, "Climate.Thermal.AlbedoUpdatePartial"), "AlbedoUpdatePartialCS", cells);
        AddEnergyWindsDispatch(seq, loom::PassKey::FromName(graph, "Climate.Thermal.AlbedoUpdateFinish"), "AlbedoUpdateFinishCS", k_ClimateReduceThreads);
    }

    {
        loom::PassGroupScope scope = seq.OpenGroup(ClimateWindsMonthGroup);
        AddEnergyWindsDispatch(seq, loom::PassKey::FromName(graph, "Climate.Winds.GlobalPartial"), "WindsGlobalPartialCS", cells);
        AddEnergyWindsDispatch(seq, loom::PassKey::FromName(graph, "Climate.Winds.GlobalFinish"), "WindsGlobalFinishCS", k_ClimateReduceThreads);
        AddEnergyWindsDispatch(seq, loom::PassKey::FromName(graph, "Climate.Winds.RingMean"), "WindsRingMeanCS", rings);
        AddEnergyWindsDispatch(seq, loom::PassKey::FromName(graph, "Climate.Winds.RawItcz"), "WindsRawItczCS", bins);
        AddEnergyWindsDispatch(seq, loom::PassKey::FromName(graph, "Climate.Winds.SmoothItcz"), "WindsSmoothItczCS", bins);
        AddEnergyWindsDispatch(seq, loom::PassKey::FromName(graph, "Climate.Winds.Pressure"), "WindsPressureCS", cells);
        AddEnergyWindsDispatch(seq, loom::PassKey::FromName(graph, "Climate.Winds.Geostrophic"), "WindsGeostrophicCS", cells);
    }
}

namespace
{
    void ImportBuffer(loom::GraphBuilder& graph, loom::ResourceKey<loom::Buffer> key, int64_t bytes)
    {
        graph.Import(loom::BufferImportDeclaration{ .Key = key, .ByteSize = bytes });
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

    void AddEnergyWindsDispatch(loom::SequenceBuilder& seq,
                                loom::PassKey pass_key,
                                std::string_view entry,
                                int32_t threads)
    {
        seq.AddDispatch(pass_key, k_Trigger, k_Queue, [entry, threads](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", entry);
            pass.DispatchThreads(threads, 1, 1);
        });
    }
}
}
