#include "ClimateGpuMoisture.hpp"
#include "ClimateGpuOps.hpp"
#include "ClimateGpuTypes.hpp"
#include "ClimateTypes.hpp"
#include "Declarations.hpp"
#include "GraphBuilder.hpp"
#include "Iteration.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "ClimateConstants.hpp"
#include "ClimateGpuEnergyWinds.hpp"
#include "SequenceBuilder.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <vector>

namespace planet::climate::gpu
{
namespace
{
    constexpr double k_RhoWater = 1025.0;
    constexpr double k_LatentHeatVaporJPerKg = 2.5e6;
    constexpr double k_InvRhoWaterLv = 1.0 / (k_RhoWater * k_LatentHeatVaporJPerKg);
    constexpr double k_AtmSwAbsFrac = 0.30;
    constexpr double k_JrTropopauseTempK = 185.0;
    constexpr double k_JrRefTempK = 288.0;
    constexpr double k_InvJrRefTempSpanK = 1.0 / (k_JrRefTempK - k_JrTropopauseTempK);
    constexpr double k_JrCoolingCoeff = 0.35;
    constexpr double k_InvMonthCount = 1.0 / 12.0;
    constexpr double k_EvapCoeffCE = 1.2e-3;
    constexpr double k_RossbySpeedMS = 80.0;
    constexpr double k_DegToRad = std::numbers::pi / 180.0;
    constexpr loom::RunPolicy k_Trigger = loom::RunPolicy::OnTrigger;
    constexpr loom::QueueAffinity k_Queue = loom::QueueAffinity::Graphics;

    constexpr loom::ResourceKey<loom::Buffer> k_LfpmScratchOuterXKey{ "Climate.Moisture.ScratchOuterX" };
    constexpr loom::ResourceKey<loom::Buffer> k_LfpmAlbedoMonthlyKey{ "Climate.Thermal.AlbedoMonthly" };

    void DeclarePersistent(loom::GraphBuilder& graph, loom::ResourceKey<loom::Buffer> key, int64_t bytes);
    void ImportBuffer(loom::GraphBuilder& graph, loom::ResourceKey<loom::Buffer> key, int64_t bytes);
}

static_assert(sizeof(LfpmGpuUniforms) == 128u);

LfpmGpuUniforms MakeLfpmGpuUniforms(const SphereMeshFV& mesh,
                                    const GenotypeParams& params,
                                    int32_t month_index,
                                    int32_t partial_count) noexcept
{
    const ClimateConstants pc = MakeClimateConstants(params);
    const double lC = std::max(params.CondensationLengthKm, 1.0) * 1000.0;
    const double lF = std::max(params.FalloutLengthKm, 1.0) * 1000.0;
    const double reachKm = params.ContinentalityLengthKm * std::max(params.RainReachScale, 0.01);
    const double lL = std::max(reachKm, params.CondensationLengthKm + 1.0) * 1000.0;
    const double beta0 = (1.0 - lC / lL) * (lL / lF - 1.0);
    const double invArea = 1.0 / mesh.CellAreaM2;
    const double evapPrefactor = params.WaterInventoryScale * (pc.RhoAirKgM3 / k_RhoWater) * k_EvapCoeffCE;
    const double diffVapour = std::max(params.EddyMoistureDiffusivityM2S, 0.0);
    const double diffCloud = 0.25 * diffVapour;
    const double stormTrackScale = std::max(params.StormTrackScale, 0.0);
    const double f0 = k_RossbySpeedMS / std::max(0.25 * mesh.RadiusM, 1.0);
    const double twoOmegaInvF0 = (2.0 * std::abs(params.RotationRateRadS)) / f0;

    return LfpmGpuUniforms
    {
        .LengthParams =
        {
            static_cast<float>(lC),
            static_cast<float>(lF),
            static_cast<float>(beta0),
            static_cast<float>(invArea),
        },
        .PhysicsParams =
        {
            static_cast<float>(evapPrefactor),
            static_cast<float>(diffVapour),
            static_cast<float>(diffCloud),
            static_cast<float>(stormTrackScale),
        },
        .SurfaceParams =
        {
            static_cast<float>(pc.SurfacePressurePa),
            static_cast<float>(params.RelHumidity),
            static_cast<float>(params.LandRecyclingMax),
            static_cast<float>(params.RecycleScaleHeightKm),
        },
        .PlanetParams =
        {
            static_cast<float>(params.RotationRateRadS),
            static_cast<float>(mesh.RadiusM),
            static_cast<float>(params.ObliquityDeg * k_DegToRad),
            static_cast<float>(twoOmegaInvF0),
        },
        .DerivedParams =
        {
            static_cast<float>(pc.YearSeconds),
            static_cast<float>(pc.LapseRateKPerKm),
            static_cast<float>(pc.EadyThermalWindCoeff),
            static_cast<float>(pc.WaterAirMolarRatio),
        },
        .EnergyParams =
        {
            static_cast<float>(k_InvRhoWaterLv),
            static_cast<float>(pc.SeaFreezingC),
            static_cast<float>(1.0 / static_cast<double>(std::max(mesh.CellCount, 1))),
            static_cast<float>(k_AtmSwAbsFrac),
        },
        .JrParams =
        {
            static_cast<float>(k_JrTropopauseTempK),
            static_cast<float>(k_InvJrRefTempSpanK),
            static_cast<float>(k_JrCoolingCoeff),
            static_cast<float>(k_InvMonthCount),
        },
        .CellCount = static_cast<uint32_t>(mesh.CellCount),
        .MonthIndex = static_cast<uint32_t>(month_index),
        .PartialCount = static_cast<uint32_t>(partial_count),
        .Flags = ((pc.Spin == SpinMode::LockedToStar) ? k_LfpmFlagTidalLock : 0u)
            | ((params.Fidelity == FidelityTier::Fast) ? k_LfpmFlagBroadcastAnnual : 0u),
    };
}

void PackLfpmStaticInputsForGpu(const SphereMeshFV& mesh,
                                const ClimateMask& mask,
                                LfpmStaticMeshInputs& out_inputs)
{
    const size_t n = static_cast<size_t>(mesh.CellCount);
    const bool hasLakes = !mask.FloodedLake.empty();

    std::vector<float> waterBits(n);

    for (size_t i = 0u; i < n; ++i)
    {
        const uint32_t oceanBit = (mask.ConnectedOcean[i] != 0u) ? 1u : 0u;
        const uint32_t lakeBit = (hasLakes && mask.FloodedLake[i] != 0u) ? 2u : 0u;
        waterBits[i] = static_cast<float>(oceanBit | lakeBit);
    }

    // one output at a time: a single loop over all of them has more streams than the prefetcher follows
    InterleaveFour({ mesh.DirX, mesh.DirY, mesh.DirZ, mesh.SinLat }, out_inputs.DirSinLat);
    InterleaveFour({ mesh.EastX, mesh.EastY, mesh.EastZ, mask.ElevKm }, out_inputs.EastElev);
    InterleaveFour({ mesh.NorthX, mesh.NorthY, mesh.NorthZ, waterBits }, out_inputs.NorthMask);
    InterleaveFour({ mesh.EdgeNbr[0], mesh.EdgeNbr[1], mesh.EdgeNbr[2], mesh.EdgeNbr[3] }, out_inputs.EdgeNbr);
    InterleaveFour({ mesh.EdgeLenM[0], mesh.EdgeLenM[1], mesh.EdgeLenM[2], mesh.EdgeLenM[3] }, out_inputs.EdgeLenM);
    InterleaveFour({ mesh.EdgeDistM[0], mesh.EdgeDistM[1], mesh.EdgeDistM[2], mesh.EdgeDistM[3] }, out_inputs.EdgeDistM);

    const std::span neighbors{ mesh.LapNbr };
    const std::span weights{ mesh.LapGeom };
    InterleaveLaplacian(neighbors.first<4>(), weights.first<4>(), out_inputs.LapNbr03, out_inputs.LapGeom03);
    InterleaveLaplacian(neighbors.last<4>(), weights.last<4>(), out_inputs.LapNbr47, out_inputs.LapGeom47);
}

void DeclareClimateMoistureBuffers(loom::GraphBuilder& graph,
                                   int32_t cell_count,
                                   int32_t partial_count)
{
    const int64_t n = static_cast<int64_t>(cell_count);
    const int64_t f1Bytes = n * static_cast<int64_t>(sizeof(float));
    const int64_t f2Bytes = f1Bytes * 2;
    const int64_t f4Bytes = f1Bytes * 4;
    const int64_t u4Bytes = n * static_cast<int64_t>(sizeof(uint32_t)) * 4;
    const int64_t monthlyBytes = f1Bytes * static_cast<int64_t>(k_LfpmMonthCount);
    const int64_t wbPartialBytes = static_cast<int64_t>(partial_count)
        * static_cast<int64_t>(k_LfpmMonthCount)
        * static_cast<int64_t>(sizeof(float)) * 2;
    const int64_t annPartialBytes = static_cast<int64_t>(partial_count)
        * static_cast<int64_t>(sizeof(float)) * 8;
    const int64_t statsBytes = static_cast<int64_t>(k_LfpmGlobalStatsCount)
        * static_cast<int64_t>(sizeof(float));

    ImportBuffer(graph, MonthlyTempCKey, monthlyBytes);
    ImportBuffer(graph, MonthlyWindEastKey, monthlyBytes);
    ImportBuffer(graph, MonthlyWindNorthKey, monthlyBytes);

    ImportBuffer(graph, LfpmUniformsKey, static_cast<int64_t>(sizeof(LfpmGpuUniforms)));
    ImportBuffer(graph, LfpmDirSinLatKey, f4Bytes);
    ImportBuffer(graph, LfpmEastElevKey, f4Bytes);
    ImportBuffer(graph, LfpmNorthMaskKey, f4Bytes);
    ImportBuffer(graph, LfpmEdgeNbrKey, u4Bytes);
    ImportBuffer(graph, LfpmEdgeLenMKey, f4Bytes);
    ImportBuffer(graph, LfpmEdgeDistMKey, f4Bytes);
    ImportBuffer(graph, LfpmLapNbr03Key, u4Bytes);
    ImportBuffer(graph, LfpmLapNbr47Key, u4Bytes);
    ImportBuffer(graph, LfpmLapGeom03Key, f4Bytes);
    ImportBuffer(graph, LfpmLapGeom47Key, f4Bytes);

    DeclarePersistent(graph, LfpmStormGeomKey, f2Bytes);
    DeclarePersistent(graph, LfpmBaroStateKey, f4Bytes);
    DeclarePersistent(graph, LfpmCellStateKey, f4Bytes);
    const int64_t ringCount = 4 * static_cast<int64_t>(std::lround(std::sqrt(static_cast<double>(cell_count) / 12.0))) - 1;
    const int64_t ringQBytes = std::max<int64_t>(ringCount, 1) * static_cast<int64_t>(k_LfpmMonthCount) * static_cast<int64_t>(sizeof(float));
    const int64_t budgetPartialBytes = static_cast<int64_t>(partial_count) * static_cast<int64_t>(sizeof(float)) * 4;
    const int64_t budgetScalarBytes = 4 * static_cast<int64_t>(sizeof(float));
    ImportBuffer(graph, LfpmRingQMonthlyKey, ringQBytes);
    DeclarePersistent(graph, LfpmBudgetPartialKey, budgetPartialBytes);
    DeclarePersistent(graph, LfpmBudgetScalarKey, budgetScalarBytes);
    DeclarePersistent(graph, k_LfpmScratchOuterXKey, f4Bytes);
    ImportBuffer(graph, MonthlyPrecipMSKey, monthlyBytes);
    ImportBuffer(graph, MonthlyPrecipMYrKey, monthlyBytes);
    ImportBuffer(graph, MonthlyEvapMSKey, monthlyBytes);
    ImportBuffer(graph, MonthlyVapourFluxKey, monthlyBytes);
    ImportBuffer(graph, MonthlyCloudFluxKey, monthlyBytes);
    ImportBuffer(graph, PrecipAnnualMYrKey, f1Bytes);
    ImportBuffer(graph, EvapAnnualMYrKey, f1Bytes);
    ImportBuffer(graph, PetAnnualMYrKey, f1Bytes);
    ImportBuffer(graph, FloodRainShareKey, f1Bytes);
    ImportBuffer(graph, SeasonalityIndexKey, f1Bytes);
    ImportBuffer(graph, AridityIndexKey, f1Bytes);
    DeclarePersistent(graph, LfpmWbPartialKey, wbPartialBytes);
    DeclarePersistent(graph, LfpmAnnualPartialKey, annPartialBytes);
    ImportBuffer(graph, LfpmGlobalStatsKey, statsBytes);
}

void EmitClimateMoisturePreSolveGroups(loom::GraphBuilder& graph,
                                       loom::SequenceBuilder& seq,
                                       int32_t cell_count,
                                       const ClimateBlock2LevelKeys& block2_top)
{
    {
        loom::PassGroupScope scope = seq.OpenGroup(ClimateLfpmGeomGroup);
        const auto buildStormGeom = [cell_count](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "LfpmStormGeomCS");
            pass.Bind("LfpmParams", LfpmUniformsKey);
            pass.Bind("LfpmDirSinLatIn", LfpmDirSinLatKey);
            pass.Bind("LfpmEastElevIn", LfpmEastElevKey);
            pass.Bind("LfpmEdgeNbrIn", LfpmEdgeNbrKey);
            pass.Bind("LfpmEdgeDistMIn", LfpmEdgeDistMKey);
            pass.Bind("LfpmStormGeomOut", LfpmStormGeomKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cell_count, 1, 1);
        };
        seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Moisture.Pass.StormGeom"),
                        k_Trigger,
                        k_Queue,
                        buildStormGeom);
    }

    {
        loom::PassGroupScope scope = seq.OpenGroup(ClimateLfpmMonthAssembleGroup);
        const auto buildBaro = [cell_count](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "LfpmBaroclinicIndexCS");
            pass.Bind("LfpmParams", LfpmUniformsKey);
            pass.Bind("LfpmEastElevIn", LfpmEastElevKey);
            pass.Bind("LfpmEdgeNbrIn", LfpmEdgeNbrKey);
            pass.Bind("LfpmEdgeDistMIn", LfpmEdgeDistMKey);
            pass.BindFrameStart("MonthlyTempCIn", MonthlyTempCKey);
            pass.Bind("LfpmStormGeomIn", LfpmStormGeomKey);
            pass.Bind("LfpmBaroStateOut", LfpmBaroStateKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cell_count, 1, 1);
        };
        seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Moisture.Pass.BaroclinicIndex"),
                        k_Trigger,
                        k_Queue,
                        buildBaro);

        const auto buildBudgetPartial = [cell_count](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "LfpmEnergyBudgetPartialCS");
            pass.Bind("LfpmParams", LfpmUniformsKey);
            pass.Bind("LfpmNorthMaskIn", LfpmNorthMaskKey);
            pass.BindFrameStart("MonthlyTempCIn", MonthlyTempCKey);
            pass.BindFrameStart("MonthlyWindEastIn", MonthlyWindEastKey);
            pass.BindFrameStart("MonthlyWindNorthIn", MonthlyWindNorthKey);
            pass.Bind("LfpmBaroStateIn", LfpmBaroStateKey);
            pass.Bind("EwTidalQIn", EwTidalQKey);
            pass.Bind("EwCellRingIdxIn", EwCellRingIdxKey);
            pass.Bind("LfpmRingQMonthlyIn", LfpmRingQMonthlyKey);
            pass.Bind("EwAlbedoMonthlyIn", k_LfpmAlbedoMonthlyKey);
            pass.Bind("EwOlrMeanIn", EwOlrMeanKey);
            pass.Bind("LfpmBudgetPartialOut", LfpmBudgetPartialKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cell_count, 1, 1);
        };
        seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Moisture.Pass.EnergyBudgetPartial"),
                        k_Trigger,
                        k_Queue,
                        buildBudgetPartial);

        const auto buildBudgetReduce = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "LfpmEnergyBudgetReduceCS");
            pass.Bind("LfpmParams", LfpmUniformsKey);
            pass.Bind("LfpmBudgetPartialIn", LfpmBudgetPartialKey);
            pass.Bind("LfpmBudgetScalarOut", LfpmBudgetScalarKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(256, 1, 1);
        };
        seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Moisture.Pass.EnergyBudgetReduce"),
                        k_Trigger,
                        k_Queue,
                        buildBudgetReduce);

        const auto buildAssemble = [cell_count, block2_top](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "LfpmAssembleCS");
            pass.Bind("LfpmParams", LfpmUniformsKey);
            pass.Bind("LfpmDirSinLatIn", LfpmDirSinLatKey);
            pass.Bind("LfpmEastElevIn", LfpmEastElevKey);
            pass.Bind("LfpmNorthMaskIn", LfpmNorthMaskKey);
            pass.Bind("LfpmEdgeNbrIn", LfpmEdgeNbrKey);
            pass.Bind("LfpmEdgeLenMIn", LfpmEdgeLenMKey);
            pass.Bind("LfpmEdgeDistMIn", LfpmEdgeDistMKey);
            pass.Bind("LfpmLapNbr03In", LfpmLapNbr03Key);
            pass.Bind("LfpmLapNbr47In", LfpmLapNbr47Key);
            pass.Bind("LfpmLapGeom03In", LfpmLapGeom03Key);
            pass.Bind("LfpmLapGeom47In", LfpmLapGeom47Key);
            pass.BindFrameStart("MonthlyTempCIn", MonthlyTempCKey);
            pass.BindFrameStart("MonthlyWindEastIn", MonthlyWindEastKey);
            pass.BindFrameStart("MonthlyWindNorthIn", MonthlyWindNorthKey);
            pass.Bind("LfpmStormGeomIn", LfpmStormGeomKey);
            pass.Bind("LfpmBaroStateIn", LfpmBaroStateKey);
            pass.Bind("LfpmBudgetScalarIn", LfpmBudgetScalarKey);
            pass.Bind("BlockDiagOut", block2_top.Diag, loom::AccessModifier::WriteOnly);
            pass.Bind("Nbr03Out", block2_top.Nbr03, loom::AccessModifier::WriteOnly);
            pass.Bind("Nbr47Out", block2_top.Nbr47, loom::AccessModifier::WriteOnly);
            pass.Bind("BlockOff00_03Out", block2_top.Off00_03, loom::AccessModifier::WriteOnly);
            pass.Bind("BlockOff00_47Out", block2_top.Off00_47, loom::AccessModifier::WriteOnly);
            pass.Bind("BlockOff11_03Out", block2_top.Off11_03, loom::AccessModifier::WriteOnly);
            pass.Bind("BlockOff11_47Out", block2_top.Off11_47, loom::AccessModifier::WriteOnly);
            pass.Bind("BlockOuterBOut", ClimateBlock2OuterBKey, loom::AccessModifier::WriteOnly);
            pass.Bind("BlockOuterXRW", k_LfpmScratchOuterXKey);
            pass.Bind("LfpmCellStateOut", LfpmCellStateKey, loom::AccessModifier::WriteOnly);
            pass.Bind("MonthlyEvapMSOut", MonthlyEvapMSKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cell_count, 1, 1);
        };
        seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Moisture.Pass.Assemble"),
                        k_Trigger,
                        k_Queue,
                        buildAssemble);
    }
}

void EmitClimateMoisturePostSolveGroups(loom::GraphBuilder& graph,
                                        loom::SequenceBuilder& seq,
                                        int32_t cell_count)
{
    {
        loom::PassGroupScope scope = seq.OpenGroup(ClimateLfpmMonthPostGroup);
        const auto buildPrecipPost = [cell_count](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "LfpmPrecipPostCS");
            pass.Bind("LfpmParams", LfpmUniformsKey);
            pass.Bind("BlockOuterXIn", ClimateBlock2OuterXKey);
            pass.Bind("LfpmCellStateIn", LfpmCellStateKey);
            pass.Bind("MonthlyPrecipMSOut", MonthlyPrecipMSKey, loom::AccessModifier::WriteOnly);
            pass.Bind("MonthlyPrecipMYrOut", MonthlyPrecipMYrKey, loom::AccessModifier::WriteOnly);
            pass.Bind("MonthlyVapourFluxOut", MonthlyVapourFluxKey, loom::AccessModifier::WriteOnly);
            pass.Bind("MonthlyCloudFluxOut", MonthlyCloudFluxKey, loom::AccessModifier::WriteOnly);
            pass.Bind("LfpmWbPartialOut", LfpmWbPartialKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cell_count, 1, 1);
        };
        seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Moisture.Pass.PrecipPost"),
                        k_Trigger,
                        k_Queue,
                        buildPrecipPost);
    }

    {
        loom::PassGroupScope scope = seq.OpenGroup(ClimateLfpmAnnualGroup);
        const auto buildAnnualReduce = [cell_count](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "LfpmAnnualReduceCS");
            pass.Bind("LfpmParams", LfpmUniformsKey);
            pass.Bind("LfpmDirSinLatIn", LfpmDirSinLatKey);
            pass.Bind("LfpmNorthMaskIn", LfpmNorthMaskKey);
            pass.Bind("MonthlyTempCIn", MonthlyTempCKey);
            pass.Bind("MonthlyPrecipMSIn", MonthlyPrecipMSKey);
            pass.Bind("MonthlyEvapMSIn", MonthlyEvapMSKey);
            pass.Bind("PrecipAnnualMYrOut", PrecipAnnualMYrKey, loom::AccessModifier::WriteOnly);
            pass.Bind("EvapAnnualMYrOut", EvapAnnualMYrKey, loom::AccessModifier::WriteOnly);
            pass.Bind("PetAnnualMYrOut", PetAnnualMYrKey, loom::AccessModifier::WriteOnly);
            pass.Bind("FloodRainShareOut", FloodRainShareKey, loom::AccessModifier::WriteOnly);
            pass.Bind("SeasonalityIndexOut", SeasonalityIndexKey, loom::AccessModifier::WriteOnly);
            pass.Bind("AridityIndexOut", AridityIndexKey, loom::AccessModifier::WriteOnly);
            pass.Bind("LfpmAnnualPartialOut", LfpmAnnualPartialKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cell_count, 1, 1);
        };
        seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Moisture.Pass.AnnualReduce"),
                        k_Trigger,
                        k_Queue,
                        buildAnnualReduce);

        const auto buildStatsReduce = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("ClimateSphere", "LfpmStatsReduceCS");
            pass.Bind("LfpmParams", LfpmUniformsKey);
            pass.Bind("LfpmAnnualPartialIn", LfpmAnnualPartialKey);
            pass.Bind("LfpmWbPartialIn", LfpmWbPartialKey);
            pass.Bind("LfpmGlobalStatsOut", LfpmGlobalStatsKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(256, 1, 1);
        };
        seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Moisture.Pass.StatsReduce"),
                        k_Trigger,
                        k_Queue,
                        buildStatsReduce);
    }
}

namespace
{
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

    void ImportBuffer(loom::GraphBuilder& graph, loom::ResourceKey<loom::Buffer> key, int64_t bytes)
    {
        graph.Import(loom::BufferImportDeclaration
        {
            .Key = key,
            .ByteSize = bytes,
        });
    }
}
}
