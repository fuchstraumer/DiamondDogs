#pragma once
#ifndef DIAMOND_DOGS_PLANET_LOOM_GRAPH_HPP
#define DIAMOND_DOGS_PLANET_LOOM_GRAPH_HPP

#include "GraphBuilder.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "MantlePlumes.hpp"
#include "PassBuilders.hpp"
#include "PlanetPresets.hpp"
#include "RecordContext.hpp"
#include "ResourceTypes.hpp"
#include "SequenceBuilder.hpp"
#include "ShaderLibrary.host.hpp"
#include "StepState.hpp"
#include "PlanetProjections.hpp"
#include "VideoEncodeLoom.hpp"
#include "utility/Delegate.hpp"
#include <array>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

class ResourceContext;

namespace planet_loom
{
    using PresentMapParamsHost =
        planet_gen_shaders::PresentMapParams<planet_gen_shaders::CookProfile::Spirv,::lodestone::LayoutRule::Std140>;
    using ErodeReliefParamsHost =
        planet_gen_shaders::PlanetLab::ErodeReliefCS::Params<planet_gen_shaders::CookProfile::Spirv>;
    using ApplyErosionParamsHost =
        planet_gen_shaders::PlanetLab::ApplyErosionCS::Params<planet_gen_shaders::CookProfile::Spirv>;
    using JfaStepParamsHost =
        planet_gen_shaders::PlanetLab::JfaStepCS::Params<planet_gen_shaders::CookProfile::Spirv>;
    using JfaCoarseStepParamsHost =
        planet_gen_shaders::PlanetLab::JfaCoarseStepCS::Params<planet_gen_shaders::CookProfile::Spirv>;
    using TelemetryVolumeCutParamsHost =
        planet_gen_shaders::PlanetLab::TelemetryVolumeCutCS::Params<planet_gen_shaders::CookProfile::Spirv>;
    using RenderMapPanelParamsHost =
        planet_gen_shaders::PlanetLab::RenderMapPanelCS::Params<planet_gen_shaders::CookProfile::Spirv>;

    inline constexpr uint32_t k_MaxErosionSubsteps = 8u;
    inline constexpr uint32_t k_MaxJfaSteps = 12u;
    inline constexpr int32_t k_MaxRecordPanels = 3;
    inline constexpr int32_t k_MaxRecordStreams = 6;
    inline constexpr int32_t k_MaxRecordConversions = k_MaxRecordStreams * k_MaxRecordPanels;

    /** Returns how many erosion substep pairs RegisterPlanetGraph records for a HEALPix order. */
    [[nodiscard]] uint32_t ErosionSubstepSlotsForOrder(uint32_t order) noexcept;

    /**
     * Lowest HEALPix order that uses the coarse-to-fine JFA (coarse order - 2, then JfaTailCS). The tail's 8-pixel
     * halo needs sideLength > 23.
     */
    inline constexpr uint32_t k_MinJfaTailOrder = 5u;

    /**
     * Returns true when RegisterPlanetGraph runs the coarse-to-fine JFA: JfaCoarseSeedCS, JfaCoarseStepCS at
     * order - 2, then JfaTailCS (upsample + steps 4, 2, 1, 1). False: flat JfaStepCS at full resolution.
     */
    [[nodiscard]] bool JfaUsesFusedTail(uint32_t order) noexcept;

    /**
     * Returns how many JFA step dispatches RegisterPlanetGraph records for a HEALPix order: coarse steps
     * coarseSide/2 .. 1 plus a trailing 1 when the coarse-to-fine path runs, else flat steps sideLength/2 .. 1
     * plus a trailing 1 (JFA+1).
     */
    [[nodiscard]] uint32_t JfaStepCountForOrder(uint32_t order) noexcept;

    struct PlanetRecordGraphConfig
    {
        bool Enabled{ false };
        bool Stacked{ true };
        int32_t StreamCount{ 0 };
        int32_t CodedWidth{ 0 };
        int32_t CodedHeight{ 0 };
        int32_t MainWidth{ 0 };
        int32_t MainHeight{ 0 };
        int32_t PolarSize{ 0 };
    };

    struct RenderMapView
    {
        uint32_t Mode{ 0u };
        RenderProjection Projection{ RenderProjection::Equirectangular };
        float CenterLonDeg{ 0.0f };
        float CenterLatDeg{ 0.0f };
        float CropMinU{ 0.0f };
        float CropMinV{ 0.0f };
        float CropMaxU{ 1.0f };
        float CropMaxV{ 1.0f };
    };

    struct PlanetGraphConfig
    {
        uint32_t HealpixOrder{ 7u };
        uint32_t PlateCount{ 20u };
        uint32_t MapWidth{ 1024u };
        uint32_t MapHeight{ 512u };
        bool UseByteCrustFlags{ true };
        uint32_t SubgroupCap{ 1u };
        bool RenderOnTrigger{ false };
        bool InteractiveControl{ false };
        bool LiveMode{ false };
        bool EnableCapturePass{ false };
        bool EnableTelemetry{ false };
        bool SparseTilePool{ true };
        bool EnableStateDump{ false };
        bool EnableFrontSnapshot{ false };
        PlanetRecordGraphConfig Record{};
    };

    // Imported uniform buffers (Globals ParameterBlock: PlanetConfig + StepFrame -> Set 1)
    inline constexpr loom::ResourceKey<loom::Buffer> PlanetConfig{ "Planet.PlanetConfig" };
    inline constexpr loom::ResourceKey<loom::Buffer> StepFrame{ "Planet.StepFrame" };
    inline constexpr loom::ResourceKey<loom::Buffer> PlumeConstants{ "Planet.PlumeConstants" };
    inline constexpr loom::ResourceKey<loom::Buffer> RenderMapConstants{ "Planet.RenderMapConstants" };
    inline constexpr loom::ResourceKey<loom::Buffer> PresentConstants{ "Planet.PresentConstants" };

    // Imported persistent simulation state buffers
    inline constexpr loom::ResourceKey<loom::Buffer> CrustFlags{ "Planet.CrustFlags" };
    inline constexpr loom::ResourceKey<loom::Buffer> CrustState{ "Planet.CrustState" };
    inline constexpr loom::ResourceKey<loom::Buffer> PlateMotion{ "Planet.PlateMotion" };
    inline constexpr loom::ResourceKey<loom::Buffer> PlateRift{ "Planet.PlateRift" };
    inline constexpr loom::ResourceKey<loom::Buffer> PlateCapSpread{ "Planet.PlateCapSpread" };
    inline constexpr loom::ResourceKey<loom::Buffer> PreviousPlate{ "Planet.PreviousPlate" };

    // Declared persistent counter buffers (zeroed once before frame 0, cleared every step by ClearStepCountersCS)
    inline constexpr loom::ResourceKey<loom::Buffer> PairStats{ "Planet.PairStats" };
    inline constexpr loom::ResourceKey<loom::Buffer> DockCooldown{ "Planet.DockCooldown" };
    inline constexpr loom::ResourceKey<loom::Buffer> PlateStats{ "Planet.PlateStats" };
    inline constexpr loom::ResourceKey<loom::Buffer> PlateSlabMemory{ "Planet.PlateSlabMemory" };
    // Track M1a global QP solver and volume-conserving suture blunting buffers
    inline constexpr loom::ResourceKey<loom::Buffer> QpWorkspace{ "Planet.QpWorkspace" };
    inline constexpr loom::ResourceKey<loom::Buffer> QpWarmState{ "Planet.QpWarmState" };
    inline constexpr loom::ResourceKey<loom::Buffer> SutureVolumeBank{ "Planet.SutureVolumeBank" };
    inline constexpr uint32_t k_QpWorkspaceWordCount = 39168u;
    inline constexpr uint32_t k_QpWarmStateWordCount = 2052u;
    inline constexpr uint32_t k_SutureVolumeBankWordCount = 1536u;

    // Declared scratch (headless) / persistent-in-live-mode buffers
    inline constexpr loom::ResourceKey<loom::Buffer> Owners{ "Planet.Owners" };
    inline constexpr loom::ResourceKey<loom::Buffer> FrontData{ "Planet.FrontData" };
    inline constexpr loom::ResourceKey<loom::Buffer> CollisionState{ "Planet.CollisionState" };
    inline constexpr loom::ResourceKey<loom::Buffer> CollideDispatch{ "Planet.CollideDispatch" };
    inline constexpr loom::ResourceKey<loom::Buffer> BkeState{ "Planet.BkeState" };
    inline constexpr loom::ResourceKey<loom::Buffer> SuturePoints{ "Planet.SuturePoints" };
    inline constexpr loom::ResourceKey<loom::Buffer> SutureDistance{ "Planet.SutureDistance" };
    inline constexpr loom::ResourceKey<loom::Buffer> GapSource{ "Planet.GapSource" };
    inline constexpr loom::ResourceKey<loom::Buffer> BoundaryClass{ "Planet.BoundaryClass" };
    inline constexpr loom::ResourceKey<loom::Buffer> BoundaryClassRaw{ "Planet.BoundaryClassRaw" };
    // Edge chains (EdgeChains.slang): the per-step union-find work, and the slot per point, scratch and slot state
    // that persist across steps
    inline constexpr loom::ResourceKey<loom::Buffer> EdgeChainWork{ "Planet.EdgeChainWork" };
    inline constexpr loom::ResourceKey<loom::Buffer> EdgeChainSlot{ "Planet.EdgeChainSlot" };
    inline constexpr loom::ResourceKey<loom::Buffer> EdgeChainScratch{ "Planet.EdgeChainScratch" };
    inline constexpr loom::ResourceKey<loom::Buffer> EdgeChainState{ "Planet.EdgeChainState" };
    inline constexpr loom::ResourceKey<loom::Buffer> EdgeChainBoundaryCells{ "Planet.EdgeChainBoundaryCells" };
    inline constexpr loom::ResourceKey<loom::Buffer> EdgeChainDispatch{ "Planet.EdgeChainDispatch" };
    inline constexpr loom::ResourceKey<loom::Buffer> ShardCells{ "Planet.ShardCells" };
    inline constexpr loom::ResourceKey<loom::Buffer> ShardState{ "Planet.ShardState" };
    inline constexpr loom::ResourceKey<loom::Buffer> ShardDispatch{ "Planet.ShardDispatch" };
    inline constexpr loom::ResourceKey<loom::Buffer> LiveGroupCounts{ "Planet.LiveGroupCounts" };
    inline constexpr loom::ResourceKey<loom::Buffer> LiveDispatch{ "Planet.LiveDispatch" };
    inline constexpr loom::ResourceKey<loom::Buffer> LiveCell{ "Planet.LiveCell" };
    inline constexpr loom::ResourceKey<loom::Buffer> PlateFrontPointOffset{ "Planet.PlateFrontPointOffset" };
    inline constexpr loom::ResourceKey<loom::Buffer> FrontTileDispatch{ "Planet.FrontTileDispatch" };
    inline constexpr loom::ResourceKey<loom::Buffer> FrontPoints{ "Planet.FrontPoints" };
    inline constexpr loom::ResourceKey<loom::Buffer> FrontTileCaps{ "Planet.FrontTileCaps" };
    // Ping-pong pairs (DeclarePingPong): "Planet.FrontJfa.0" and ".1", "Planet.CoarseJfa.0" and ".1"
    inline constexpr loom::ResourceKey<loom::Buffer> FrontJfa{ "Planet.FrontJfa" };
    inline constexpr loom::ResourceKey<loom::Buffer> PositionOct{ "Planet.PositionOct" };
    inline constexpr loom::ResourceKey<loom::Buffer> CoarseJfa{ "Planet.CoarseJfa" };
    inline constexpr loom::ResourceKey<loom::Buffer> JfaTileFlags{ "Planet.JfaTileFlags" };
    inline constexpr loom::ResourceKey<loom::Buffer> FrontTypes{ "Planet.FrontTypes" };
    inline constexpr loom::ResourceKey<loom::Buffer> CellFronts{ "Planet.CellFronts" };
    inline constexpr loom::ResourceKey<loom::Buffer> RiftJob{ "Planet.RiftJob" };
    inline constexpr loom::ResourceKey<loom::Buffer> ErodedRelief{ "Planet.ErodedRelief" };

    // Optional GPU telemetry and native 1D HEALPix state dump buffers
    inline constexpr loom::ResourceKey<loom::Buffer> TelemetryCounters{ "Planet.TelemetryCounters" };
    inline constexpr loom::ResourceKey<loom::Buffer> TelemetryCellSnap{ "Planet.TelemetryCellSnap" };
    inline constexpr loom::ResourceKey<loom::Buffer> TelemetryTilePrev{ "Planet.TelemetryTilePrev" };
    // Crust thickness (m) and continental bit of each pool cell at the last volume cut (Telemetry.slang)
    inline constexpr loom::ResourceKey<loom::Buffer> TelemetryVolumeSnap{ "Planet.TelemetryVolumeSnap" };
    // Cells in one 16x16 tile; TelemetryTilePrev holds one word for each (plate, 16x16 tile)
    inline constexpr uint32_t k_TelemetryTileCells16 = 256u;
    inline constexpr loom::ResourceKey<loom::Buffer> HealpixStateDump{ "Planet.HealpixStateDump" };
    inline constexpr uint32_t k_TelemetryCounterWordCount = 288u;

    // The lines of the crust volume ledger, in step order. Each line holds the crust changes since the cut before it.
    inline constexpr uint32_t k_VolumeLedgerLineCount = 10u;
    inline constexpr std::array<std::string_view, k_VolumeLedgerLineCount> k_VolumeLedgerLines
    {
        "between_steps",
        "spreading",
        "subduction",
        "collision",
        "shards",
        "uplift",
        "plumes",
        "erosion",
        "rift",
        "tiles",
    };
    inline constexpr uint32_t k_HealpixDumpWordsPerCell = 6u;

    // The header of a .pghp file (the state dump): 64 bytes, then k_HealpixDumpWordsPerCell words per world cell.
    struct HealpixDumpHeader
    {
        char Magic[4]{ 'P', 'G', 'H', 'P' };
        uint32_t Version{ 1u };
        uint32_t HealpixOrder{ 0u };
        uint32_t PointCount{ 0u };
        uint32_t PlateSlotCount{ 0u };
        int32_t Step{ 0 };
        float TimeMy{ 0.0f };
        uint32_t RecordStrideBytes{ 24u };
        uint32_t ActivePlateCount{ 0u };
        uint32_t Flags{ 0u };
        uint32_t Reserved[6]{};
    };
    static_assert(sizeof(HealpixDumpHeader) == 64u);

    // Diagnostics for the old-ocean study (Bindings.slang). The sim never reads them. The counts match the shader.
    // Layout: P * k_DiagCellLossWords per-plate loss words, followed by PointCount per-point young-under-young kill words.
    inline constexpr loom::ResourceKey<loom::Buffer> DiagKillStats{ "Planet.DiagKillStats" };
    inline constexpr loom::ResourceKey<loom::Buffer> DiagPlateForces{ "Planet.DiagPlateForces" };
    inline constexpr uint32_t k_DiagKillAgeBins = 32u;
    inline constexpr float k_DiagKillAgeBinMy = 10.0f;
    // after the age bins: shard retired, shard absorbed, collision terrane, collision ocean
    inline constexpr std::array<std::string_view, 4> k_DiagLossCauses{ "shard_retired", "shard_absorbed",
                                                                       "collision_terrane", "collision_ocean" };
    // then age-binned blocks of the trench kills: under a continent, by the buried rule, and (for ocean younger than
    // 30 My under ocean) binned by the age of the ocean on top
    inline constexpr std::array<std::string_view, 3> k_DiagKillSplits{ "cont", "buried", "youngtop" };
    // then the kills by boundary class at the kill point, young (< 30 My) then older
    inline constexpr std::array<std::string_view, 8> k_DiagKillClasses{ "young_none", "young_closing", "young_spreading",
                                                                        "young_transform", "old_none", "old_closing",
                                                                        "old_spreading", "old_transform" };
    // then two closing-speed histograms of 5 km/My bins (the last bin: no boundary normal): young under young, other
    inline constexpr uint32_t k_DiagClosingBins = 18u;
    inline constexpr float k_DiagClosingBinKmMy = 5.0f;
    inline constexpr std::array<std::string_view, 2> k_DiagClosingSplits{ "closing_yy", "closing_other" };
    inline constexpr uint32_t k_DiagCellLossWords = k_DiagKillAgeBins + static_cast<uint32_t>(k_DiagLossCauses.size()) +
                                                    k_DiagKillAgeBins * static_cast<uint32_t>(k_DiagKillSplits.size()) +
                                                    static_cast<uint32_t>(k_DiagKillClasses.size()) +
                                                    k_DiagClosingBins * static_cast<uint32_t>(k_DiagClosingSplits.size());
    inline constexpr uint32_t k_DiagPlateForceRows = 4u;

    inline constexpr loom::ResourceKey<loom::Buffer> TilePageTable{ "Planet.TilePageTable" };
    inline constexpr loom::ResourceKey<loom::Buffer> TileAllocator{ "Planet.TileAllocator" };
    inline constexpr uint32_t k_TileCells = 64u;
    inline constexpr uint32_t k_TileAllocatorWords = 4u;

    namespace telemetry_slots
    {
        inline constexpr uint32_t k_StepsObserved = 0u;
        inline constexpr uint32_t k_CollisionsTriggered = 1u;
        inline constexpr uint32_t k_TerraneCellsTransferred = 2u;
        inline constexpr uint32_t k_OceanCellsBorn = 3u;
        inline constexpr uint32_t k_SubductionOverlapPoints = 4u;
        inline constexpr uint32_t k_UpliftOceanToContFlips = 5u;
        inline constexpr uint32_t k_UpliftVolcanicToContFlips = 6u;
        inline constexpr uint32_t k_UpliftVolcanicOverwritten = 7u;
        inline constexpr uint32_t k_PlumeOceanToContFlips = 8u;
        inline constexpr uint32_t k_PlumeVolcanicCellsActive = 9u;
        inline constexpr uint32_t k_RiftsCompleted = 10u;
        inline constexpr uint32_t k_RiftsBlockedNoFreeSlot = 11u;
        inline constexpr uint32_t k_RiftsBlockedNotWarm = 12u;
        inline constexpr uint32_t k_RiftsBlockedTooSmall = 13u;
        inline constexpr uint32_t k_RiftsBlockedPickFailed = 14u;
        inline constexpr uint32_t k_CollapseCellsActive = 15u;
        inline constexpr uint32_t k_SnapOverflowCells = 16u;

        inline constexpr uint32_t k_UpliftHeightAddedMetersLo = 18u;
        inline constexpr uint32_t k_UpliftHeightAddedMetersHi = 19u;
        inline constexpr uint32_t k_UpliftLinearErosionMetersLo = 20u;
        inline constexpr uint32_t k_UpliftLinearErosionMetersHi = 21u;
        inline constexpr uint32_t k_PlumeHeightAddedMetersLo = 22u;
        inline constexpr uint32_t k_PlumeHeightAddedMetersHi = 23u;
        inline constexpr uint32_t k_PlumeOceanicErosionMetersLo = 24u;
        inline constexpr uint32_t k_PlumeOceanicErosionMetersHi = 25u;
        inline constexpr uint32_t k_ErosionDiffusionAddedMetersLo = 26u;
        inline constexpr uint32_t k_ErosionDiffusionAddedMetersHi = 27u;
        inline constexpr uint32_t k_ErosionRemovedMetersLo = 28u;
        inline constexpr uint32_t k_ErosionRemovedMetersHi = 29u;

        inline constexpr uint32_t k_PlateFrameLiveCells = 32u;
        inline constexpr uint32_t k_WorldCells = 33u;
        inline constexpr uint32_t k_ContinentalCells = 34u;
        inline constexpr uint32_t k_OceanicCells = 35u;
        inline constexpr uint32_t k_VolcanicOceanicCells = 36u;
        inline constexpr uint32_t k_AndeanCells = 37u;
        inline constexpr uint32_t k_HimalayanCells = 38u;
        inline constexpr uint32_t k_IslandArcCells = 39u;
        inline constexpr uint32_t k_SubductionFrontCells = 40u;
        inline constexpr uint32_t k_CollisionFrontCells = 41u;
        inline constexpr uint32_t k_YoungOceanCellsUnder5My = 42u;
        inline constexpr uint32_t k_OceanAgeSumTenthsMy = 43u;
        inline constexpr uint32_t k_LandBelow05KmCells = 44u;
        inline constexpr uint32_t k_LandAbove5KmCells = 45u;
        inline constexpr uint32_t k_ReliefMaxMm = 46u;
        inline constexpr uint32_t k_LastStepCollisionFired = 47u;
        inline constexpr uint32_t k_LastStepRiftOutcome = 48u;
        inline constexpr uint32_t k_OceanAgeSumTenthsMyHi = 49u;

        // Sparse tile sizing: occupied 4x4, 8x8, 16x16 tiles, then tiles new since the step before (6 words each)
        inline constexpr uint32_t k_TileLatestBase = 50u;
        inline constexpr uint32_t k_TileSlotCount = 6u;
        inline constexpr uint32_t k_TilePeakBase = 144u;
        inline constexpr uint32_t k_PeakPlateFrameLiveCells = 150u;

        // the collision or dock job of the last step (Collide.slang); plate A is 0xFFFFFFFF when no job ran
        inline constexpr uint32_t k_LastJobPlateA = 151u;
        inline constexpr uint32_t k_LastJobPlateB = 152u;
        inline constexpr uint32_t k_LastJobSeededA = 153u;
        inline constexpr uint32_t k_LastJobSeededB = 154u;
        inline constexpr uint32_t k_LastJobSourceCells = 155u;

        inline constexpr uint32_t k_PlateCellCountBase = 64u;
        inline constexpr uint32_t k_PlateContCountBase = 96u;
        inline constexpr uint32_t k_ReliefHistBase = 128u;
        inline constexpr uint32_t k_ReliefHistBins = 16u;

        // The volume ledger: per line, 4 sums of 2 words (oceanic added, oceanic removed, continental added,
        // continental removed), then the latest totals (oceanic, continental). Units: meters of thickness per cell.
        inline constexpr uint32_t k_VolumeLineBase = 160u;
        inline constexpr uint32_t k_VolumeWordsPerLine = 8u;
        inline constexpr uint32_t k_VolumeOceanTotalLo = 240u;
        inline constexpr uint32_t k_VolumeOceanTotalHi = 241u;
        inline constexpr uint32_t k_VolumeContTotalLo = 242u;
        inline constexpr uint32_t k_VolumeContTotalHi = 243u;
        inline constexpr uint32_t k_VolumeOceanInitialLo = 244u;
        inline constexpr uint32_t k_VolumeOceanInitialHi = 245u;
        inline constexpr uint32_t k_VolumeContInitialLo = 246u;
        inline constexpr uint32_t k_VolumeContInitialHi = 247u;

        // Edge chains (TelemetryEdgeChainsCS): latest step, then cumulative
        inline constexpr uint32_t k_ChainsListed = 248u;
        inline constexpr uint32_t k_ChainsSlotted = 249u;
        inline constexpr uint32_t k_ChainRootOverflow = 250u;
        inline constexpr uint32_t k_ChainSlotOverflow = 251u;
        inline constexpr uint32_t k_ChainBirths = 252u;
        inline constexpr uint32_t k_ChainDeaths = 253u;
        inline constexpr uint32_t k_ChainSplits = 254u;
        inline constexpr uint32_t k_ChainKindChanges = 255u;

        // M1 invariant counters (I1 non-opening new ocean + ClassifyGap fallbacks; I4 partial transfers; I2 cont cell ledger)
        inline constexpr uint32_t k_InvI1NewOceanTotal = 256u;
        inline constexpr uint32_t k_InvI1NonOpeningNewOcean = 257u;
        inline constexpr uint32_t k_InvI1ClosingFallback = 258u;
        inline constexpr uint32_t k_InvI1TransformFallback = 259u;
        inline constexpr uint32_t k_InvI1ClosingCopy = 260u;
        inline constexpr uint32_t k_InvI1KeepExisting = 261u;
        inline constexpr uint32_t k_InvI4TerraneClearedCells = 262u;
        inline constexpr uint32_t k_InvI4ShardPartialCells = 263u;
        inline constexpr uint32_t k_VolumeContCellsBase = 264u;
    }

    // Output map image, sampler, and swapchain frame target
    inline constexpr loom::ResourceKey<loom::Image> MapOutput{ "Planet.MapOutput" };
    inline constexpr loom::ResourceKey<loom::Sampler> MapSampler{ "Planet.MapSampler" };
    inline constexpr loom::FrameTargetKey Screen{ "Planet.Screen" };

    // GPU video-encode scratch panels and imported NV12 targets (declared only when Record.Enabled is true).
    // Panel keys are indexed by stream * k_MaxRecordPanels + panel.
    inline constexpr std::array<loom::ResourceKey<loom::Image>, k_MaxRecordStreams> RecordNv12
    {
        loom::ResourceKey<loom::Image>{ "Planet.Record.Nv12#0" },
        loom::ResourceKey<loom::Image>{ "Planet.Record.Nv12#1" },
        loom::ResourceKey<loom::Image>{ "Planet.Record.Nv12#2" },
        loom::ResourceKey<loom::Image>{ "Planet.Record.Nv12#3" },
        loom::ResourceKey<loom::Image>{ "Planet.Record.Nv12#4" },
        loom::ResourceKey<loom::Image>{ "Planet.Record.Nv12#5" },
    };
    inline constexpr std::array<loom::ResourceKey<loom::Image>, k_MaxRecordStreams> RecordLuma
    {
        loom::ResourceKey<loom::Image>{ "Planet.Record.Luma#0" },
        loom::ResourceKey<loom::Image>{ "Planet.Record.Luma#1" },
        loom::ResourceKey<loom::Image>{ "Planet.Record.Luma#2" },
        loom::ResourceKey<loom::Image>{ "Planet.Record.Luma#3" },
        loom::ResourceKey<loom::Image>{ "Planet.Record.Luma#4" },
        loom::ResourceKey<loom::Image>{ "Planet.Record.Luma#5" },
    };
    inline constexpr std::array<loom::ResourceKey<loom::Image>, k_MaxRecordStreams> RecordChroma
    {
        loom::ResourceKey<loom::Image>{ "Planet.Record.Chroma#0" },
        loom::ResourceKey<loom::Image>{ "Planet.Record.Chroma#1" },
        loom::ResourceKey<loom::Image>{ "Planet.Record.Chroma#2" },
        loom::ResourceKey<loom::Image>{ "Planet.Record.Chroma#3" },
        loom::ResourceKey<loom::Image>{ "Planet.Record.Chroma#4" },
        loom::ResourceKey<loom::Image>{ "Planet.Record.Chroma#5" },
    };
    inline constexpr std::array<loom::ResourceKey<loom::Image>, k_MaxRecordConversions> RecordPanelImages
    {
        loom::ResourceKey<loom::Image>{ "Planet.Record.Panel0#0" }, loom::ResourceKey<loom::Image>{ "Planet.Record.Panel1#0" }, loom::ResourceKey<loom::Image>{ "Planet.Record.Panel2#0" },
        loom::ResourceKey<loom::Image>{ "Planet.Record.Panel0#1" }, loom::ResourceKey<loom::Image>{ "Planet.Record.Panel1#1" }, loom::ResourceKey<loom::Image>{ "Planet.Record.Panel2#1" },
        loom::ResourceKey<loom::Image>{ "Planet.Record.Panel0#2" }, loom::ResourceKey<loom::Image>{ "Planet.Record.Panel1#2" }, loom::ResourceKey<loom::Image>{ "Planet.Record.Panel2#2" },
        loom::ResourceKey<loom::Image>{ "Planet.Record.Panel0#3" }, loom::ResourceKey<loom::Image>{ "Planet.Record.Panel1#3" }, loom::ResourceKey<loom::Image>{ "Planet.Record.Panel2#3" },
        loom::ResourceKey<loom::Image>{ "Planet.Record.Panel0#4" }, loom::ResourceKey<loom::Image>{ "Planet.Record.Panel1#4" }, loom::ResourceKey<loom::Image>{ "Planet.Record.Panel2#4" },
        loom::ResourceKey<loom::Image>{ "Planet.Record.Panel0#5" }, loom::ResourceKey<loom::Image>{ "Planet.Record.Panel1#5" }, loom::ResourceKey<loom::Image>{ "Planet.Record.Panel2#5" },
    };
    inline constexpr std::array<loom::PassKey, k_MaxRecordConversions> RecordPanelPasses
    {
        loom::PassKey{ "Planet.Record.RenderPanel0#0" }, loom::PassKey{ "Planet.Record.RenderPanel1#0" }, loom::PassKey{ "Planet.Record.RenderPanel2#0" },
        loom::PassKey{ "Planet.Record.RenderPanel0#1" }, loom::PassKey{ "Planet.Record.RenderPanel1#1" }, loom::PassKey{ "Planet.Record.RenderPanel2#1" },
        loom::PassKey{ "Planet.Record.RenderPanel0#2" }, loom::PassKey{ "Planet.Record.RenderPanel1#2" }, loom::PassKey{ "Planet.Record.RenderPanel2#2" },
        loom::PassKey{ "Planet.Record.RenderPanel0#3" }, loom::PassKey{ "Planet.Record.RenderPanel1#3" }, loom::PassKey{ "Planet.Record.RenderPanel2#3" },
        loom::PassKey{ "Planet.Record.RenderPanel0#4" }, loom::PassKey{ "Planet.Record.RenderPanel1#4" }, loom::PassKey{ "Planet.Record.RenderPanel2#4" },
        loom::PassKey{ "Planet.Record.RenderPanel0#5" }, loom::PassKey{ "Planet.Record.RenderPanel1#5" }, loom::PassKey{ "Planet.Record.RenderPanel2#5" },
    };
    inline constexpr std::array<loom::ParamsKey<RenderMapPanelParamsHost>, k_MaxRecordConversions> RecordPanelParams
    {
        loom::ParamsKey<RenderMapPanelParamsHost>{ "Planet.Record.PanelParams0#0" }, loom::ParamsKey<RenderMapPanelParamsHost>{ "Planet.Record.PanelParams1#0" }, loom::ParamsKey<RenderMapPanelParamsHost>{ "Planet.Record.PanelParams2#0" },
        loom::ParamsKey<RenderMapPanelParamsHost>{ "Planet.Record.PanelParams0#1" }, loom::ParamsKey<RenderMapPanelParamsHost>{ "Planet.Record.PanelParams1#1" }, loom::ParamsKey<RenderMapPanelParamsHost>{ "Planet.Record.PanelParams2#1" },
        loom::ParamsKey<RenderMapPanelParamsHost>{ "Planet.Record.PanelParams0#2" }, loom::ParamsKey<RenderMapPanelParamsHost>{ "Planet.Record.PanelParams1#2" }, loom::ParamsKey<RenderMapPanelParamsHost>{ "Planet.Record.PanelParams2#2" },
        loom::ParamsKey<RenderMapPanelParamsHost>{ "Planet.Record.PanelParams0#3" }, loom::ParamsKey<RenderMapPanelParamsHost>{ "Planet.Record.PanelParams1#3" }, loom::ParamsKey<RenderMapPanelParamsHost>{ "Planet.Record.PanelParams2#3" },
        loom::ParamsKey<RenderMapPanelParamsHost>{ "Planet.Record.PanelParams0#4" }, loom::ParamsKey<RenderMapPanelParamsHost>{ "Planet.Record.PanelParams1#4" }, loom::ParamsKey<RenderMapPanelParamsHost>{ "Planet.Record.PanelParams2#4" },
        loom::ParamsKey<RenderMapPanelParamsHost>{ "Planet.Record.PanelParams0#5" }, loom::ParamsKey<RenderMapPanelParamsHost>{ "Planet.Record.PanelParams1#5" }, loom::ParamsKey<RenderMapPanelParamsHost>{ "Planet.Record.PanelParams2#5" },
    };
    inline constexpr std::array<loom::PassKey, k_MaxRecordConversions> RecordConvertPasses
    {
        loom::PassKey{ "Planet.Record.Convert0#0" }, loom::PassKey{ "Planet.Record.Convert1#0" }, loom::PassKey{ "Planet.Record.Convert2#0" },
        loom::PassKey{ "Planet.Record.Convert0#1" }, loom::PassKey{ "Planet.Record.Convert1#1" }, loom::PassKey{ "Planet.Record.Convert2#1" },
        loom::PassKey{ "Planet.Record.Convert0#2" }, loom::PassKey{ "Planet.Record.Convert1#2" }, loom::PassKey{ "Planet.Record.Convert2#2" },
        loom::PassKey{ "Planet.Record.Convert0#3" }, loom::PassKey{ "Planet.Record.Convert1#3" }, loom::PassKey{ "Planet.Record.Convert2#3" },
        loom::PassKey{ "Planet.Record.Convert0#4" }, loom::PassKey{ "Planet.Record.Convert1#4" }, loom::PassKey{ "Planet.Record.Convert2#4" },
        loom::PassKey{ "Planet.Record.Convert0#5" }, loom::PassKey{ "Planet.Record.Convert1#5" }, loom::PassKey{ "Planet.Record.Convert2#5" },
    };
    inline constexpr std::array<loom::ParamsKey<video::Nv12ConversionParams>, k_MaxRecordConversions> RecordConvertParams
    {
        loom::ParamsKey<video::Nv12ConversionParams>{ "Planet.Record.ConvertParams0#0" }, loom::ParamsKey<video::Nv12ConversionParams>{ "Planet.Record.ConvertParams1#0" }, loom::ParamsKey<video::Nv12ConversionParams>{ "Planet.Record.ConvertParams2#0" },
        loom::ParamsKey<video::Nv12ConversionParams>{ "Planet.Record.ConvertParams0#1" }, loom::ParamsKey<video::Nv12ConversionParams>{ "Planet.Record.ConvertParams1#1" }, loom::ParamsKey<video::Nv12ConversionParams>{ "Planet.Record.ConvertParams2#1" },
        loom::ParamsKey<video::Nv12ConversionParams>{ "Planet.Record.ConvertParams0#2" }, loom::ParamsKey<video::Nv12ConversionParams>{ "Planet.Record.ConvertParams1#2" }, loom::ParamsKey<video::Nv12ConversionParams>{ "Planet.Record.ConvertParams2#2" },
        loom::ParamsKey<video::Nv12ConversionParams>{ "Planet.Record.ConvertParams0#3" }, loom::ParamsKey<video::Nv12ConversionParams>{ "Planet.Record.ConvertParams1#3" }, loom::ParamsKey<video::Nv12ConversionParams>{ "Planet.Record.ConvertParams2#3" },
        loom::ParamsKey<video::Nv12ConversionParams>{ "Planet.Record.ConvertParams0#4" }, loom::ParamsKey<video::Nv12ConversionParams>{ "Planet.Record.ConvertParams1#4" }, loom::ParamsKey<video::Nv12ConversionParams>{ "Planet.Record.ConvertParams2#4" },
        loom::ParamsKey<video::Nv12ConversionParams>{ "Planet.Record.ConvertParams0#5" }, loom::ParamsKey<video::Nv12ConversionParams>{ "Planet.Record.ConvertParams1#5" }, loom::ParamsKey<video::Nv12ConversionParams>{ "Planet.Record.ConvertParams2#5" },
    };
    inline constexpr std::array<loom::AnchorKey, k_MaxRecordConversions> RecordConvertedAnchors
    {
        loom::AnchorKey{ "Planet.Record.Converted0#0" }, loom::AnchorKey{ "Planet.Record.Converted1#0" }, loom::AnchorKey{ "Planet.Record.Converted2#0" },
        loom::AnchorKey{ "Planet.Record.Converted0#1" }, loom::AnchorKey{ "Planet.Record.Converted1#1" }, loom::AnchorKey{ "Planet.Record.Converted2#1" },
        loom::AnchorKey{ "Planet.Record.Converted0#2" }, loom::AnchorKey{ "Planet.Record.Converted1#2" }, loom::AnchorKey{ "Planet.Record.Converted2#2" },
        loom::AnchorKey{ "Planet.Record.Converted0#3" }, loom::AnchorKey{ "Planet.Record.Converted1#3" }, loom::AnchorKey{ "Planet.Record.Converted2#3" },
        loom::AnchorKey{ "Planet.Record.Converted0#4" }, loom::AnchorKey{ "Planet.Record.Converted1#4" }, loom::AnchorKey{ "Planet.Record.Converted2#4" },
        loom::AnchorKey{ "Planet.Record.Converted0#5" }, loom::AnchorKey{ "Planet.Record.Converted1#5" }, loom::AnchorKey{ "Planet.Record.Converted2#5" },
    };

    // Sequence and passes
    inline constexpr loom::SequenceKey StepSequence{ "Planet.StepSequence" };
    // Trigger sets. Simulation: OwnersCS .. ClearStepCountersCS, with the telemetry passes when they are compiled.
    // InitialView: the init passes and OwnersCS, for the step-0 view. RecordPanels: every RenderMapPanelCS pass.
    inline constexpr loom::PassGroupKey SimulationGroup{ "Planet.Group.Simulation" };
    inline constexpr loom::PassGroupKey InitialViewGroup{ "Planet.Group.InitialView" };
    inline constexpr loom::PassGroupKey RecordPanelGroup{ "Planet.Group.RecordPanels" };
    inline constexpr loom::PassKey InitZeroCountersPass{ "Planet.InitZeroCounters" };
    inline constexpr loom::PassKey InitTilePoolPass{ "Planet.Pass.InitTilePool" };
    inline constexpr loom::PassKey ReleaseEmptyTilesPass{ "Planet.Pass.ReleaseEmptyTiles" };
    inline constexpr loom::PassKey BuildPositionOctPass{ "Planet.Pass.BuildPositionOct" };
    inline constexpr loom::PassKey OwnersPass{ "Planet.Pass.Owners" };
    inline constexpr loom::PassKey RenderMapPass{ "Planet.RenderMap" };
    inline constexpr loom::PassKey DumpHealpixStatePass{ "Planet.DumpHealpixState" };

    // The same dump, placed inside the step right after a pass that kills, creates or reassigns cells. A stage dump
    // runs one simulation step and captures the state at that point of it. Note: stages before RemoveSubductedCS
    // (after_swap_to_majority, after_fill_gaps) capture FrontData from step N-1; after_remove_subducted and later
    // capture step N's fronts.
    inline constexpr loom::PassKey DumpAfterSwapToMajorityPass{ "Planet.DumpHealpixState.AfterSwapToMajority" };
    inline constexpr loom::PassKey DumpAfterFillGapsPass{ "Planet.DumpHealpixState.AfterFillGaps" };
    inline constexpr loom::PassKey DumpAfterRemoveSubductedPass{ "Planet.DumpHealpixState.AfterRemoveSubducted" };
    inline constexpr loom::PassKey DumpAfterCollisionPass{ "Planet.DumpHealpixState.AfterCollision" };
    inline constexpr loom::PassKey DumpAfterErosionPass{ "Planet.DumpHealpixState.AfterErosion" };
    inline constexpr loom::PassKey DumpAfterRiftPass{ "Planet.DumpHealpixState.AfterRift" };

    struct DumpStage
    {
        std::string_view Name;
        loom::PassKey Pass;
    };

    inline constexpr std::array<DumpStage, 6> DumpStages
    {
        DumpStage{ "after_swap_to_majority", DumpAfterSwapToMajorityPass },
        DumpStage{ "after_fill_gaps", DumpAfterFillGapsPass },
        DumpStage{ "after_remove_subducted", DumpAfterRemoveSubductedPass },
        DumpStage{ "after_collision", DumpAfterCollisionPass },
        DumpStage{ "after_erosion", DumpAfterErosionPass },
        DumpStage{ "after_rift", DumpAfterRiftPass },
    };

    inline constexpr loom::PassKey CaptureMapPass{ "Planet.CaptureMap" };
    inline constexpr loom::PassKey PresentMapPass{ "Planet.PresentMap" };
    inline constexpr loom::PassKey UiPass{ "Planet.Ui" };


    /** Records vkCmdFillBuffer(0) on all 12 persistent counter buffers (and live display / telemetry buffers when configured). */
    class ZeroCountersRecorder
    {
    public:
        void SetIncludeLiveDisplayBuffers(bool include) noexcept;
        void SetIncludeTelemetryBuffers(bool include) noexcept;
        void Record(loom::RecordContext& ctx);

    private:
        bool includeLiveDisplayBuffers{ false };
        bool includeTelemetryBuffers{ false };
    };

    /** Optional callbacks supplied to RegisterPlanetGraph when capture or ImGui passes are active. */
    struct PlanetGraphCallbacks
    {
        ZeroCountersRecorder* ZeroCounters{ nullptr };
        Delegate<void(loom::RecordContext&)> CaptureCallback{};
        Delegate<void(loom::RecordContext&)> UiCallback{};
    };

    /** Declares/imports all resources and adds the PlanetGen simulation + render/present sequence to `graph`. */
    void RegisterPlanetGraph(loom::GraphBuilder& graph,
                             const PlanetGraphConfig& config,
                             const PlanetGraphCallbacks& callbacks);

    /** Triggers SimulationGroup: one OnTrigger step, with the telemetry passes when they are compiled. */
    void TriggerSimulationStep(loom::Graph& graph);

    /** Triggers zeroing of live display/counter buffers and initial OwnersCS evaluation for step-0 live view. */
    void TriggerInitialLiveView(loom::Graph& graph);

    /** Returns the conversion regions for one recording stream (1 for single, 3 for stacked). */
    [[nodiscard]] std::vector<video::ConversionRegion> MakeRecordConversionRegions(const PlanetRecordGraphConfig& config,
                                                                                   int32_t stream_index);

    /** Sets RenderMapPanelCS params for one layer stream at `time_my` (stacked: EqualEarth + PolarNorth + PolarSouth;
     *  single: `single_projection`). */
    void SetRecordPanelParams(loom::Graph& graph,
                              const PlanetRecordGraphConfig& config,
                              int32_t stream_index,
                              float time_my,
                              uint32_t mode,
                              uint32_t single_projection);

    /** Triggers the RenderMapPanelCS and ConvertToNv12CS passes for all streams in `config`. Returns the
     *  number of passes triggered. */
    [[nodiscard]] int32_t TriggerRecordPasses(loom::Graph& graph, const PlanetRecordGraphConfig& config);

    /** Returns the number of passes that Trigger(group) fires in the compiled graph (to confirm a step ran in full). */
    [[nodiscard]] int32_t TriggeredPassCount(const loom::Graph& graph, loom::PassGroupKey group) noexcept;

    /** Owns the imported host/GPU buffer handles supplied to a realized PlanetGen Loom graph. */
    struct PlanetGraphImports
    {
        GraphicsResource PlanetConfig;
        GraphicsResource StepFrame;
        GraphicsResource PlumeConstants;
        GraphicsResource RenderMapConstants;
        GraphicsResource PresentConstants;

        GraphicsResource CrustFlags;
        GraphicsResource CrustState;
        GraphicsResource TilePageTable;
        GraphicsResource PlateMotion;
        GraphicsResource PlateRift;
        GraphicsResource PlateCapSpread;
        GraphicsResource PreviousPlate;

        // DecideRiftCS splits plates only when this is set, and only into free plate slots (AddRiftSlots)
        bool RiftEnabled{ false };
        // True for T12 Stage C (1.6 N sparse pool); false for Stage B (dense-sized pool with real allocation)
        bool SparseTilePool{ true };
        uint32_t InitialUsedTiles{ 0u };
        planet_gen_shaders::StepFrameParams<
            planet_gen_shaders::CookProfile::Spirv,
            ::lodestone::LayoutRule::Std140>
            CachedStepFrame{};

        [[nodiscard]] bool SupplyAll(loom::Graph& graph,
                                     ResourceContext& resources,
                                     const planet::HealpixInitialState& initial,
                                     float dt,
                                     uint32_t order,
                                     uint32_t width,
                                     uint32_t height,
                                     const RenderMapView& view,
                                     bool use_bytes,
                                     const PlumeSystemState& plumes,
                                     const ShapingState& shaping);

        [[nodiscard]] bool SupplyPresentConstants(loom::Graph& graph,
                                                  ResourceContext& resources,
                                                  const PresentMapParamsHost& params);

        [[nodiscard]] bool UpdateUniforms(ResourceContext& resources,
                                          float time,
                                          uint32_t width,
                                          uint32_t height,
                                          const RenderMapView& view,
                                          const PlumeSystemState& plumes,
                                          const ShapingState& shaping);

        [[nodiscard]] bool UpdatePresentConstants(ResourceContext& resources,
                                                  const PresentMapParamsHost& params);

        [[nodiscard]] bool UpdateStepDt(ResourceContext& resources,
                                        const planet::HealpixInitialState& initial,
                                        float dt,
                                        uint32_t order);

        [[nodiscard]] bool ResetSimulationState(loom::Graph& graph,
                                                ResourceContext& resources,
                                                const planet::HealpixInitialState& initial,
                                                float dt,
                                                uint32_t order,
                                                uint32_t width,
                                                uint32_t height,
                                                const RenderMapView& view,
                                                bool use_bytes,
                                                const PlumeSystemState& plumes,
                                                const ShapingState& shaping);

        void Destroy(ResourceContext& resources);
    };
}

#endif // !DIAMOND_DOGS_PLANET_LOOM_GRAPH_HPP