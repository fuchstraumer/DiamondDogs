#include "ClimateGpuMoisture.hpp"
#include "ClimateGpuTypes.hpp"
#include "ClimateTypes.hpp"
#include "Declarations.hpp"
#include "GraphBuilder.hpp"
#include "Iteration.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "SequenceBuilder.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>

namespace planet::climate::gpu
{
namespace
{
    constexpr double k_RhoAir = 1.25;
    constexpr double k_RhoWater = 1025.0;
    constexpr double k_EvapCoeffCE = 1.2e-3;
    constexpr double k_RossbySpeedMS = 80.0;
    constexpr double k_DegToRad = std::numbers::pi / 180.0;
    constexpr loom::RunPolicy k_Trigger = loom::RunPolicy::OnTrigger;
    constexpr loom::QueueAffinity k_Queue = loom::QueueAffinity::Graphics;
    constexpr loom::SequenceKey k_MoistureSequence{ "Climate.Moisture" };

    constexpr loom::ResourceKey<loom::Buffer> k_LfpmScratchOuterXKey{ "Climate.Moisture.ScratchOuterX" };

    void DeclarePersistent(loom::GraphBuilder& graph, loom::ResourceKey<loom::Buffer> key, int64_t bytes);
    void ImportBuffer(loom::GraphBuilder& graph, loom::ResourceKey<loom::Buffer> key, int64_t bytes);
}

static_assert(sizeof(LfpmGpuUniforms) == 80u);

LfpmGpuUniforms MakeLfpmGpuUniforms(const SphereMeshFV& mesh,
                                    const GenotypeParams& params,
                                    int32_t month_index,
                                    int32_t partial_count) noexcept
{
    const double lC = std::max(params.CondensationLengthKm, 1.0) * 1000.0;
    const double lF = std::max(params.FalloutLengthKm, 1.0) * 1000.0;
    const double reachKm = params.ContinentalityLengthKm * std::max(params.RainReachScale, 0.01);
    const double lL = std::max(reachKm, params.CondensationLengthKm + 1.0) * 1000.0;
    const double beta0 = (1.0 - lC / lL) * (lL / lF - 1.0);
    const double invArea = 1.0 / mesh.CellAreaM2;
    const double evapPrefactor = params.WaterInventoryScale * (k_RhoAir / k_RhoWater) * k_EvapCoeffCE;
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
            static_cast<float>(params.SurfacePressurePa),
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
        .CellCount = static_cast<uint32_t>(mesh.CellCount),
        .MonthIndex = static_cast<uint32_t>(month_index),
        .PartialCount = static_cast<uint32_t>(partial_count),
        .Flags = params.TidalLock ? k_LfpmFlagTidalLock : 0u,
    };
}

void PackLfpmStaticInputsForGpu(const SphereMeshFV& mesh,
                                const ClimateMask& mask,
                                LfpmStaticMeshInputs& out_inputs)
{
    const int32_t cellCount = mesh.CellCount;
    const size_t n = static_cast<size_t>(cellCount);
    const bool hasLakes = !mask.FloodedLake.empty();

    out_inputs.DirSinLat.resize(n * 4u);
    out_inputs.EastElev.resize(n * 4u);
    out_inputs.NorthMask.resize(n * 4u);
    out_inputs.EdgeNbr.resize(n * 4u);
    out_inputs.EdgeLenM.resize(n * 4u);
    out_inputs.EdgeDistM.resize(n * 4u);
    out_inputs.LapNbr03.resize(n * 4u);
    out_inputs.LapNbr47.resize(n * 4u);
    out_inputs.LapGeom03.resize(n * 4u);
    out_inputs.LapGeom47.resize(n * 4u);

    // Pure AoS marshaling (zero arithmetic; no ALU ops).
    for (int32_t i = 0; i < cellCount; ++i)
    {
        const size_t si = static_cast<size_t>(i);
        const size_t base = si * 4u;
        const uint32_t selfIdx = static_cast<uint32_t>(i);
        const uint32_t oceanBit = (mask.ConnectedOcean[si] != 0u) ? 1u : 0u;
        const uint32_t lakeBit = (hasLakes && mask.FloodedLake[si] != 0u) ? 2u : 0u;

        out_inputs.DirSinLat[base + 0u] = mesh.DirX[si];
        out_inputs.DirSinLat[base + 1u] = mesh.DirY[si];
        out_inputs.DirSinLat[base + 2u] = mesh.DirZ[si];
        out_inputs.DirSinLat[base + 3u] = mesh.SinLat[si];

        out_inputs.EastElev[base + 0u] = mesh.EastX[si];
        out_inputs.EastElev[base + 1u] = mesh.EastY[si];
        out_inputs.EastElev[base + 2u] = mesh.EastZ[si];
        out_inputs.EastElev[base + 3u] = mask.ElevKm[si];

        out_inputs.NorthMask[base + 0u] = mesh.NorthX[si];
        out_inputs.NorthMask[base + 1u] = mesh.NorthY[si];
        out_inputs.NorthMask[base + 2u] = mesh.NorthZ[si];
        out_inputs.NorthMask[base + 3u] = static_cast<float>(oceanBit | lakeBit);

        for (int32_t e = 0; e < 4; ++e)
        {
            const size_t se = static_cast<size_t>(e);
            out_inputs.EdgeNbr[base + se] = static_cast<uint32_t>(mesh.EdgeNbr[se][si]);
            out_inputs.EdgeLenM[base + se] = mesh.EdgeLenM[se][si];
            out_inputs.EdgeDistM[base + se] = mesh.EdgeDistM[se][si];

            const int32_t lnb0 = mesh.LapNbr[se][si];
            const bool valid0 = (lnb0 >= 0 && lnb0 < cellCount);
            out_inputs.LapNbr03[base + se] = valid0 ? static_cast<uint32_t>(lnb0) : selfIdx;
            out_inputs.LapGeom03[base + se] = valid0 ? mesh.LapGeom[se][si] : 0.0f;

            const size_t se4 = static_cast<size_t>(e + 4);
            const int32_t lnb4 = mesh.LapNbr[se4][si];
            const bool valid4 = (lnb4 >= 0 && lnb4 < cellCount);
            out_inputs.LapNbr47[base + se] = valid4 ? static_cast<uint32_t>(lnb4) : selfIdx;
            out_inputs.LapGeom47[base + se] = valid4 ? mesh.LapGeom[se4][si] : 0.0f;
        }
    }
}

void BuildClimateMoisturePassGroups(loom::GraphBuilder& graph,
                                    int32_t cell_count,
                                    int32_t partial_count,
                                    const ClimateBlock2LevelKeys& block2_top,
                                    const ClimateScalarLevelKeys& scalar_top)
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

    graph.AddSequence(k_MoistureSequence, [&](loom::SequenceBuilder& seq)
    {
        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateLfpmGeomGroup);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Moisture.Pass.StormGeom"),
                            k_Trigger,
                            k_Queue,
                            [cell_count](loom::DispatchBuilder& pass)
                            {
                                pass.Shader("ClimateSphere", "LfpmStormGeomCS");
                                pass.Bind("LfpmParams", LfpmUniformsKey);
                                pass.Bind("LfpmDirSinLatIn", LfpmDirSinLatKey);
                                pass.Bind("LfpmEastElevIn", LfpmEastElevKey);
                                pass.Bind("LfpmEdgeNbrIn", LfpmEdgeNbrKey);
                                pass.Bind("LfpmEdgeDistMIn", LfpmEdgeDistMKey);
                                pass.Bind("LfpmStormGeomOut", LfpmStormGeomKey, loom::AccessModifier::WriteOnly);
                                pass.DispatchThreads(cell_count, 1, 1);
                            });
        }

        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateLfpmMonthAssembleGroup);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Moisture.Pass.BaroclinicIndex"),
                            k_Trigger,
                            k_Queue,
                            [cell_count](loom::DispatchBuilder& pass)
                            {
                                pass.Shader("ClimateSphere", "LfpmBaroclinicIndexCS");
                                pass.Bind("LfpmParams", LfpmUniformsKey);
                                pass.Bind("LfpmEastElevIn", LfpmEastElevKey);
                                pass.Bind("LfpmEdgeNbrIn", LfpmEdgeNbrKey);
                                pass.Bind("LfpmEdgeDistMIn", LfpmEdgeDistMKey);
                                pass.Bind("MonthlyTempCIn", MonthlyTempCKey);
                                pass.Bind("LfpmStormGeomIn", LfpmStormGeomKey);
                                pass.Bind("LfpmBaroStateOut", LfpmBaroStateKey, loom::AccessModifier::WriteOnly);
                                pass.DispatchThreads(cell_count, 1, 1);
                            });

            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Moisture.Pass.Assemble"),
                            k_Trigger,
                            k_Queue,
                            [cell_count, block2_top, scalar_top](loom::DispatchBuilder& pass)
                            {
                                (void)scalar_top;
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
                                pass.Bind("MonthlyTempCIn", MonthlyTempCKey);
                                pass.Bind("MonthlyWindEastIn", MonthlyWindEastKey);
                                pass.Bind("MonthlyWindNorthIn", MonthlyWindNorthKey);
                                pass.Bind("LfpmStormGeomIn", LfpmStormGeomKey);
                                pass.Bind("LfpmBaroStateIn", LfpmBaroStateKey);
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
                            });
        }

        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateLfpmMonthPostGroup);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Moisture.Pass.PrecipPost"),
                            k_Trigger,
                            k_Queue,
                            [cell_count](loom::DispatchBuilder& pass)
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
                            });
        }

        {
            loom::PassGroupScope scope = seq.OpenGroup(ClimateLfpmAnnualGroup);
            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Moisture.Pass.AnnualReduce"),
                            k_Trigger,
                            k_Queue,
                            [cell_count](loom::DispatchBuilder& pass)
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
                            });

            seq.AddDispatch(loom::PassKey::FromName(graph, "Climate.Moisture.Pass.StatsReduce"),
                            k_Trigger,
                            k_Queue,
                            [](loom::DispatchBuilder& pass)
                            {
                                pass.Shader("ClimateSphere", "LfpmStatsReduceCS");
                                pass.Bind("LfpmParams", LfpmUniformsKey);
                                pass.Bind("LfpmAnnualPartialIn", LfpmAnnualPartialKey);
                                pass.Bind("LfpmWbPartialIn", LfpmWbPartialKey);
                                pass.Bind("LfpmGlobalStatsOut", LfpmGlobalStatsKey, loom::AccessModifier::WriteOnly);
                                pass.DispatchThreads(256, 1, 1);
                            });
        }
    });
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
