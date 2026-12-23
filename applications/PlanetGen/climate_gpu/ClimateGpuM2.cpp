#include "ClimateGpuM2.hpp"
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

    constexpr loom::ResourceKey<loom::Buffer> M2UniformsKey{ "Climate.M2.Uniforms" };
    constexpr loom::ResourceKey<loom::Buffer> M2CellDirSinLatKey{ "Climate.M2.CellDirSinLat" };
    constexpr loom::ResourceKey<loom::Buffer> M2CellBasisEastKey{ "Climate.M2.CellBasisEast" };
    constexpr loom::ResourceKey<loom::Buffer> M2CellBasisNorthKey{ "Climate.M2.CellBasisNorth" };
    constexpr loom::ResourceKey<loom::Buffer> M2CellRingIdxKey{ "Climate.M2.CellRingIdx" };
    constexpr loom::ResourceKey<loom::Buffer> M2CellMaskFlagsKey{ "Climate.M2.CellMaskFlags" };
    constexpr loom::ResourceKey<loom::Buffer> M2IslandIdKey{ "Climate.M2.IslandId" };
    constexpr loom::ResourceKey<loom::Buffer> M2EdgeNbrKey{ "Climate.M2.EdgeNbr" };
    constexpr loom::ResourceKey<loom::Buffer> M2EdgeLenMKey{ "Climate.M2.EdgeLenM" };
    constexpr loom::ResourceKey<loom::Buffer> M2LapNbr03Key{ "Climate.M2.LapNbr03" };
    constexpr loom::ResourceKey<loom::Buffer> M2LapNbr47Key{ "Climate.M2.LapNbr47" };
    constexpr loom::ResourceKey<loom::Buffer> M2LapGeom03Key{ "Climate.M2.LapGeom03" };
    constexpr loom::ResourceKey<loom::Buffer> M2LapGeom47Key{ "Climate.M2.LapGeom47" };

    constexpr loom::ResourceKey<loom::Buffer> M2RingW0Key{ "Climate.M2.RingW0" };
    constexpr loom::ResourceKey<loom::Buffer> M2RingW1ReKey{ "Climate.M2.RingW1Re" };
    constexpr loom::ResourceKey<loom::Buffer> M2RingW1ImKey{ "Climate.M2.RingW1Im" };
    constexpr loom::ResourceKey<loom::Buffer> M2RingW2ReKey{ "Climate.M2.RingW2Re" };
    constexpr loom::ResourceKey<loom::Buffer> M2RingW2ImKey{ "Climate.M2.RingW2Im" };
    constexpr loom::ResourceKey<loom::Buffer> M2TidalQKey{ "Climate.M2.TidalQ" };
    constexpr loom::ResourceKey<loom::Buffer> M2RingStartKey{ "Climate.M2.RingStart" };
    constexpr loom::ResourceKey<loom::Buffer> M2RingCellsKey{ "Climate.M2.RingCells" };
    constexpr loom::ResourceKey<loom::Buffer> M2LonBinStartKey{ "Climate.M2.LonBinStart" };
    constexpr loom::ResourceKey<loom::Buffer> M2LonBinCellsKey{ "Climate.M2.LonBinCells" };
    constexpr loom::ResourceKey<loom::Buffer> M2CellLonFracLatKey{ "Climate.M2.CellLonFracLat" };

    constexpr loom::ResourceKey<loom::Buffer> M2AlbedoMonthlyKey{ "Climate.M2.AlbedoMonthly" };
    constexpr loom::ResourceKey<loom::Buffer> M2F0Key{ "Climate.M2.F0" };
    constexpr loom::ResourceKey<loom::Buffer> M2F1Key{ "Climate.M2.F1" };
    constexpr loom::ResourceKey<loom::Buffer> M2F2Key{ "Climate.M2.F2" };
    constexpr loom::ResourceKey<loom::Buffer> M2T0Key{ "Climate.M2.T0" };
    constexpr loom::ResourceKey<loom::Buffer> M2T1Key{ "Climate.M2.T1" };
    constexpr loom::ResourceKey<loom::Buffer> M2T2Key{ "Climate.M2.T2" };
    constexpr loom::ResourceKey<loom::Buffer> M2CellDKey{ "Climate.M2.CellD" };
    constexpr loom::ResourceKey<loom::Buffer> M2HeatCapKey{ "Climate.M2.HeatCap" };
    constexpr loom::ResourceKey<loom::Buffer> M2WindStressKey{ "Climate.M2.WindStress" };
    constexpr loom::ResourceKey<loom::Buffer> M2EkmanKey{ "Climate.M2.Ekman" };
    constexpr loom::ResourceKey<loom::Buffer> M2GyreVelKey{ "Climate.M2.GyreVel" };
    constexpr loom::ResourceKey<loom::Buffer> M2UpwellingMSKey{ "Climate.M2.UpwellingMS" };
    constexpr loom::ResourceKey<loom::Buffer> M2UpwellRhsKey{ "Climate.M2.UpwellRhs" };
    constexpr loom::ResourceKey<loom::Buffer> M2UpwellReturnWKey{ "Climate.M2.UpwellReturnW" };
    constexpr loom::ResourceKey<loom::Buffer> M2UpwellSumsKey{ "Climate.M2.UpwellSums" };
    constexpr loom::ResourceKey<loom::Buffer> M2PartialF2Key{ "Climate.M2.PartialF2" };
    constexpr loom::ResourceKey<loom::Buffer> M2TempSlMonthlyKey{ "Climate.M2.TempSlMonthly" };
    constexpr loom::ResourceKey<loom::Buffer> M2AnnualWindKey{ "Climate.M2.AnnualWind" };
    constexpr loom::ResourceKey<loom::Buffer> M2PressureKey{ "Climate.M2.Pressure" };
    constexpr loom::ResourceKey<loom::Buffer> M2RingMeanTKey{ "Climate.M2.RingMeanT" };
    constexpr loom::ResourceKey<loom::Buffer> M2RawItczKey{ "Climate.M2.RawItcz" };
    constexpr loom::ResourceKey<loom::Buffer> M2SmoothItczKey{ "Climate.M2.SmoothItcz" };
    constexpr loom::ResourceKey<loom::Buffer> M2WindScalarsKey{ "Climate.M2.WindScalars" };
    constexpr loom::ResourceKey<loom::Buffer> M2StommelCoeffKey{ "Climate.M2.StommelCoeff" };

    void ImportBuffer(loom::GraphBuilder& graph, loom::ResourceKey<loom::Buffer> key, int64_t bytes);
    void DeclarePersistent(loom::GraphBuilder& graph, loom::ResourceKey<loom::Buffer> key, int64_t bytes);
    void AddM2Dispatch(loom::SequenceBuilder& seq,
                       loom::PassKey pass_key,
                       std::string_view entry,
                       int32_t threads);
}

bool BuildClimateM2RingWeights(const InsolationHarmonics& harmonics,
                               ClimateM2RingWeights& out_weights)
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

ClimateM2Uniforms MakeClimateM2Uniforms(const SphereMeshFV& mesh,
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

    return ClimateM2Uniforms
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

void DeclareClimateM2Buffers(loom::GraphBuilder& graph, const ClimateM2Config& config)
{
    const int64_t n = static_cast<int64_t>(config.CellCount);
    const int64_t rings = static_cast<int64_t>(config.RingCount);
    const int64_t partials = static_cast<int64_t>(config.PartialCount);
    const int64_t f1 = n * 4;
    const int64_t f2 = n * 8;
    const int64_t f4 = n * 16;
    const int64_t monthF1 = n * k_MonthCount * 4;
    const int64_t ringTableF1 = rings * k_MonthCount * 4;

    ImportBuffer(graph, M2UniformsKey, static_cast<int64_t>(sizeof(ClimateM2Uniforms)));
    ImportBuffer(graph, M2CellDirSinLatKey, f4);
    ImportBuffer(graph, M2CellBasisEastKey, f4);
    ImportBuffer(graph, M2CellBasisNorthKey, f4);
    ImportBuffer(graph, M2CellRingIdxKey, f1);
    ImportBuffer(graph, M2CellMaskFlagsKey, f1);
    ImportBuffer(graph, M2IslandIdKey, f1);
    ImportBuffer(graph, M2EdgeNbrKey, f4);
    ImportBuffer(graph, M2EdgeLenMKey, f4);
    ImportBuffer(graph, M2LapNbr03Key, f4);
    ImportBuffer(graph, M2LapNbr47Key, f4);
    ImportBuffer(graph, M2LapGeom03Key, f4);
    ImportBuffer(graph, M2LapGeom47Key, f4);

    ImportBuffer(graph, M2RingW0Key, ringTableF1);
    ImportBuffer(graph, M2RingW1ReKey, ringTableF1);
    ImportBuffer(graph, M2RingW1ImKey, ringTableF1);
    ImportBuffer(graph, M2RingW2ReKey, ringTableF1);
    ImportBuffer(graph, M2RingW2ImKey, ringTableF1);
    ImportBuffer(graph, M2TidalQKey, f1);
    ImportBuffer(graph, M2RingStartKey, (rings + 1) * 4);
    ImportBuffer(graph, M2RingCellsKey, f1);
    ImportBuffer(graph, M2LonBinStartKey, static_cast<int64_t>(k_LonBins + 1) * 4);
    ImportBuffer(graph, M2LonBinCellsKey, f1);
    ImportBuffer(graph, M2CellLonFracLatKey, f2);
    ImportBuffer(graph, M2StommelCoeffKey, static_cast<int64_t>(k_MonthCount) * 4);

    DeclarePersistent(graph, M2AlbedoMonthlyKey, monthF1);
    DeclarePersistent(graph, M2F0Key, f1);
    DeclarePersistent(graph, M2F1Key, f2);
    DeclarePersistent(graph, M2F2Key, f2);
    DeclarePersistent(graph, M2T0Key, f1);
    DeclarePersistent(graph, M2T1Key, f2);
    DeclarePersistent(graph, M2T2Key, f2);
    DeclarePersistent(graph, M2CellDKey, f1);
    DeclarePersistent(graph, M2HeatCapKey, f1);
    DeclarePersistent(graph, M2WindStressKey, f2);
    DeclarePersistent(graph, M2EkmanKey, f2);
    DeclarePersistent(graph, M2GyreVelKey, f2);
    DeclarePersistent(graph, M2UpwellingMSKey, f1);
    DeclarePersistent(graph, M2UpwellRhsKey, f1);
    DeclarePersistent(graph, M2UpwellReturnWKey, f1);
    DeclarePersistent(graph, M2UpwellSumsKey, 8);
    DeclarePersistent(graph, M2PartialF2Key, partials * 8);
    DeclarePersistent(graph, M2TempSlMonthlyKey, monthF1);
    DeclarePersistent(graph, M2AnnualWindKey, f2);
    DeclarePersistent(graph, M2PressureKey, f1);
    DeclarePersistent(graph, M2RingMeanTKey, rings * 4);
    DeclarePersistent(graph, M2RawItczKey, static_cast<int64_t>(k_LonBins) * 4);
    DeclarePersistent(graph, M2SmoothItczKey, static_cast<int64_t>(k_LonBins) * 4);
    DeclarePersistent(graph, M2WindScalarsKey, 16);

    // Locked M2 -> M3 contract buffers.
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

void BuildClimateM2PassGroups(loom::GraphBuilder& graph,
                              loom::SequenceBuilder& seq,
                              const ClimateM2Config& config,
                              const ClimateGpuGraphLayout& layout)
{
    const int32_t cells = config.CellCount;
    const int32_t rings = config.RingCount;
    const int32_t bins = config.LonBinCount;
    (void)layout;

    {
        loom::PassGroupScope scope = seq.OpenGroup(ClimateM2InsolationGroup);
        AddM2Dispatch(seq, loom::PassKey::FromName(graph, "Climate.M2.InsolationProject"), "InsolationProjectCS", cells);
    }

    {
        loom::PassGroupScope scope = seq.OpenGroup(ClimateM2StommelPrepGroup);
        AddM2Dispatch(seq, loom::PassKey::FromName(graph, "Climate.M2.StommelWindStressEkman"), "StommelWindStressEkmanCS", cells);
        AddM2Dispatch(seq, loom::PassKey::FromName(graph, "Climate.M2.StommelCurlAndUpwell"), "StommelCurlAndUpwellCS", cells);
    }

    {
        loom::PassGroupScope scope = seq.OpenGroup(ClimateM2StommelAssembleGroup);
        AddM2Dispatch(seq, loom::PassKey::FromName(graph, "Climate.M2.StommelAssemble"), "StommelAssembleCS", cells);
    }

    {
        loom::PassGroupScope scope = seq.OpenGroup(ClimateM2OceanVelGroup);
        AddM2Dispatch(seq, loom::PassKey::FromName(graph, "Climate.M2.OceanVelUpwell"), "OceanVelUpwellCS", cells);
    }

    {
        loom::PassGroupScope scope = seq.OpenGroup(ClimateM2EbmPrepGroup);
        AddM2Dispatch(seq, loom::PassKey::FromName(graph, "Climate.M2.EbmDiffHeatCap"), "EbmDiffHeatCapCS", cells);
        AddM2Dispatch(seq, loom::PassKey::FromName(graph, "Climate.M2.EbmUpwellPartial"), "EbmUpwellPartialCS", cells);
        AddM2Dispatch(seq, loom::PassKey::FromName(graph, "Climate.M2.EbmUpwellFinish"), "EbmUpwellFinishCS", k_ClimateReduceThreads);
        AddM2Dispatch(seq, loom::PassKey::FromName(graph, "Climate.M2.EbmUpwellApply"), "EbmUpwellApplyCS", cells);
    }

    {
        loom::PassGroupScope scope = seq.OpenGroup(ClimateM2EbmAssembleScalarGroup);
        AddM2Dispatch(seq, loom::PassKey::FromName(graph, "Climate.M2.EbmAssembleScalar"), "EbmAssembleScalarCS", cells);
    }

    {
        loom::PassGroupScope scope = seq.OpenGroup(ClimateM2EbmAssembleBlock2Group);
        AddM2Dispatch(seq, loom::PassKey::FromName(graph, "Climate.M2.EbmAssembleBlock2"), "EbmAssembleBlock2CS", cells);
    }

    {
        loom::PassGroupScope scope = seq.OpenGroup(ClimateM2MonthlyTempGroup);
        AddM2Dispatch(seq, loom::PassKey::FromName(graph, "Climate.M2.EbmMonthlyTemp"), "EbmMonthlyTempCS", cells);
    }

    {
        loom::PassGroupScope scope = seq.OpenGroup(ClimateM2AlbedoUpdateGroup);
        AddM2Dispatch(seq, loom::PassKey::FromName(graph, "Climate.M2.AlbedoUpdatePartial"), "AlbedoUpdatePartialCS", cells);
        AddM2Dispatch(seq, loom::PassKey::FromName(graph, "Climate.M2.AlbedoUpdateFinish"), "AlbedoUpdateFinishCS", k_ClimateReduceThreads);
    }

    {
        loom::PassGroupScope scope = seq.OpenGroup(ClimateM2WindsMonthGroup);
        AddM2Dispatch(seq, loom::PassKey::FromName(graph, "Climate.M2.WindsGlobalPartial"), "WindsGlobalPartialCS", cells);
        AddM2Dispatch(seq, loom::PassKey::FromName(graph, "Climate.M2.WindsGlobalFinish"), "WindsGlobalFinishCS", k_ClimateReduceThreads);
        AddM2Dispatch(seq, loom::PassKey::FromName(graph, "Climate.M2.WindsRingMean"), "WindsRingMeanCS", rings);
        AddM2Dispatch(seq, loom::PassKey::FromName(graph, "Climate.M2.WindsRawItcz"), "WindsRawItczCS", bins);
        AddM2Dispatch(seq, loom::PassKey::FromName(graph, "Climate.M2.WindsSmoothItcz"), "WindsSmoothItczCS", bins);
        AddM2Dispatch(seq, loom::PassKey::FromName(graph, "Climate.M2.WindsPressure"), "WindsPressureCS", cells);
        AddM2Dispatch(seq, loom::PassKey::FromName(graph, "Climate.M2.WindsGeostrophic"), "WindsGeostrophicCS", cells);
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

    void AddM2Dispatch(loom::SequenceBuilder& seq,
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
