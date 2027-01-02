#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_TYPES_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_TYPES_HPP

#include "Declarations.hpp"
#include "LoomKeys.hpp"
#include "ResourceTypes.hpp"
#include "RhiFlags.hpp"
#include "PlanetConstants.hpp"
#include "Timeline.hpp"
#include "math/MathDouble.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace continuum::sphere
{
    enum class SphereSceneKind : uint8_t
    {
        Invalid = 0,
        SpinPole = 1,
        NoiseEarth = 2,
    };

    struct DepressionStats
    {
        int32_t Count;
        double CellFrac;
        double MaxDepthKm;
        double HighestSurfaceKm;
        double LowestSurfaceKm;
    };

    // Initial continent outline and crust-thickness shape dials for noise_earth.
    struct ContinentShapeSpec
    {
        double MacroFreq;           // macro continent noise frequency (per unit sphere radius)
        double WarpAmp;             // domain warp amplitude for outline and cratons
        double WarpFreq;            // domain warp frequency (per unit sphere radius)
        double MacroWeight;         // blend share of macro vs detail noise [0..1]
        double DetailFreq;          // unwarped detail noise frequency (per unit sphere radius)
        double NoiseGain;           // per-octave amplitude gain for outline macro & detail fBm
        double CoastRampKm;         // distance over which coastal crust ramps to craton interior thickness
        double CratonThickSpreadKm; // per-craton interior crust thickness offset +/-spread in km (0 = uniform)
        double CratonOutlineMix;    // blend [0..1] from continuous noise to per-craton block land/sea outline
        double CratonIsolation;     // blend [0..1] carving ocean channels along craton sutures to separate starting blocks
    };

    // Initial trait (stiffness) field of noise_earth: convex cratons with weak belts between them (continuum README,
    // "Initial Continents, Trait Field, and Mantle Drive").
    struct TraitFieldSpec
    {
        int32_t VoronoiCount;       // craton seeds on the whole sphere
        double VoronoiBeltKm;       // half-width of the weak belt along each cell edge
        double VoronoiBeltShare;    // share of cell edges that have a belt (the rest: craton meets craton)
        double VoronoiBeltSpread;   // per-edge width factor 2^(spread * u), u uniform in -1..1
        double VoronoiBeltGaps;     // share of the belts' length where the two cratons are welded and stiff
        double VoronoiMobileShare;  // share of cratons that start as weak mobile blocks
        double BeltTrait;           // trait value inside weak suture belts (-1 weak .. +1 stiff)
        double ProvinceSpread;      // how much the rock of the cratons differs: 0 all alike, 1 from granite to two thirds basaltic
    };

    // How the setup builds the level 0 Galerkin blocks (continuum README, "Velocity Solver").
    enum class GalAssembleKind : uint8_t
    {
        Invalid = 0,
        Direct = 1,
        Probe = 2,
    };

    // One mantle source: a point (Start == End) or the shorter great-circle arc from Start to End. continuum/README.md
    // ("Initial Continents, Trait Field, and Mantle Drive") has the law.
    // Shape of the supercontinent-cycle drive arcs. SegmentDeg > 0 cuts each drive arc into segments about that long,
    // bent off the great circle by Bend (a fraction of the arc length), each with its own strength and on/off times.
    // SegmentDeg = 0 keeps the straight arcs.
    struct DriveShapeSpec
    {
        double SegmentDeg;
        double Bend;
        double StrengthJitter;
        double TimeJitter;
        int32_t CellCount;    // convection cells per wave (default 6)
        double WaveMy;        // wave duration in My (default 210)
        double WaveBlend;     // crossfade strength between waves [0..1] (default 45/210)
        double SpeedScale;    // multiplier on ridge/belt upwelling and swirl speeds (default 1.0)
        int32_t HotspotCount; // drifting mantle plumes (default 7)
        double HotspotFrequency; // eruption pulses per time, 1 = one in 22 to 32 My
        int32_t LipPerWave;   // flood basalt traps per wave (default 2)
    };

    // Heat-driven rifting. Continents insulate the mantle: a heat field relaxes toward the smoothed continental
    // fraction with time constant k_MantleHeatTauMy. Where it passes Threshold, a rift source is placed along the weakest line
    // through the hot continent, and it starts slowly (RampMy).
    struct HeatRiftSpec
    {
        double Threshold;
        double SpeedKmPerMy;
        double RadiusKm;
        double RampMy;
        double CooldownMy;
        double PlateShare; // of the push: 0 = away from the line, as a plume; 1 = two stiff plates
        double WeakStart;  // heat that crust of stiffness +1 needs on top of Threshold, and that crust of -1 needs less
        double CrackStrain; // damage D that the crust along the line has when the rift starts
    };

    // A heat-driven rift placed during the run (SphereRifts).
    struct RiftEvent
    {
        double TimeMy;
        math::Double3 Center;
        double HeatPeak;
        double LengthKm;
        int32_t Segments;
        double MeanStiffness;
    };

    struct MantleSourceSpec
    {
        math::Double3 Start;
        math::Double3 End;
        double RadiusKm;
        double UpwellingKmPerMy;   // peak speed away from the source; negative for a downwelling
        double SwirlKmPerMy;       // peak speed around the source, counter-clockwise seen from above
        double DepositKm3PerYr;    // crust volume added per year (0: none)
        double DepositTrait;       // trait of the added crust, -1 (weak) to +1 (strong)
        double LipFactor;          // > 0: flat-top flood-basalt trap written to LipRW (0: Gaussian plume)
        double SwellKm;            // signed dynamic topography amplitude in km (> 0 plume swell, < 0 downwelling trough)
        math::Double3 DriftAxis;           // great-circle rotation axis for point-source drift (sampleCount == 1)
        double DriftRadPerMy;      // angular drift rate in rad/My (0: stationary)
        double PulsePeriodMy;      // > 0: LFO pulse period in My (0: steady emission)
        double PulsePhaseMy;       // LFO phase offset in My
        double StartMy;
        double RampInMy;
        double EndMy;
        double RampOutMy;
        math::Double3 PlateTurn;   // a rift that pushes two stiff plates: pole times speed (km/My), zero for all else
        double PiecesAfter;        // the pieces of this rift that follow in the list
        double CrackStrain;        // damage D of the crust along the line as the source starts (0: none)
    };

    struct RunOptions
    {
        SphereSceneKind Scene;
        uint32_t Order;
        std::filesystem::path OutDir;
        rhi::ValidationLayers Validation;
        bool DumpRawFrames;
        bool CompressFiles; // planet archive and checkpoints
        double DumpRawFromMy;
        double DumpRawToMy;
        int32_t DumpSolveStep;
        double SpanMy;
        double CaptureEveryMy;
        double CheckpointEveryMy; // 0 = none
        double StopMy;            // 0 = at the end of the span
        std::filesystem::path ResumeFile;
        double Argand;
        double ChannelScale;
        double TraitLog2Span;
        double ArcDepositRate;
        double SlabDepthKm;
        double SlabDipDeg;
        double ArcBandWidthKm;
        double ArcGroups;                       // arcs of separate volcanoes behind a sharp front: 0 = an even band, 1 = as in nature
        double ArcPauses;                       // stretches of arcs rest while others flare up: 0 = lava everywhere, 1 = in full
        int32_t TerraneCount;
        double FlexureGain;
        double LipScale;
        double DynamicTopoScale;
        double HotspotScale;                    // lava of one hotspot pulse
        double HotspotGroups;                   // hotspot chains of separate volcanoes: 0 = one wide pile per pulse, 1 = as in nature
        double RockDensityContrast;             // 1 = basalt is 300 kg/m^3 denser than granite, 0 = all rock alike
        double RockFlowContrast;                // hot basalt is 10^this times stiffer than hot granite
        double RockHeatContrast;                // radioactive heat of granite over basalt: 1 = as in nature, 0 = all rock alike
        double DeepBasaltContrast;              // weight of eclogite over basalt: 1 = 500 kg/m^3, 0 = basalt never changes
        double EruptionOceanShare;              // share of large hotspot pulses on crust <= 34 km
        double EruptionLandScale;               // size of large pulses on continent, relative to ocean ones
        double RiverWear;                       // wear by rivers of ground that stands above them, 0 = off
        double RiverClosedDepthKm;              // rivers end in a closed basin at least this deep, 0 = all overflow
        double RiverValleys;                    // how fast rivers cut valleys into their own cells, 0 = off
        double RainFromSea;                     // power of the sea's share of the planet in the rain, and so in the wear by water; 0 = off
        double WaveWear;                        // wear of coasts by waves, 0 = off
        double PlateDrift;                      // share of the mantle's push that a continent takes as one plate, 0 = off
        double SlabPull;                        // share of the weight of a sinking plate that pulls the arc, 0 = off
        double QuietCoast;                      // extra push (km/My) that starts a trench at a quiet coast, 0 = none
        double TrenchScrape;                    // share of the mud at a trench that lifts the coast, 0 = off
        int32_t SurfaceDelay;                   // slow updates between a surface and its effect on the crust, 0 or 1
        double WaveRock;                        // waves wear weak rock faster: 0 = all rock alike, 1 = as in nature
        double Wear;                            // strength of the wear of land, 1 = our erosion program
        ContinentShapeSpec ContinentShape;
        TraitFieldSpec TraitField;
        DriveShapeSpec DriveShape;
        HeatRiftSpec HeatRift;
        GalAssembleKind GalAssemble;
        double RiftOnsetStrain;
        uint32_t Seed;
        double LandFraction;
        std::string CommandLine;
        // --planet: the world of the run. Earth without a file
        std::filesystem::path PlanetFile;
        planet::PlanetDescriptor Planet;
        // computed from Planet
        planet::PlanetConstants World;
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
        double RadiusKm;
        double CellAreaKm2;
        double DxKm;
        double MaxClosureErr;
        std::vector<math::Double3> CellDirs;
        std::vector<float> CellPos;       // 4 floats/cell
        std::vector<uint32_t> CellEdges;  // 4 uint32s/cell
        std::vector<uint32_t> EdgeCells;  // 2 uint32s/edge
        std::vector<float> EdgeNormalLen; // 4 floats/edge
        std::vector<float> EdgeMidDist;   // 4 floats/edge
        std::vector<uint32_t> CellNbrs;   // 4 uint32s/cell: the cell across edge slot k of CellEdges
        std::vector<int32_t> CellRing;    // 8 int32s/cell: W, NW, N, NE, E, SE, S, SW; the cell itself where none is
        std::vector<uint32_t> CornerCells; // 4 uint32s/corner: the cells round it in order, k_NoCell where only three meet
        std::vector<uint32_t> CellCorners; // 4 uint32s/cell: corner index, with the cell's slot in it from bit k_CornerSlotShift
        std::vector<float> CellNbrW;      // 4 floats/cell: invArea * L_k / d_k, the Laplacian weight of slot k
    };

    struct SphereSceneData
    {
        std::string Name;
        Timeline Time;
        double DriveBlendStartMy;
        double DriveBlendEndMy;
        std::vector<float> T0;
        std::vector<float> Trait0;
        std::vector<float> Lip0;
        std::vector<float> Mafic0;
        std::vector<uint32_t> TerraneSeed; // per cell: low 16 bits the terrane at the start, high 16 bits the province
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
        std::vector<std::vector<uint32_t>> RestrictList;       // per level as the coarse side: fine cell * 4 + slot
        std::vector<std::vector<uint32_t>> GalRowStart;        // per level: block CSR row offsets (cells + 1)
        std::vector<std::vector<uint32_t>> GalCols;            // per level: block CSR columns, the diagonal first
        std::vector<std::vector<uint32_t>> ApRowStart;         // per level as the fine side: A P row offsets (cells + 1)
        std::vector<std::vector<uint32_t>> ApCols;             // per level as the fine side: A P coarse columns, ascending
        // The sums of the two products, listed once: GalApCS and GalRapCS do not search.
        std::vector<std::vector<uint32_t>> ApEntry;            // per A P block: row * 256 + its first term in the row; one more at the end
        std::vector<std::vector<uint8_t>> ApTerms;             // 4 per block of A, row by row: block in the row * 4 + slot
        std::vector<std::vector<uint32_t>> RapTermStart;       // per level as the coarse side: blocks + 1 offsets
        std::vector<std::vector<uint16_t>> RapTerms;           // restriction entry in the row * 256 + block in the A P row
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
        bool Slab;
        bool SeaMud;
        int32_t FlexureSweeps;
        int32_t PartialCount;
        int32_t MarkerTileCount;
        int32_t MarkerPoolTiles;
        int32_t MarkerMigrateCap;
        uint32_t SheetWidth;
        uint32_t SheetHeight;
        int64_t MantleSourceBytes;
        std::vector<int32_t> LevelCells;
        std::vector<int32_t> LevelRestrictEntries;
        std::vector<int32_t> LevelGalEntries;
        std::vector<int32_t> LevelApEntries;
        std::vector<int32_t> LevelRapTerms;
        uint32_t ProbeColours;
        int32_t CornerCount;
        GalAssembleKind GalAssemble;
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
        loom::ResourceKey<loom::Buffer> CellCoeff;
        loom::ResourceKey<loom::Buffer> LandBits;
        loom::ResourceKey<loom::Buffer> MgX;
        loom::ResourceKey<loom::Buffer> MgB;
        loom::ResourceKey<loom::Buffer> MgR;
        loom::ResourceKey<loom::Buffer> MgXMid;
        loom::ResourceKey<loom::Buffer> GalBlocksH;
        loom::ResourceKey<loom::Buffer> GalRowScale;
        loom::ResourceKey<loom::Buffer> GalRowStart;
        loom::ResourceKey<loom::Buffer> GalCols;
        loom::ResourceKey<loom::Buffer> GalBlocks;
        loom::ResourceKey<loom::Buffer> GalRowOf;
        loom::ResourceKey<loom::Buffer> GalFrameW;
        loom::ResourceKey<loom::Buffer> ApRowStart;
        loom::ResourceKey<loom::Buffer> ApEntry;
        loom::ResourceKey<loom::Buffer> ApTerms;
        loom::ResourceKey<loom::Buffer> RapTermStart;
        loom::ResourceKey<loom::Buffer> RapTerms;
        loom::ResourceKey<loom::Buffer> ApBlocks;
        loom::ResourceKey<loom::Buffer> GalInverse;
        loom::ResourceKey<loom::Buffer> GalSmoothInv;
        loom::ResourceKey<loom::Buffer> ProlongIdx;
        loom::ResourceKey<loom::Buffer> ProlongW;
        loom::ResourceKey<loom::Buffer> ProlongNorm;
        loom::ResourceKey<loom::Buffer> RestrictStart;
        loom::ResourceKey<loom::Buffer> RestrictList;
    };

    // A buffer that stays mapped until it is destroyed. Read from the pointer of a readback buffer, and only write to that
    // of an upload buffer: its memory is slow to read.
    struct MappedBuffer
    {
        GraphicsResource Handle;
        std::byte* Bytes;
    };

    struct SimBuffers
    {
        GraphicsResource Params;
        GraphicsResource CellPos;
        GraphicsResource CellEdges;
        GraphicsResource EdgeCells;
        GraphicsResource CornerCells;
        GraphicsResource CellCorners;
        GraphicsResource EdgeNormalLen;
        GraphicsResource EdgeMidDist;
        GraphicsResource CellNbrs;
        GraphicsResource CellNbrW;
        GraphicsResource Thickness;
        GraphicsResource Volc;
        GraphicsResource Trait;
        GraphicsResource Damage;
        GraphicsResource CrustHeat;
        GraphicsResource Mafic;
        GraphicsResource Lip;
        MappedBuffer LipDeposit;
        GraphicsResource BasinFill;
        MappedBuffer SeaState;
        MappedBuffer BasinTarget;
        MappedBuffer RiverWear;
        MappedBuffer VolcanoLava;
        MappedBuffer PlateTurn;
        MappedBuffer WaveWear;
        MappedBuffer MudShare;
        MappedBuffer SeaMudSource;
        GraphicsResource SeaMud;
        MappedBuffer Rain;
        GraphicsResource Arc;
        GraphicsResource TerraneSeed;
        MappedBuffer ConnectedOcean;
        GraphicsResource Edot;
        GraphicsResource OceanState;
        GraphicsResource Slab;
        GraphicsResource OceanElev;
        GraphicsResource ArcBudget;
        MappedBuffer ArcBudgetReadback;
        GraphicsResource FlexureOffset;
        GraphicsResource DynamicTopo;
        GraphicsResource DriveA;
        GraphicsResource DriveB;
        GraphicsResource Drive;
        GraphicsResource FloorFlow;
        MappedBuffer MantleSources;
        GraphicsResource Vel;
        MappedBuffer CellReadback;
        GraphicsResource MarkerPool;
        GraphicsResource MarkerPageTable;
        GraphicsResource MarkerTileCount;
        GraphicsResource MarkerAllocator;
        GraphicsResource RockFamily;
        GraphicsResource FoldField;
        GraphicsResource MarkerHistory;
        GraphicsResource VolcHistory;
        MappedBuffer VolcHistoryReadback;
        GraphicsResource TectHistory;
        MappedBuffer TectHistoryReadback;
        GraphicsResource RockTimes;
        MappedBuffer RockTimesReadback;
        MappedBuffer MarkerAllocReadback;
        MappedBuffer RockFamilyReadback;
        MappedBuffer FoldFieldReadback;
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

    // A buffer that the next step or the next frame needs, so a checkpoint has it
    struct StateBuffer
    {
        std::string_view Name;
        GraphicsResource Buffer;
        uint64_t ByteSize;
    };

    struct SimResources
    {
        SimBuffers Buffers;
        std::vector<StateBuffer> State;
        std::vector<GraphicsResource> MgImports;
        GraphicsResource GmresScalars;
        MappedBuffer GmresScalarsReadback;
        std::vector<DumpBuffer> DumpBuffers;
        MappedBuffer DumpReadback;
    };

    struct RunResult
    {
        int32_t FirstStep; // above 0 for a run from a checkpoint
        double V0Km3;
        double FinalVolKm3;
        double FinalPlumeVolKm3;
        double FinalSubductedVolKm3;
        double FinalDenudedVolKm3;
        double FinalBasinInfillVolKm3;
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
        std::vector<std::array<double, 5>> PowersPerStep; // GmresStats::Powers
        std::vector<double> CapturedTimes;
        std::vector<double> CapturedSeaLevels;
        std::vector<ShelfStats> CapturedShelf;
        DepressionStats FinalDepressions;
        std::vector<RiftEvent> HeatRiftEvents;
        std::vector<double> RawTimes;
        std::vector<double> RawSeaLevels;
        bool RawArchiveWritten;
        bool RawMarkersWritten;
        int32_t FinalEnclosedBasinCells;
        int32_t PeakEnclosedBasinCells;
        int32_t MarkerActiveTilesFinal;
        int32_t MarkerOverflowCount;
        int32_t MarkerLostCount;
        uint32_t PngWritten;
        uint32_t PngFailed;
    };
}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_TYPES_HPP
