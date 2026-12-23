#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_TYPES_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_TYPES_HPP

#include "Declarations.hpp"
#include "LoomKeys.hpp"
#include "ResourceTypes.hpp"
#include "RhiFlags.hpp"
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace continuum::sphere
{
    enum class SolverKind : uint8_t
    {
        PseudoTransient = 0,
        Multigrid = 1,
    };

    enum class SphereSceneKind : uint8_t
    {
        Invalid = 0,
        SpinPole = 1,
        G2Earth = 2,
        NoiseEarth = 3,
    };

    enum class AtlasPaletteKind : uint8_t
    {
        Earth = 0,
        Steppes = 1,
    };

    struct DepressionStats
    {
        int32_t Count;
        double CellFrac;
        double MaxDepthKm;
        double HighestSurfaceKm;
        double LowestSurfaceKm;
    };

    // Initial trait (stiffness) field of noise_earth. Fbm: rank-equalized warped fBm (the original). Cratons: round
    // one-octave blobs crossed by long sinuous weak belts (ridged noise). Swiss: the same cratons, crossed by a
    // branching network of weak belts (the crests of Swiss turbulence; SwissShare of the land is weak).
    enum class TraitFieldKind : uint8_t
    {
        Invalid = 0,
        Fbm = 1,
        Cratons = 2,
        Swiss = 3,
        Voronoi = 4,
    };

    struct TraitFieldSpec
    {
        TraitFieldKind Kind;
        double CratonFreq;
        double BeltFreq;
        double BeltWidth;
        double SwissShare;
        int32_t VoronoiCount;      // Voronoi: craton seeds on the whole sphere
        double VoronoiBeltKm;      // Voronoi: half-width of the weak belt along each cell edge
        double VoronoiBeltShare;   // Voronoi: share of cell edges that have a belt (the rest: craton meets craton)
        double VoronoiBeltSpread;  // Voronoi: per-edge width factor 2^(spread * u), u uniform in -1..1
    };

    enum class CycleStyleKind : uint8_t
    {
        Invalid = 0,
        Legacy = 1,
        Dispersed = 2,
        Ribbon = 3,
        Cells = 4,
    };

    // How the capture-time sea level is found (continuum README, "Sea level").
    enum class SeaLevelKind : uint8_t
    {
        Invalid = 0,
        Basin = 1,
        Volume = 2,
        Fixed = 3,
    };

    // How the setup builds the level 0 Galerkin blocks (continuum README, "Direct assembly").
    enum class GalAssembleKind : uint8_t
    {
        Invalid = 0,
        Direct = 1,
        Probe = 2,
    };

    // How the V-cycle smooths and takes the residual on level 0 (continuum README, "Assembled level 0 smoother").
    enum class FineSmootherKind : uint8_t
    {
        Invalid = 0,
        Assembled = 1,
        MatrixFree = 2,
    };

    struct Vec3d
    {
        double X;
        double Y;
        double Z;
    };

    // One mantle source: a point (Start == End) or the shorter great-circle arc from Start to End. continuum/README.md
    // ("Mantle sources") has the law.
    // Shape of the supercontinent-cycle drive arcs. SegmentDeg > 0 cuts each drive arc into segments about that long,
    // bent off the great circle by Bend (a fraction of the arc length), each with its own strength and on/off times.
    // SegmentDeg = 0 keeps the straight arcs.
    struct DriveShapeSpec
    {
        double SegmentDeg;
        double Bend;
        double StrengthJitter;
        double TimeJitter;
    };

    // Heat-driven rifting. Continents insulate the mantle: a heat field relaxes toward the smoothed continental
    // fraction with time constant TauMy. Where it passes Threshold, a rift source is placed along the weakest line
    // through the hot continent, and it starts slowly (RampMy). Off: the scheduled breakup rift of the cycle.
    struct HeatRiftSpec
    {
        bool Enabled;
        bool Legacy;
        double TauMy;
        double Threshold;
        double SpeedKmPerMy;
        double RadiusKm;
        double RampMy;
        double LifeMy;
        double CooldownMy;
        int32_t Reserve;
    };

    // A heat-driven rift placed during the run (SphereRifts).
    struct RiftEvent
    {
        double TimeMy;
        Vec3d Center;
        double HeatPeak;
        double LengthKm;
        int32_t Segments;
        double MeanStiffness;
    };

    struct MantleSourceSpec
    {
        Vec3d Start;
        Vec3d End;
        double RadiusKm;
        double UpwellingKmPerMy;   // peak speed away from the source; negative for a downwelling
        double SwirlKmPerMy;       // peak speed around the source, counter-clockwise seen from above
        double DepositKm3PerYr;    // crust volume added per year (0: none)
        double DepositTrait;       // trait of the added crust, -1 (weak) to +1 (strong)
        double LipFactor;          // > 0: flat-top flood-basalt trap written to LipRW (0: Gaussian plume)
        double SwellKm;            // signed dynamic topography amplitude in km (> 0 plume swell, < 0 downwelling trough)
        Vec3d DriftAxis;           // great-circle rotation axis for point-source drift (sampleCount == 1)
        double DriftRadPerMy;      // angular drift rate in rad/My (0: stationary)
        double PulsePeriodMy;      // > 0: LFO pulse period in My (0: steady emission)
        double PulsePhaseMy;       // LFO phase offset in My
        double StartMy;
        double RampInMy;
        double EndMy;
        double RampOutMy;
    };

    struct RunOptions
    {
        SphereSceneKind Scene;
        uint32_t Order;
        std::filesystem::path OutDir;
        float PtTol;
        float PtDamp;
        float PtCfl;
        int32_t PtMaxIters;
        SolverKind Solver;
        int32_t MgMaxIters;
        int32_t MgSetupEvery;
        rhi::ValidationLayers Validation;
        bool TraitsEnabled;
        bool ThincEnabled;
        bool MarkersEnabled;
        bool DumpRawFrames;
        double DumpRawFromMy;
        double DumpRawToMy;
        int32_t DumpSolveStep;
        double SpanMyOverride;
        double CaptureEveryMy;
        double BasalDragPaSPerM;
        double Argand;
        double ExWKm;
        double ChannelScale;
        double TraitLog2Span;
        double RheologyN;
        double CollisionStallKm;
        double ArcDepositRate;
        double ArcReturnRatio;
        int32_t TerraneCount;
        double FlexureTeKm;
        double FlexureGain;
        double LipScale;
        double DynamicTopoScale;
        double HotspotScale;
        double EruptionOceanShare;              // share of large hotspot pulses on crust <= 34 km
        double EruptionLandScale;               // size of large pulses on continent, relative to ocean ones
        double ErosionDKm2PerMy;
        double DenudeTauMy;
        double DenudeMarginShare;
        double DenudeTrenchShare;
        double DenudeShelfKm;
        double DenudeFloorKm;
        double DenudeBasinShare;
        double BasinFillFraction;
        double EdotTauMy;
        int32_t BicgRestartIters;
        double CratonInteriorKm;
        TraitFieldSpec TraitField;
        DriveShapeSpec DriveShape;
        HeatRiftSpec HeatRift;
        CycleStyleKind CycleStyle;
        SeaLevelKind SeaLevel;
        GalAssembleKind GalAssemble;
        FineSmootherKind FineSmoother;
        double RiftOnsetStrain;
        uint32_t SheetScale;
        AtlasPaletteKind Palette;
        uint32_t Seed;
        double LandFraction;
        std::string CommandLine;
        bool LoomFullBarriers;
        bool LoomHostFence;
        bool LoomPoison;
        int32_t LoomBarrierFirst; // compiled pass index; -1 = every pass
        int32_t LoomBarrierLast;
        bool LoomListPasses;
        bool LoomDiagnostics;
        bool LoomAliasingOff;
        bool LoomTimestampsOff;
        bool LoomOneFrameSlot;
        bool RobustBuffers;
        std::filesystem::path DumpGroupsDir;
        int32_t DumpGroupsStep;
    };

    struct SphereMeshData
    {
        uint32_t Order;
        int32_t CellCount;
        int32_t EdgeCount;
        double CellAreaKm2;
        double DxKm;
        double MaxClosureErr;
        std::vector<Vec3d> CellDirs;
        std::vector<float> CellPos;       // 4 floats/cell
        std::vector<uint32_t> CellEdges;  // 4 uint32s/cell
        std::vector<uint32_t> EdgeCells;  // 2 uint32s/edge
        std::vector<float> EdgeNormalLen; // 4 floats/edge
        std::vector<float> EdgeMidDist;   // 4 floats/edge
        std::vector<uint32_t> CellNbrs;   // 4 uint32s/cell: the cell across edge slot k of CellEdges
        std::vector<float> CellNbrW;      // 4 floats/cell: invArea * L_k / d_k, the Laplacian weight of slot k
    };

    struct SphereSceneData
    {
        std::string Name;
        double DtMy;
        int32_t Steps;
        double DriveBlendStartMy;
        double DriveBlendEndMy;
        std::vector<int32_t> CaptureSteps;
        std::vector<float> T0;
        std::vector<float> Trait0;
        std::vector<float> Lip0;
        std::vector<float> DriveA; // 4 floats/cell
        std::vector<float> DriveB; // 4 floats/cell
        std::vector<MantleSourceSpec> MantleSources;
        std::vector<float> MantleSourceRecords; // k_MantleSourceStride float4s per source (Mantle.slang layout)
        int32_t MantleSourceReserve;            // empty slots after the sources, for rifts placed during the run
        double PeakDriveKmPerMy;
    };

    // The multigrid hierarchy: level 0 is the simulation mesh, level k has order (order - k), down to
    // k_MgCoarsestOrder. Children of coarse cell J are fine cells 4J..4J+3 (nested HEALPix).
    struct MultigridData
    {
        int32_t LevelCount;
        std::vector<SphereMeshData> CoarseMeshes;              // levels 1..LevelCount-1, at index level - 1
        std::vector<std::vector<uint32_t>> ProlongIdx;         // per level as the fine side: 4 coarse cells per cell
        std::vector<std::vector<float>> ProlongW;              // per level as the fine side: 4 base weights per cell
        std::vector<std::vector<uint32_t>> RestrictStart;      // per level as the coarse side: cells + 1 offsets
        std::vector<std::vector<uint32_t>> RestrictList;       // per level as the coarse side: (fine cell, slot) pairs
        std::vector<std::vector<uint32_t>> GalRowStart;        // per level: block CSR row offsets (cells + 1)
        std::vector<std::vector<uint32_t>> GalCols;            // per level: block CSR columns, the diagonal first
        std::vector<std::vector<uint32_t>> ApRowStart;         // per level as the fine side: A P row offsets (cells + 1)
        std::vector<std::vector<uint32_t>> ApCols;             // per level as the fine side: A P coarse columns, ascending
        std::vector<uint32_t> Colour;                          // level 0: probe colour of each cell
        uint32_t ColourCount;
    };

    struct GraphConfig
    {
        int32_t CellCount;
        int32_t EdgeCount;
        int32_t SmoothSweeps;
        int32_t ChannelSubsteps;
        int32_t ForearcDilatePasses;
        int32_t ArcPropPasses;
        bool Denude;
        int32_t FlexureSweeps;
        int32_t PartialCount;
        int32_t MarkerTileCount;
        int32_t MarkerPoolTiles;
        int32_t MarkerMigrateCap;
        uint32_t SheetWidth;
        uint32_t SheetHeight;
        int64_t MantleSourceBytes;
        std::vector<int32_t> LevelCells;
        std::vector<int32_t> LevelEdges;
        std::vector<int32_t> LevelRestrictEntries;
        std::vector<int32_t> LevelGalEntries;
        std::vector<int32_t> LevelApEntries;
        uint32_t ProbeColours;
        GalAssembleKind GalAssemble;
        FineSmootherKind FineSmoother;
        // Readback only for --dump-groups, so that a normal run keeps the same usage
        loom::CpuAccess PersistentCpuAccess;
        // --dump-groups: copy passes in V-cycle B at k_DebugCopyLevel
        bool DebugLevelCopies;
        int32_t LevelCount;
    };

    // The keys of one multigrid level, "<prefix><root>" with the roots of the shader's SameAs tags.
    struct MgLevelKeys
    {
        std::string Prefix;
        loom::ResourceKey<loom::Buffer> Params;
        loom::ResourceKey<loom::Buffer> CellPos;
        loom::ResourceKey<loom::Buffer> CellEdges;
        loom::ResourceKey<loom::Buffer> EdgeCells;
        loom::ResourceKey<loom::Buffer> EdgeNormalLen;
        loom::ResourceKey<loom::Buffer> EdgeMidDist;
        loom::ResourceKey<loom::Buffer> CellCoeff;
        loom::ResourceKey<loom::Buffer> CellGrad;
        loom::ResourceKey<loom::Buffer> EdgeTraction;
        loom::ResourceKey<loom::Buffer> MgX;
        loom::ResourceKey<loom::Buffer> MgB;
        loom::ResourceKey<loom::Buffer> MgR;
        loom::ResourceKey<loom::Buffer> GalXF;
        loom::ResourceKey<loom::Buffer> GalBlocksH;
        loom::ResourceKey<loom::Buffer> GalRowScale;
        loom::ResourceKey<loom::Buffer> GalRowStart;
        loom::ResourceKey<loom::Buffer> GalCols;
        loom::ResourceKey<loom::Buffer> GalBlocks;
        loom::ResourceKey<loom::Buffer> GalRowOf;
        loom::ResourceKey<loom::Buffer> GalFrameW;
        loom::ResourceKey<loom::Buffer> ApRowStart;
        loom::ResourceKey<loom::Buffer> ApCols;
        loom::ResourceKey<loom::Buffer> ApRowOf;
        loom::ResourceKey<loom::Buffer> ApBlocks;
        loom::ResourceKey<loom::Buffer> GalInverse;
        loom::ResourceKey<loom::Buffer> GalSmoothInv;
        loom::ResourceKey<loom::Buffer> ProlongIdx;
        loom::ResourceKey<loom::Buffer> ProlongW;
        loom::ResourceKey<loom::Buffer> ProlongNorm;
        loom::ResourceKey<loom::Buffer> RestrictStart;
        loom::ResourceKey<loom::Buffer> RestrictList;
    };

    struct SimBuffers
    {
        GraphicsResource Params;
        GraphicsResource CellPos;
        GraphicsResource CellEdges;
        GraphicsResource EdgeCells;
        GraphicsResource EdgeNormalLen;
        GraphicsResource EdgeMidDist;
        GraphicsResource CellNbrs;
        GraphicsResource CellNbrW;
        GraphicsResource Thickness;
        GraphicsResource Volc;
        GraphicsResource Trait;
        GraphicsResource Damage;
        GraphicsResource Lip;
        GraphicsResource LipDeposit;
        GraphicsResource BasinFill;
        GraphicsResource SeaState;
        GraphicsResource BasinTarget;
        GraphicsResource ConnectedOcean;
        GraphicsResource Edot;
        GraphicsResource OceanState;
        GraphicsResource OceanElev;
        GraphicsResource ArcBudget;
        GraphicsResource ArcBudgetReadback;
        GraphicsResource FlexureOffset;
        GraphicsResource DynamicTopo;
        GraphicsResource DriveA;
        GraphicsResource DriveB;
        GraphicsResource Drive;
        GraphicsResource MantleSources;
        GraphicsResource Vel;
        GraphicsResource PtDv;
        GraphicsResource NormResult;
        GraphicsResource NormReadback;
        GraphicsResource CellReadback;
        GraphicsResource MarkerAllocator;
        GraphicsResource RockFamily;
        GraphicsResource ResurfaceAge;
        GraphicsResource FoldField;
        GraphicsResource MarkerHistory;
        GraphicsResource MarkerAllocReadback;
        GraphicsResource RockFamilyReadback;
        GraphicsResource FoldFieldReadback;
    };

    // Shelf measure of one capture: crust below sea level and above the ocean floor
    struct ShelfStats
    {
        double TimeMy;
        double LandFrac;
        double CrustFrac;
        double ShelfFrac;
        double ShelfOfCrustFrac;
        double CoastKm;
        double MeanShelfWidthKm;
        double MeanLandThickKm;
        double FilmFrac;
        double MaxCfl;
        int32_t EnclosedBasinCells;
    };

    struct StepTimings
    {
        double PrepMs;
        double PtMs;
        double VelMs;
        double TransportMs;
        double MarkerMs;
        double RenderMs;
    };

    // A graph buffer that --dump-groups reads back at step 0
    struct DumpBuffer
    {
        std::string Name;
        loom::ResourceKey<loom::Buffer> Key;
        int64_t Bytes;
    };

    struct SimResources
    {
        SimBuffers Buffers;
        std::vector<GraphicsResource> MgImports;
        GraphicsResource BicgScalars;
        GraphicsResource BicgScalarsReadback;
        std::vector<DumpBuffer> DumpBuffers;
        GraphicsResource DumpReadback;
    };

    struct RunResult
    {
        double V0Km3;
        double FinalVolKm3;
        double FinalPlumeVolKm3;
        double FinalSubductedVolKm3;
        double FinalDenudedVolKm3;
        double FinalBasinInfillVolKm3;
        double FinalDeepFillVolKm3;
        double FinalTMaxKm;
        double FinalTMinKm;
        double FinalLandFrac;
        double MaxEdot;
        double MaxCfl;
        double MaxRelResid;
        double WallSeconds;
        StepTimings Timings;
        // Timer blocks credited and group submits: the share of frames the GPU times cover
        int64_t GpuBlocksSeen;
        int64_t GpuSubmits;
        std::vector<int32_t> PtItersPerStep;
        // Per step: model time, relative residual before the first iteration and at exit (solver_steps.csv)
        std::vector<float> StepTimeMy;
        std::vector<float> PtInitResidPerStep;
        std::vector<float> PtFinalResidPerStep;
        std::vector<double> CapturedTimes;
        std::vector<double> CapturedSeaLevels;
        std::vector<ShelfStats> CapturedShelf;
        std::vector<float> CapturedT;
        std::vector<float> CapturedVolc;
        std::vector<float> CapturedTrait;
        std::vector<float> CapturedDamage;
        std::vector<float> CapturedLip;
        std::vector<float> CapturedDepressionDepth;
        std::vector<float> CapturedBasinFill;
        DepressionStats FinalDepressions;
        std::vector<RiftEvent> HeatRiftEvents;
        std::vector<double> RawTimes;
        std::vector<double> RawSeaLevels;
        std::vector<float> CapturedEdot;
        std::vector<float> CapturedOceanElev;
        std::vector<float> CapturedFlexureOffset;
        std::vector<float> CapturedDynamicTopo;
        std::vector<float> CapturedElevation;
        std::vector<float> CapturedConnectedOcean;
        int32_t FinalEnclosedBasinCells;
        int32_t PeakEnclosedBasinCells;
        std::vector<float> CapturedRockFamily;
        std::vector<float> CapturedResurfaceAge;
        std::vector<float> CapturedFoldStrike;
        std::vector<float> CapturedFoldShortening;
        std::vector<float> CapturedTerraneId;
        std::vector<float> CapturedPeakBurial;
        std::vector<float> CapturedPaleoLat;
        std::vector<float> CapturedPeakDamage;
        int32_t MarkerActiveTilesFinal;
        int32_t MarkerOverflowCount;
        int32_t MarkerLostCount;
        uint32_t PngWritten;
        uint32_t PngFailed;
    };
}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_TYPES_HPP
