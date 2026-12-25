#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_EROSION_TYPES_HPP
#define DIAMOND_DOGS_PLANET_GEN_EROSION_TYPES_HPP
#include "PlanetConstants.hpp"
#include "ErosionInheritedLakes.hpp"
#include "ErosionVolcanoes.hpp"
#include "LoomKeys.hpp"
#include "geo/Strata.hpp"
#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace planet::erosion
{
    constexpr uint32_t k_FlagUseStrata = 1u;
    constexpr uint32_t k_LayerUplift = 1u << 0u;
    constexpr uint32_t k_LayerFluvial = 1u << 1u;
    constexpr uint32_t k_LayerDiffuse = 1u << 2u;
    constexpr uint32_t k_LayerTalus = 1u << 3u;
    constexpr uint32_t k_LayerLateral = 1u << 4u;
    constexpr uint32_t k_LayerCoastal = 1u << 5u;
    constexpr uint32_t k_LayerGlacial = 1u << 6u;
    constexpr uint32_t k_LayerOrographic = 1u << 7u;
    constexpr uint32_t k_LayerAmplify = 1u << 8u;
    constexpr uint32_t k_LayerRebound = 1u << 9u;
    constexpr uint32_t k_LayerAll = 0x3FFu;
    constexpr float k_LandSentinel = -1.0e30f;
    // Water surface of a border cell that lets no water out (Drainage.slang has the same value).
    constexpr float k_BorderWallM = 1.0e5f;
    constexpr uint64_t k_TimeoutNs = 10'000'000'000ull;

    // Exact std140 layout matching ErosionUniforms in Erosion/Bindings.slang.
    struct UniformsHost
    {
        uint32_t Width;
        uint32_t Height;
        uint32_t CellCount;
        uint32_t Flags;

        float DxM;
        float InvDxM;
        float CellAreaM2;
        float DtYr;

        float BaseK;
        float StreamM;
        float StreamN;
        float BaseDiffusivity;

        float DefaultTalusTan;
        float DefaultScreeTan;
        float TalusRelax;
        float DepositionG;

        float FillEpsM;
        float SeaLevelOffsetM;
        float UpliftScale;
        float PrecipScale;

        float OriginXM;
        float OriginYM;
        uint32_t FillLdsIters;
        uint32_t AreaLdsIters;

        float MfdExponent;
        uint32_t StreamLdsIters;
        float DiffuseDtYr;
        float MaxDevM;

        float CoastalStrength;
        float WindX;
        float WindY;
        float ChannelHeadCM2;

        float SeaSwingM;
        float SeaPeriodYr;
        float StepDtYr;
        float ChannelHeadAreaM2;

        float GlacialStrength;
        float SeaLevelTempC;
        float LateralStrength;
        float SedimentKFactor;

        // Periglacial frost: at the -2 C peak, K, D and the talus tangent scale by 1 + KBoost, 1 + DiffBoost and
        // 1 - TalusCut. The host diffusion CFL reads DiffBoost too.
        float FrostKBoost;
        float FrostDiffBoost;
        float FrostTalusCut;
        // 1 = open and closed lakes trap sediment; 0 = debug, sediment passes through them.
        float LakeTrap;

        float IceBalanceGradient;
        float IceMaxAccumulationMYr;
        float IceMaxAblationMYr;
        float IceSlidingFraction;

        float IceClimbFadeStart;
        float IceClimbMax;
        float HeadwaterM;
        float LapseKPerM;

        float InvLapseMPerK;
        // how easily ice deforms, and the thickness on a slope of 1 at its largest stress, and the most ice of all: all follow
        // from gravity
        float IceDeformC;
        float IceStressCapM;
        float IceMaxM;

        std::array<std::array<float, 4>, k_LavaKindCount> LavaRock;
        std::array<std::array<float, 4>, k_GradedRockCount> GradedRock;
        float BasementGrade;
        float SoilRateMYr;
        // 0 = cracks change nothing
        float Cracks;
        // 1 = only hollows of the ground hold ice, 0 = hollows of the ice surface too
        float IceGroundHollows;
        // 0 = the patch does not say what its cover is made of
        std::array<float, 4> FillRock;
    };

    static_assert(sizeof(UniformsHost) == 432u);

    // Exact std140 layout matching ErosionAmpUniforms in Erosion/Bindings.slang.
    struct AmpUniformsHost
    {
        uint32_t Seed;
        uint32_t BlurRadiusPx;
        float BlurSigmaPx;
        float FoldShare;
        float PlainsURel;
        float PlainsURefMYr;
        float Pad0;
        float Pad1;
    };

    static_assert(sizeof(AmpUniformsHost) == 32u);

    inline constexpr double k_PlateOfPlanet = -1.0;

    struct RunOptions
    {
        std::filesystem::path PatchDir;
        // The patch around PatchDir's patch, with larger cells. Empty = the first level has no parent.
        std::filesystem::path ParentDir;
        // Tiles to run under the patch (README, "A tree of tiles"). Empty = one chain of levels.
        std::filesystem::path TileTreePath;
        // The start noise depends on the place in the world, so tiles beside each other start with the same noise.
        bool WorldNoise;
        // cells per side of a level under the patch
        int32_t TileCells;
        std::filesystem::path OutputDir;
        std::optional<std::filesystem::path> StrataModelPath;
        int32_t Steps;
        double DtYr;
        int32_t FillPasses;
        int32_t FillLdsIters;
        int32_t AreaPasses;
        int32_t AreaLdsIters;
        int32_t StreamPasses;
        int32_t StreamLdsIters;
        int32_t TalusPasses;
        double MfdExponent;
        double PerturbM;
        double BaseK;
        double StreamM;
        double StreamN;
        double BaseDiffusivity;
        double DefaultTalusDeg;
        double DefaultScreeDeg;
        double TalusRelax;
        double DepositionG;
        double SedimentKFactor;
        double FillEpsM;
        double SeaLevelOffsetM;
        double SeaSwingM;
        double SeaPeriodYr;
        double CoastalStrength;
        double WindX;
        double WindY;
        bool HasWindOverride;
        double GlacialStrength;
        // First cascade level that runs glaciers, counted from the patch of PatchDir (0). Late glaciation: the levels before it build river valleys, and the
        // glaciers carve into them. Glaciers over the whole run cut the peaks down to the snowline.
        int32_t GlacialFirstLevel;
        // Tuning (README, "Tuning knobs"): ice gain per metre above the snow line, its two limits, the sliding share of the
        // flow, and the bed slopes toward the outlet where the cut starts to fade and where it ends.
        double IceBalanceGradient;
        double IceMaxAccumulationMYr;
        double IceMaxAblationMYr;
        double IceSlidingFraction;
        // 1 = only a hollow of the ground holds ice up; 0 = the old rule, where thick ice holds itself up (README, "Ice that holds itself up").
        double IceGroundHollows;
        // The share of the parent's ice that crosses the border of a fine level: 1 = all, 0 = none (README, "Ice across the border").
        double IceInflow;
        double IceClimbFadeStart;
        double IceClimbMax;
        // The length of slope above a stream's start (README, "Headwaters inside a cell"). 0 = off.
        double HeadwaterM;
        double FrostKBoost;
        double FrostDiffBoost;
        double FrostTalusCut;
        double SeaLevelTempC;
        bool HasTempOverride;
        double LateralStrength;
        double OrographicStrength;
        int32_t OrographicPeriod;
        double OrographicWindMs;
        double OrographicTauS;
        double OrographicNm;
        double OrographicHwM;
        double OrographicMinPrecip;
        double ShelfWidthKm;
        double UpliftScale;
        // Isostatic rebound: 1 = physical, 0 = off, and the elastic thickness of the plate (README, "Isostatic rebound").
        double ReboundStrength;
        // k_PlateOfPlanet = the elastic thickness of the planet
        double PlateKm;
        double PrecipScale;
        double MaxDevM;
        // Block-mean anchoring on fine levels: coarse cells per block side, 0 = off (ErosionLevel README section).
        int32_t AnchorBlock;
        // The same for the patch under ParentDir's.
        int32_t ParentAnchorBlock;
        // The share of the silt that the anchor leaves out: 0 = it holds the ground, 1 = it holds the rock (README, "The anchor follows the rock").
        double AnchorRock;
        // The fastest correction of a block or a cell.
        double AnchorMaxMmYr;
        // S2 lakes (erosion README, "Lakes S2"): evaporation at 20 C in m/yr, and a multiplier on the rock seepage table.
        bool Lakes;
        bool LakeTrap;
        // steps between lake updates
        int32_t LakeEvery;
        double LakeEvapM;
        double LakeSeepScale;
        // A lake whose deepest point is at least this deep stays a lake on the level below (README, "Inherited lakes").
        double LakeMinDepthM;
        // How fast mud levels out under lakes: 1 = our choice, 0 = off (README, "Mud under lakes").
        double LakeMud;
        // Exponent on the strength of every rock: 0 makes all rock alike, 1 = the measured contrast.
        double RockContrast;
        // The extra softness of rock at a fault: 1 = default, 0 = off.
        double FaultSoftness;
        // How much deep basement hardens: 0.5 = default, 1 = our rock table, 0 = off (README, "Basement rock by depth").
        double BasementGrade;
        // How much the cracks of the basement change its wear and its cliffs: 1 = our law, 0 = off (README, "Cracks").
        double Cracks;
        // The fastest that bare rock turns into soil, mm/yr, and creep moves only soil. 0 = creep moves rock like soil (README, "Only soil creeps").
        double SoilRateMmYr;
        // How steep hard rock may stand: 0 = the angles of the patch, 1 = our research table (README, "Only soil creeps").
        double CliffAngles;
        // Scales the volume of every eruption: 1 = our choice, 0 = no volcanoes (README, "Volcanoes").
        double VolcanoStrength;
        // Fine levels: the border cells follow the coarse level's ground. false = debug, the border never moves.
        bool EdgeFollow;
        // Keeps the ground, water, sediment and rain at every anchor window for the level below.
        bool RecordFrames;
        // The step where the level below starts, from this level's state. 0 = it has its own start and covers the whole run.
        int32_t RecordFromStep;
        int32_t CascadeLevels;
        double RoiCenterX;
        double RoiCenterY;
        double FinePerturbM;
        // Bends the ground sideways when a level is made from its parent: 1 = up to about half a parent cell, 0 = off
        // (README, "Bent ground").
        double LevelBend;
        // Rms height of the relief that a level cut from the planet starts with, in waves of 20 km and shorter. 0 = off.
        double StartReliefM;
        double FineUOctave;
        // A fine level runs FineResponseTimes / BaseK years in total. A knickpoint crosses one coarse cell (width L,
        // A ~ L^2, m = 0.5) in L / (K A^m) = 1 / K at every scale, so a few 1 / K grow the fine valleys inside each
        // coarse cell; more time rebuilds the coarse relief the level above already made.
        double FineResponseTimes;
        // Hillslope diffusivity on fine levels, in m2/yr. The level-0 value stands in for relief that 1 km cells do not
        // resolve; fine levels resolve it, so they use a small physical value.
        double FineDiffusivity;
        // Channel head: a cell cuts where A S^2 passes ChannelHeadCM2 (steep ground starts channels at a small area), or
        // where A passes ChannelHeadKm2 (a large river cuts on any slope). Without it, every fine cell cuts a channel.
        double ChannelHeadCM2;
        double ChannelHeadKm2;
        bool GpuAmplify;
        double FoldGrowth;
        double AmpPlainsURel;
        int32_t AmpSeed;
        bool ValidationFull;
        // Runs the mass ledger: a GPU audit pass after each pass that changes the terrain, checked against the pass
        // contracts on the host, into audit.json. See the erosion README, "Audit ledger".
        bool Audit;
        // Bitmask of k_Layer* flags (--layers=uplift,fluvial,...), defaulting to k_LayerAll.
        uint32_t LayerMask;
        // When set, the program runs the FFT self-test into this folder and exits. See ErosionFft.hpp.
        std::optional<std::filesystem::path> FftSelftestDir;
        // the planet that the patch stored, or Earth
        planet::PlanetConstants World;
    };

    struct PatchData
    {
        int32_t Width;
        int32_t Height;
        double DxM;
        double OriginXM;
        double OriginYM;
        double WindX;
        double WindY;
        double SeaLevelTempC;
        std::vector<float> StartH;
        std::vector<float> InitialSediment;
        std::vector<float> InitialWear;
        std::vector<float> InitialIce;
        // How far the rock rose since the first level started.
        std::vector<float> InitialRise;
        // the lava on the old rock
        std::vector<LavaCell> InitialLava;
        std::vector<Eruption> Eruptions;
        // The time between the start of the first level and the start of this one.
        double StartYr{ 0.0 };
        // The layered cover on the basement when the first level started (m).
        std::vector<float> CoverM;
        std::vector<float> CoarseRefH;
        std::vector<float> SeafloorH;
        std::vector<float> UpliftRate;
        std::vector<float> SedSupply;
        // The coarse level's ground on the fine grid, constant over each coarse cell: frames x cells heights, with the
        // time of each frame since the fine level started. The last frame is the coarse level's end. Empty = no anchoring.
        std::vector<double> AnchorFrameYr;
        std::vector<std::vector<float>> AnchorFrameH;
        // The coarse level's ground at its end, with all of its silt.
        std::vector<float> AnchorEndGroundH;
        // Fine cells per anchor block side.
        int32_t AnchorBlockCells;
        // The path of the border ground on a fine level: border cell indices, frame times since the level started, and
        // frames x cells heights. Empty = the border does not move.
        std::vector<int32_t> EdgeCells;
        std::vector<double> EdgeFrameYr;
        std::vector<float> EdgeFrameH;
        std::vector<float> KMult;
        std::vector<float> Precip;
        std::vector<float> OceanBase;
        // Lowest sea level that floods each cell from the open ocean (PrepareOceanFloor). The GPU reads it as OceanBase.
        std::vector<float> MarineSpillH;
        // Water that enters across the patch border (m2 of drainage area). On a fine level: the first inflow frame.
        std::vector<float> EdgeInflow;
        // The water and sediment (m3/yr) that the coarse level sends across the border of a fine level (ConnectToParent):
        // the cells one in from the border, frame times since the level started, and frames x cells values. Empty =
        // EdgeInflow does not change and no sediment enters.
        std::vector<int32_t> InflowCells;
        std::vector<double> InflowFrameYr;
        std::vector<float> InflowFrameM2;
        std::vector<float> InflowFrameSedM3Yr;
        // The same for ice (m3/yr); empty = no ice enters.
        std::vector<float> InflowFrameIceM3Yr;
        // The land border cells, and frames x cells values: the water that the coarse level sends out there, less the most
        // that comes in nearby. A border cell is an outlet only while this is positive.
        std::vector<int32_t> OutletCells;
        std::vector<float> OutletFrameM2;
        // The water level of a large lake of the coarse level that stands at an outlet cell, or k_NoLakeM: frames x cells.
        std::vector<float> OutletFrameLakeM;
        InheritedLakes ParentLakes;
        std::vector<float> FoldStrikeEast;
        std::vector<float> FoldStrikeNorth;
        std::vector<float> BandStrength;
        std::vector<float> FoldWavelengthKm;
        // how fast the folds of the rock layers rise and sink, if all of the squeeze of the crust went into folds
        std::vector<float> FoldGrowthMPerYr;
        std::vector<float> BasinFillKm;
        // The rain of the coarse level on the fine grid, with the time of each frame since the fine level started. The fine
        // level's base rain follows it. Empty = the rain does not change.
        std::vector<double> RainFrameYr;
        std::vector<std::vector<float>> RainFrames;
        // The isostatic rise of the coarse level, and the rock that erosion took off it, in metres, with the time of each
        // frame since the fine level started. Empty on the first level.
        std::vector<double> ReboundFrameYr;
        std::vector<std::vector<float>> ReboundFrames;
        std::vector<std::vector<float>> RemovedFrames;
        // Cell size of the level above, 0 on the first level. Its rain already holds the mountains that it resolves.
        double ParentDxM;
        std::vector<float> OctaveWave;
        bool HasStrata;
        // one model for each terrane, and the model of each cell; one empty model without strata
        std::vector<geo::StrataGpuModel> StrataModels;
        std::vector<uint32_t> StrataIndex;
        // band noise, metres to an old fault, lift of the cover's layers in metres (patch README, "Fields along the folds")
        std::vector<float> BandNoise;
        std::vector<float> FaultM;
        // the share of the softness of old faults that is left; empty = all of it
        std::vector<float> FaultFresh;
        // Rock that the planet wore off (km), and the metamorphic grade at the bottom of the crust. Both empty = the basement has one
        // strength at every depth.
        std::vector<float> WornKm;
        std::vector<float> BottomGrade;
        // log10 of the joints per metre in the basement; empty = no cracks
        std::vector<float> CracksLog10;
        // The parts of the cover from the top: basin fill, then lava (m). Both empty = the layers of the terrane are all of the cover.
        std::vector<float> CoverFillM;
        std::vector<float> CoverLavaM;
        std::vector<float> LayerLiftM;
    };

    struct PerturbGraphConfig
    {
        int32_t Width;
        int32_t Height;
        int32_t CellCount;
        double PerturbM;
        double SeaLevelOffsetM;
        double DxM;
        double SigmaPerturbPx;
        int32_t PerturbOctaves;
        double OriginXM;
        double OriginYM;
        double StartReliefM;
        bool WorldNoise;
    };

    struct CascadeSdfConfig
    {
        int32_t Width;
        int32_t Height;
    };

    struct CascadeUpsampleConfig
    {
        int32_t CoarseWidth;
        int32_t CoarseHeight;
        int32_t FineWidth;
        int32_t FineHeight;
        double X0;
        double Y0;
        double InvZoom;
        float ClampMin;
        bool HasClampMin;
        // Catmull-Rom instead of the B-spline. For heights, where the B-spline's blur costs relief.
        bool Interpolate;
        double OriginXM;
        double OriginYM;
        double FineDxM;
        // Moves the place that each fine cell reads by noise with wavelengths in this range (README, "Bent ground").
        double CoarsestBendM;
        double FinestBendM;
        double BendStrength;
    };

    struct GraphConfig
    {
        int32_t Width;
        int32_t Height;
        int32_t CellCount;
        int32_t FillPasses;
        int32_t AreaPasses;
        int32_t StreamPasses;
        int32_t DiffuseSubsteps;
        int32_t TalusPasses;
        int32_t LateralPasses;
        int32_t CoastalPasses;
        int32_t GlacialPasses;
        bool EnableAmplify;
        int32_t StrataModelCount{ 1 };
        bool EnableFluvial{ true };
        bool EnableDiffuse{ true };
        bool EnableTalus{ true };
        // S1 sediment transport: on when fluvial runs and DepositionG > 0.
        bool EnableTransport{ false };
        bool EnableOrographic{ false };
        int32_t OroFftSize{ 1024 };
        float OroDxEffXM{ 1000.0f };
        float OroDxEffYM{ 1000.0f };
        float OroWindMsX{ 12.0f };
        float OroWindMsY{ 0.0f };
        float OroTauS{ 1000.0f };
        float OroNm{ 0.005f };
        float OroHwM{ 2500.0f };
        float OroStrength{ 0.0f };
        float OroMinPrecip{ 0.15f };
        float OroPadRefH{ 0.0f };
        // Standard width of the ground that the level above resolves; only finer ground makes rain here. 0 = all of it.
        float OroParentM{ 0.0f };
        bool EnableAudit{ false };
        // Ledger rows: the amplify pre-pass (row 0) and one row per step.
        int32_t AuditRows{ 0 };
    };

    namespace Keys
    {
        constexpr loom::ResourceKey<loom::Buffer> Uniforms{ "Erosion.Uniforms" };
        constexpr loom::ResourceKey<loom::Buffer> StrataModel{ "Erosion.StrataModel" };
        constexpr loom::ResourceKey<loom::Buffer> StrataIndex{ "Erosion.StrataIndex" };
        constexpr loom::ResourceKey<loom::Buffer> RockStructure{ "Erosion.RockStructure" };
        constexpr loom::ResourceKey<loom::Buffer> UpliftRate{ "Erosion.UpliftRate" };
        constexpr loom::ResourceKey<loom::Buffer> SedSupply{ "Erosion.SedSupply" };
        constexpr loom::ResourceKey<loom::Buffer> AnchorU{ "Erosion.AnchorU" };
        constexpr loom::ResourceKey<loom::Buffer> LakeWater{ "Erosion.LakeWater" };
        constexpr loom::ResourceKey<loom::Buffer> LakeState{ "Erosion.LakeState" };
        constexpr loom::ResourceKey<loom::Buffer> LakeRecv{ "Erosion.LakeRecv" };
        constexpr loom::ResourceKey<loom::Buffer> LakeLoss{ "Erosion.LakeLoss" };
        constexpr loom::ResourceKey<loom::Buffer> BareWater{ "Erosion.BareWater" };
        constexpr loom::ResourceKey<loom::Buffer> LakeSed{ "Erosion.LakeSed" };
        constexpr loom::ResourceKey<loom::Buffer> LakeFill{ "Erosion.LakeFill" };
        constexpr loom::ResourceKey<loom::Buffer> LakeEpoch{ "Erosion.LakeEpoch" };
        constexpr loom::ResourceKey<loom::Buffer> KMult{ "Erosion.KMult" };
        constexpr loom::ResourceKey<loom::Buffer> Precip{ "Erosion.Precip" };
        constexpr loom::ResourceKey<loom::Buffer> PrecipBase{ "Erosion.PrecipBase" };
        constexpr loom::ResourceKey<loom::Buffer> OroFftData{ "Erosion.OroFftData" };
        constexpr loom::ResourceKey<loom::Buffer> OroRawP{ "Erosion.OroRawP" };
        constexpr loom::ResourceKey<loom::Buffer> OroNormTile{ "Erosion.OroNormTile" };
        constexpr loom::ResourceKey<loom::Buffer> OceanBase{ "Erosion.OceanBase" };
        constexpr loom::ResourceKey<loom::Buffer> EdgeInflow{ "Erosion.EdgeInflow" };
        constexpr loom::ResourceKey<loom::Buffer> IceInflow{ "Erosion.IceInflow" };
        constexpr loom::ResourceKey<loom::Buffer> CoarseRefH{ "Erosion.CoarseRefH" };

        constexpr loom::ResourceKey<loom::Buffer> BedrockH{ "Erosion.BedrockH" };
        constexpr loom::ResourceKey<loom::Buffer> BedrockB{ "Erosion.BedrockB" };
        constexpr loom::ResourceKey<loom::Buffer> SedimentH{ "Erosion.SedimentH" };
        constexpr loom::ResourceKey<loom::Buffer> SedimentB{ "Erosion.SedimentB" };
        constexpr loom::ResourceKey<loom::Buffer> IceH{ "Erosion.IceH" };
        constexpr loom::ResourceKey<loom::Buffer> IceB{ "Erosion.IceB" };
        constexpr loom::ResourceKey<loom::Buffer> WearH{ "Erosion.WearH" };
        constexpr loom::ResourceKey<loom::Buffer> RockRise{ "Erosion.RockRise" };
        constexpr loom::ResourceKey<loom::Buffer> CoverThickness{ "Erosion.CoverThickness" };
        constexpr loom::ResourceKey<loom::Buffer> RockDepth{ "Erosion.RockDepth" };
        constexpr loom::ResourceKey<loom::Buffer> RockCracks{ "Erosion.RockCracks" };
        constexpr loom::ResourceKey<loom::Buffer> LavaFlux{ "Erosion.LavaFlux" };
        constexpr loom::ResourceKey<loom::Buffer> Lava{ "Erosion.Lava" };
        constexpr loom::ResourceKey<loom::Buffer> SedProvenance{ "Erosion.SedProvenance" };
        constexpr loom::ResourceKey<loom::Buffer> TransportDist{ "Erosion.TransportDist" };

        constexpr loom::ResourceKey<loom::Buffer> WaterH{ "Erosion.WaterH" };
        constexpr loom::ResourceKey<loom::Buffer> WaterB{ "Erosion.WaterB" };
        constexpr loom::ResourceKey<loom::Buffer> DrainArea{ "Erosion.DrainArea" };
        constexpr loom::ResourceKey<loom::Buffer> DrainAreaB{ "Erosion.DrainAreaB" };
        constexpr loom::ResourceKey<loom::Buffer> IceFlux{ "Erosion.IceFlux" };
        constexpr loom::ResourceKey<loom::Buffer> IceFluxB{ "Erosion.IceFluxB" };
        constexpr loom::ResourceKey<loom::Buffer> IceReceiver{ "Erosion.IceReceiver" };
        constexpr loom::ResourceKey<loom::Buffer> IceMfdWeights{ "Erosion.IceMfdWeights" };

        constexpr loom::ResourceKey<loom::Buffer> TotalH{ "Erosion.TotalH" };
        constexpr loom::ResourceKey<loom::Buffer> Receiver{ "Erosion.Receiver" };
        constexpr loom::ResourceKey<loom::Buffer> MfdWeights{ "Erosion.MfdWeights" };
        constexpr loom::ResourceKey<loom::Buffer> StreamH{ "Erosion.StreamH" };
        constexpr loom::ResourceKey<loom::Buffer> FluvialCut{ "Erosion.FluvialCut" };
        constexpr loom::ResourceKey<loom::Buffer> LateralCut{ "Erosion.LateralCut" };
        constexpr loom::ResourceKey<loom::Buffer> SedFlux{ "Erosion.SedFlux" };
        constexpr loom::ResourceKey<loom::Buffer> SedFluxB{ "Erosion.SedFluxB" };
        constexpr loom::ResourceKey<loom::Buffer> RockProps{ "Erosion.RockProps" };
        constexpr loom::ResourceKey<loom::Buffer> RockLayer{ "Erosion.RockLayer" };
        constexpr loom::ResourceKey<loom::Buffer> StepState{ "Erosion.StepState" };
        constexpr loom::ResourceKey<loom::Buffer> AuditPrev{ "Erosion.AuditPrev" };
        constexpr loom::ResourceKey<loom::Buffer> AuditPartial{ "Erosion.AuditPartial" };
        constexpr loom::ResourceKey<loom::Buffer> AuditLedger{ "Erosion.AuditLedger" };

        constexpr loom::ResourceKey<loom::Buffer> AmpUniforms{ "Erosion.AmpUniforms" };
        constexpr loom::ResourceKey<loom::Buffer> AmpBandStrength{ "Erosion.AmpBandStrength" };
        constexpr loom::ResourceKey<loom::Buffer> AmpFoldGrowth{ "Erosion.AmpFoldGrowth" };
        constexpr loom::ResourceKey<loom::Buffer> AmpBasinFill{ "Erosion.AmpBasinFill" };
        constexpr loom::ResourceKey<loom::Buffer> AmpRaw{ "Erosion.AmpRaw" };
        constexpr loom::ResourceKey<loom::Buffer> AmpBlurA{ "Erosion.AmpBlurA" };
        constexpr loom::ResourceKey<loom::Buffer> AmpMaskA{ "Erosion.AmpMaskA" };
        constexpr loom::ResourceKey<loom::Buffer> AmpDelta{ "Erosion.AmpDelta" };

        constexpr loom::ResourceKey<loom::Buffer> PerturbAccum{ "Erosion.PerturbAccum" };
        constexpr loom::ResourceKey<loom::Buffer> PerturbStats{ "Erosion.PerturbStats" };
        constexpr loom::ResourceKey<loom::Buffer> PerturbMaxBits{ "Erosion.PerturbMaxBits" };
        constexpr loom::ResourceKey<loom::Buffer> PerturbTmp{ "Erosion.PerturbTmp" };
        constexpr loom::ResourceKey<loom::Buffer> PerturbOctave{ "Erosion.PerturbOctave" };
        constexpr loom::ResourceKey<loom::Buffer> PerturbPartial{ "Erosion.PerturbPartial" };

        constexpr loom::ResourceKey<loom::Buffer> CascadeEdtV{ "Erosion.CascadeEdtV" };
        constexpr loom::ResourceKey<loom::Buffer> CascadeEdtZ{ "Erosion.CascadeEdtZ" };
        constexpr loom::ResourceKey<loom::Buffer> CascadeDistA{ "Erosion.CascadeDistA" };
        constexpr loom::ResourceKey<loom::Buffer> CascadeDistB{ "Erosion.CascadeDistB" };
        constexpr loom::ResourceKey<loom::Buffer> CascadeMaskIn{ "Erosion.CascadeMaskIn" };
        constexpr loom::ResourceKey<loom::Buffer> CascadeTmp{ "Erosion.CascadeTmp" };
        constexpr loom::ResourceKey<loom::Buffer> CascadeSdfOut{ "Erosion.CascadeSdfOut" };
        constexpr loom::ResourceKey<loom::Buffer> CascadeCoarseIn{ "Erosion.CascadeCoarseIn" };
        constexpr loom::ResourceKey<loom::Buffer> CascadeFineOut{ "Erosion.CascadeFineOut" };

        constexpr loom::SequenceKey MainSequence{ "Erosion.MainSequence" };
        constexpr loom::PassGroupKey AmplifyGroup{ "Erosion.AmplifyGroup" };
        constexpr loom::PassGroupKey OrographicGroup{ "Erosion.OrographicGroup" };
        constexpr loom::PassGroupKey StepGroup{ "Erosion.StepGroup" };
        constexpr loom::PassGroupKey PerturbGroup{ "Erosion.PerturbGroup" };
        constexpr loom::PassGroupKey CascadeSdfGroup{ "Erosion.CascadeSdfGroup" };
        constexpr loom::PassGroupKey CascadeUpsampleGroup{ "Erosion.CascadeUpsampleGroup" };
    }
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_TYPES_HPP
