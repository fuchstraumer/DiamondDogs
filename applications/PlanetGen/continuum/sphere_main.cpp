#include "CommandBuffer.hpp"
#include "CommandPool.hpp"
#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "Declarations.hpp"
#include "Device.hpp"
#include "DeviceConfig.hpp"
#include "DeviceStage.hpp"
#include "Fence.hpp"
#include "FrameCapture.hpp"
#include "FramePlan.hpp"
#include "GpuTimers.hpp"
#include "GraphBuilder.hpp"
#include "HeadlessBoot.hpp"
#include "Healpix.hpp"
#include "ImageDataFormats.hpp"
#include "LoadedBundle.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "Queue.hpp"
#include "ResourceContext.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiFlags.hpp"
#include "RhiResourceFlags.hpp"
#include "RhiResult.hpp"
#include "RhiSystem.hpp"
#include "SequenceBuilder.hpp"
#include "ShaderBundle.hpp"
#include "ShaderLibrary.host.hpp"
#include "SpineNeeds.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <queue>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace
{
    namespace shaders = planet_continuum_shaders;
    using UniformsHost = shaders::SphereUniforms<shaders::CookProfile::Spirv, ::lodestone::LayoutRule::Std140>;
    using PrepForcePushParams = shaders::ContinuumSphere::PrepForceCS::Params<shaders::CookProfile::Spirv>;
    using PostSolvePushParams = shaders::ContinuumSphere::PostSolveStrainCS::Params<shaders::CookProfile::Spirv>;
    using ReduceFinishParams = shaders::ContinuumSphere::ReduceNormFinishCS::Params<shaders::CookProfile::Spirv>;
    using AdvectApplyPushParams = shaders::ContinuumSphere::AdvectApplyCS::Params<shaders::CookProfile::Spirv>;
    using PlumePushParams = shaders::ContinuumSphere::PlumeDepositCS::Params<shaders::CookProfile::Spirv>;
    using RenderSheetPushParams = shaders::ContinuumSphere::RenderSheetCS::Params<shaders::CookProfile::Spirv>;
    using GalJacobiFineParams = shaders::ContinuumSphere::GalJacobiFineCS::Params<shaders::CookProfile::Spirv>;
    using GalUpdateParams = shaders::ContinuumSphere::GalUpdateCS::Params<shaders::CookProfile::Spirv>;
    using GalProbeSetParams = shaders::ContinuumSphere::GalProbeSetCS::Params<shaders::CookProfile::Spirv>;
    using GalProbeScatterParams = shaders::ContinuumSphere::GalProbeScatterCS::Params<shaders::CookProfile::Spirv>;
    using DotFinishParams = shaders::ContinuumSphere::DotFinishCS::Params<shaders::CookProfile::Spirv>;
    using BicgScalarsParams = shaders::ContinuumSphere::BicgScalarsCS::Params<shaders::CookProfile::Spirv>;

    constexpr uint64_t k_TimeoutNs = 30'000'000'000ull;
    constexpr int32_t k_FrameSlots = 2;
    constexpr int32_t k_PtBatchSize = 32;
    constexpr int32_t k_ReduceThreads = 256;
    constexpr uint32_t k_EdgeSignMask = 0x80000000u;

    constexpr uint32_t k_SheetWidth = 1536u;
    constexpr uint32_t k_SheetHeight = 768u;

    // Physical constants (Earth baseline, units: km, My, km/My, 1/My)
    constexpr double k_PlanetRadiusKm = 6371.0;
    constexpr double k_GravityMPerS2 = 9.81;
    constexpr double k_RhoCrustKgPerM3 = 2800.0;
    constexpr double k_RhoMantleKgPerM3 = 3300.0;
    constexpr double k_EffectiveBasalDragPaSPerM = 5.0e15;
    constexpr double k_SecondsPerMy = 3.15576e13;

    constexpr double k_T0Km = 36.0;
    constexpr double k_EpsKm = 0.5;
    // Stretching factor at which the whole crust is brittle (3 to 5; Perez-Gussinye and Reston 2001).
    constexpr double k_RuptureStretchFactor = 4.0;

    // noise_earth seeding (shape inputs; the README explains them). Frequencies are per unit sphere radius.
    constexpr double k_NoiseLandFraction = 0.30;
    constexpr double k_NoiseCoastRampKm = 260.0;
    constexpr double k_NoiseGain = 0.5;
    constexpr double k_NoiseLacunarity = 2.07;
    constexpr double k_NoiseWarpFreq = 2.2;
    constexpr double k_NoiseWarpAmp = 0.48;
    constexpr int32_t k_NoiseWarpOctaves = 3;
    constexpr double k_NoiseMacroFreq = 1.7;
    constexpr int32_t k_NoiseMacroOctaves = 4;
    constexpr double k_NoiseDetailFreq = 4.5;
    constexpr int32_t k_NoiseDetailOctaves = 3;
    constexpr double k_NoiseMacroWeight = 0.72;
    constexpr double k_NoiseProvinceFreq = 4.0;
    constexpr int32_t k_NoiseProvinceOctaves = 3;
    constexpr double k_ExWKm = 10.0;
    constexpr double k_Argand = 3.0;
    constexpr double k_LithosphereKm = 100.0;
    constexpr double k_ArgandU0 = 50.0;
    constexpr double k_LminKm = 28.867513459481287;
    constexpr double k_EdotYPerMy = 0.04;
    constexpr double k_AFloor = 1e-6 / 0.06;
    constexpr double k_TauEMy = 0.45 / std::numbers::ln2;
    constexpr double k_LwKm = 200.0;
    constexpr double k_ThincBeta = 1.5;
    constexpr double k_ThincSeaKm = 28.0;
    constexpr double k_ChannelHMaxKm = 15.0;
    constexpr double k_ChannelMuPaS = 1e19;
    constexpr double k_ChannelOnsetKm = 35.0;
    constexpr double k_ChannelRecvLoKm = 28.0;
    constexpr double k_ChannelRecvHiKm = 30.0;
    constexpr double k_ElevPerT = 1.0 - (k_RhoCrustKgPerM3 / k_RhoMantleKgPerM3);
    constexpr double k_OceanFloorKm = -4.0;
    constexpr double k_PlumeRampLoKm = 20.0;
    constexpr double k_PlumeRampWidthKm = 8.0;
    constexpr double k_DriveSpeedKmPerMy = 50.0;

    // Multigrid-preconditioned BiCGStab (continuum/README.md, "Velocity solve"). The numbers are numerical, tested in
    // scripts/continuum/mg_sphere_proto.py: the coarsest sweep count does not change the iteration count (4 to 60).
    // The coarsest level is order 1 (48 cells), solved directly by GalDirectCS
    constexpr uint32_t k_MgCoarsestOrder = 1u;
    constexpr int32_t k_GalDirectCells = 48;
    constexpr uint32_t k_MgPreSweeps = 2u;
    constexpr uint32_t k_MgPostSweeps = 2u;
    // Block Jacobi damping on the Galerkin levels: 0.85 diverges on noise_earth seed 6 at order 6; 0.5 and 0.7 converge
    // alike (README "Galerkin multigrid")
    constexpr float k_GalJacobiOmega = 0.5f;
    constexpr uint32_t k_GalMaxColours = 64u;
    constexpr int32_t k_GalDirectThreads = 256;
    constexpr int32_t k_BicgRestartIters = 10;
    constexpr std::array<float, 4> k_MgProlongWeights{ 9.0f / 16.0f, 3.0f / 16.0f, 3.0f / 16.0f, 1.0f / 16.0f };
    constexpr int32_t k_BicgScalarCount = 16;
    constexpr uint32_t k_SlotRhoNew = 3u;
    constexpr uint32_t k_SlotR0V = 4u;
    constexpr uint32_t k_SlotTS = 5u;
    constexpr uint32_t k_SlotTT = 6u;
    constexpr uint32_t k_SlotRR = 7u;
    constexpr uint32_t k_SlotFF = 8u;

    constexpr bootstrap::BundleRequest k_Bundles[]
    {
        bootstrap::BundleRequest
        {
            .FileName = "ShaderLibrary.ldmanifest",
            .BuildTreePath = PLANET_CONTINUUM_MANIFEST,
            .Profile = rhi::k_SpirvProfileName,
        },
    };

    // Graph resource keys
    constexpr loom::ResourceKey<loom::Buffer> ParamsKey{ "Sphere.Params" };
    constexpr loom::ResourceKey<loom::Buffer> CellPosKey{ "Sphere.CellPos" };
    constexpr loom::ResourceKey<loom::Buffer> CellEdgesKey{ "Sphere.CellEdges" };
    constexpr loom::ResourceKey<loom::Buffer> EdgeCellsKey{ "Sphere.EdgeCells" };
    constexpr loom::ResourceKey<loom::Buffer> EdgeNormalLenKey{ "Sphere.EdgeNormalLen" };
    constexpr loom::ResourceKey<loom::Buffer> EdgeMidDistKey{ "Sphere.EdgeMidDist" };

    constexpr loom::ResourceKey<loom::Buffer> ThicknessKey{ "Sphere.Thickness" };
    constexpr loom::ResourceKey<loom::Buffer> VolcKey{ "Sphere.Volc" };
    constexpr loom::ResourceKey<loom::Buffer> TraitKey{ "Sphere.Trait" };
    constexpr loom::ResourceKey<loom::Buffer> EdotKey{ "Sphere.Edot" };
    constexpr loom::ResourceKey<loom::Buffer> DriveAKey{ "Sphere.DriveA" };
    constexpr loom::ResourceKey<loom::Buffer> DriveBKey{ "Sphere.DriveB" };
    constexpr loom::ResourceKey<loom::Buffer> VelKey{ "Sphere.Vel" };
    constexpr loom::ResourceKey<loom::Buffer> PtDvKey{ "Sphere.PtDv" };
    constexpr loom::ResourceKey<loom::Buffer> NormResultKey{ "Sphere.NormResult" };

    constexpr loom::ResourceKey<loom::Buffer> CellCoeffKey{ "Sphere.CellCoeff" };
    constexpr loom::ResourceKey<loom::Buffer> CellForceKey{ "Sphere.CellForce" };
    constexpr loom::ResourceKey<loom::Buffer> CellGradKey{ "Sphere.CellGrad" };
    constexpr loom::ResourceKey<loom::Buffer> GalColourKey{ "Sphere.GalColour" };
    constexpr loom::ResourceKey<loom::Buffer> GalProbeXKey{ "Sphere.GalProbeX" };
    constexpr loom::ResourceKey<loom::Buffer> GalProbeYKey{ "Sphere.GalProbeY" };
    constexpr loom::ResourceKey<loom::Buffer> EdgeTractionKey{ "Sphere.EdgeTraction" };
    constexpr loom::ResourceKey<loom::Buffer> PartialNormKey{ "Sphere.PartialNorm" };
    constexpr loom::ResourceKey<loom::Buffer> SmoothAKey{ "Sphere.SmoothA" };
    constexpr loom::ResourceKey<loom::Buffer> SmoothBKey{ "Sphere.SmoothB" };
    constexpr loom::ResourceKey<loom::Buffer> AdvectGradKey{ "Sphere.AdvectGrad" };
    constexpr loom::ResourceKey<loom::Buffer> AdvectRangeKey{ "Sphere.AdvectRange" };
    constexpr loom::ResourceKey<loom::Buffer> EdgeFluxKey{ "Sphere.EdgeFlux" };
    constexpr loom::ResourceKey<loom::Buffer> ScaleKey{ "Sphere.Scale" };
    constexpr loom::ResourceKey<loom::Buffer> ThicknessStage1Key{ "Sphere.ThicknessStage1" };
    constexpr loom::ResourceKey<loom::Buffer> VolcStage1Key{ "Sphere.VolcStage1" };
    constexpr loom::ResourceKey<loom::Buffer> TraitStage1Key{ "Sphere.TraitStage1" };
    constexpr loom::ResourceKey<loom::Buffer> ThicknessScratchKey{ "Sphere.ThicknessScratch" };
    constexpr loom::ResourceKey<loom::Buffer> VolcScratchKey{ "Sphere.VolcScratch" };
    constexpr loom::ResourceKey<loom::Buffer> TraitScratchKey{ "Sphere.TraitScratch" };

    constexpr loom::ResourceKey<loom::Image> SheetImageKey{ "Sphere.SheetImage" };

    constexpr loom::ResourceKey<loom::Buffer> BicgScalarsKey{ "Sphere.BicgScalars" };
    constexpr loom::ResourceKey<loom::Buffer> BiRKey{ "Sphere.BiR" };
    constexpr loom::ResourceKey<loom::Buffer> BiR0Key{ "Sphere.BiR0" };
    constexpr loom::ResourceKey<loom::Buffer> BiPKey{ "Sphere.BiP" };
    constexpr loom::ResourceKey<loom::Buffer> BiVKey{ "Sphere.BiV" };
    constexpr loom::ResourceKey<loom::Buffer> BiSKey{ "Sphere.BiS" };
    constexpr loom::ResourceKey<loom::Buffer> BiTKey{ "Sphere.BiT" };
    constexpr loom::ResourceKey<loom::Buffer> BiPhKey{ "Sphere.BiPh" };
    constexpr loom::ResourceKey<loom::Buffer> BiShKey{ "Sphere.BiSh" };

    constexpr loom::SequenceKey MainSequence{ "Sphere.Main" };
    constexpr loom::PassGroupKey PrepGroup{ "Sphere.Group.Prep" };
    constexpr loom::PassGroupKey PtBatchGroup{ "Sphere.Group.PtBatch" };
    constexpr loom::PassGroupKey VelAndEdotGroup{ "Sphere.Group.VelAndEdot" };
    constexpr loom::PassGroupKey TransportGroup{ "Sphere.Group.Transport" };
    constexpr loom::PassGroupKey RenderSheetGroup{ "Sphere.Group.RenderSheet" };
    constexpr loom::PassGroupKey MgSetupGroup{ "Sphere.Group.MgSetup" };
    constexpr loom::PassGroupKey BicgInitGroup{ "Sphere.Group.BicgInit" };
    constexpr loom::PassGroupKey BicgIterGroup{ "Sphere.Group.BicgIter" };
    constexpr loom::PassGroupKey SolveFinalGroup{ "Sphere.Group.SolveFinal" };

    constexpr loom::ParamsKey<PrepForcePushParams> PrepForcePushKey{ "Sphere.PrepForcePush" };
    constexpr loom::ParamsKey<PostSolvePushParams> PostSolvePushKey{ "Sphere.PostSolvePush" };
    constexpr loom::ParamsKey<PlumePushParams> PlumePushKey{ "Sphere.PlumePush" };
    constexpr loom::ParamsKey<RenderSheetPushParams> RenderSheetPushKey{ "Sphere.RenderSheetPush" };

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

    struct Vec3d
    {
        double X;
        double Y;
        double Z;
    };

    struct SpherePlumeSpec
    {
        Vec3d Dir;
        double SigmaKm;
        double PeakRateKmPerMy;
        double PeriodMy;
        double OnMy;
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
        rhi::ValidationLayers Validation;
        bool TraitsEnabled;
        bool ThincEnabled;
        bool DumpRawFrames;
        int32_t DumpSolveStep;
        double SpanMyOverride;
        double CaptureEveryMy;
        double BasalDragPaSPerM;
        uint32_t Seed;
        double LandFraction;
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
        std::vector<float> DriveA; // 4 floats/cell
        std::vector<float> DriveB; // 4 floats/cell
        std::vector<SpherePlumeSpec> Plumes;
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
        std::vector<uint32_t> Colour;                          // level 0: probe colour of each cell
        uint32_t ColourCount;
    };

    struct GraphConfig
    {
        int32_t CellCount;
        int32_t EdgeCount;
        int32_t SmoothSweeps;
        int32_t ChannelSubsteps;
        int32_t PartialCount;
        uint32_t SheetWidth;
        uint32_t SheetHeight;
        std::vector<int32_t> LevelCells;
        std::vector<int32_t> LevelEdges;
        std::vector<int32_t> LevelRestrictEntries;
        std::vector<int32_t> LevelGalEntries;
        uint32_t ProbeColours;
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
        loom::ResourceKey<loom::Buffer> GalRowStart;
        loom::ResourceKey<loom::Buffer> GalCols;
        loom::ResourceKey<loom::Buffer> GalBlocks;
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
        GraphicsResource Thickness;
        GraphicsResource Volc;
        GraphicsResource Trait;
        GraphicsResource Edot;
        GraphicsResource DriveA;
        GraphicsResource DriveB;
        GraphicsResource Vel;
        GraphicsResource PtDv;
        GraphicsResource NormResult;
        GraphicsResource NormReadback;
        GraphicsResource CellReadback;
    };

    struct StepTimings
    {
        double PrepMs;
        double PtMs;
        double VelMs;
        double TransportMs;
        double RenderMs;
    };

    // Anonymous helper declarations (defined at the bottom of the file)
    Vec3d Add3(Vec3d a, Vec3d b) noexcept;
    Vec3d Sub3(Vec3d a, Vec3d b) noexcept;
    Vec3d Scale3(Vec3d a, double s) noexcept;
    double Dot3(Vec3d a, Vec3d b) noexcept;
    Vec3d Cross3(Vec3d a, Vec3d b) noexcept;
    double Len3(Vec3d a) noexcept;
    Vec3d Norm3(Vec3d a) noexcept;
    Vec3d ProjectTangent3(Vec3d v, Vec3d r) noexcept;
    double GeodesicKm(Vec3d a, Vec3d b) noexcept;
    bool ParseOptions(std::span<char* const> arguments, RunOptions& out_options);
    SphereMeshData BuildSphereMesh(uint32_t order);
    SphereSceneData BuildSphereScene(SphereSceneKind kind,
                                     const SphereMeshData& mesh,
                                     bool traits_enabled,
                                     double span_my_override,
                                     double capture_every_my,
                                     uint32_t seed,
                                     double land_fraction);
    uint64_t MixSeed64(uint64_t state) noexcept;
    double ValueNoise3D(double x, double y, double z, uint32_t seed) noexcept;
    double Fbm3D(Vec3d p, uint32_t seed, int32_t octaves) noexcept;
    void SeedNoiseContinents(const SphereMeshData& mesh,
                             uint32_t seed,
                             double land_fraction,
                             bool traits_enabled,
                             SphereSceneData& scene);
    std::vector<int32_t> BuildCaptureSteps(int32_t total_steps, double dt_my, double capture_every_my);
    double ComputeWaterVolumeForSeaLevel(std::span<const float> thickness, double cell_area_km2, double sea_level_km) noexcept;
    double SolveSeaLevelForWaterVolume(std::span<const float> thickness, double cell_area_km2, double target_water_vol) noexcept;
    double SolveInitialSeaLevelForLandFraction(std::span<const float> thickness, double target_land_frac) noexcept;
    double PlumeOnTime(double t0, double t1, double period_my, double on_my) noexcept;
    UniformsHost MakeUniforms(const SphereMeshData& mesh,
                              const SphereSceneData& scene,
                              const RunOptions& options,
                              int32_t smooth_sweeps,
                              int32_t channel_substeps);
    MultigridData BuildMultigridData(const SphereMeshData& fine);
    void BuildGalerkinPatterns(const SphereMeshData& fine, MultigridData& data);
    void AppendCellNeighbours(const SphereMeshData& mesh, uint32_t cell, std::vector<uint32_t>& out);
    void BuildGraph(loom::GraphBuilder& graph, const GraphConfig& cfg, std::vector<MgLevelKeys>& out_level_keys);
    void PrintDiagnostics(const loom::CollectingSink& sink);
    bool WaitAndDestroy(ResourceContext& resources, GraphicsResource handle);
    bool CreateAndSupplyBufferBytes(ResourceContext& resources,
                                    loom::Graph& graph,
                                    loom::ResourceKey<loom::Buffer> key,
                                    std::span<const std::byte> initial_bytes,
                                    std::string_view name,
                                    GraphicsResource& out_handle);
    bool CreateAndSupplyUniformBuffer(ResourceContext& resources,
                                      loom::Graph& graph,
                                      loom::ResourceKey<loom::Buffer> key,
                                      const UniformsHost& initial,
                                      GraphicsResource& out_handle);
    bool CreateReadbackBuffer(ResourceContext& resources,
                              uint64_t byte_size,
                              std::string_view name,
                              GraphicsResource& out_handle);
    bool TickGroup(loom::Graph& graph,
                   ResourceContext& resources,
                   loom::PassGroupKey group,
                   double& out_gpu_ms);
    bool ReadbackFloats(ResourceContext& resources,
                        const loom::Graph& graph,
                        GraphicsResource src,
                        GraphicsResource staging,
                        std::span<float> dst);
    bool CaptureSheetPng(const rhi::Device& device,
                         capture::FrameCapture& frame_capture,
                         GraphicsResource sheet_image,
                         uint32_t width,
                         uint32_t height,
                         const std::string& name);
    bool WriteBinaryFloats(const std::filesystem::path& path, std::span<const float> values);
    bool DumpSolveState(ResourceContext& resources,
                        const loom::Graph& graph,
                        const SimBuffers& bufs,
                        const SphereMeshData& mesh,
                        const SphereSceneData& scene,
                        const UniformsHost& uniforms,
                        const std::filesystem::path& out_dir,
                        float drive_alpha,
                        int32_t pt_iters,
                        double rel_resid);
}

int main(int argc, char** argv)
{
    const std::span<char* const> arguments{ argv, static_cast<size_t>(argc) };
    RunOptions options
    {
        .Scene = SphereSceneKind::SpinPole,
        .Order = 6u,
        .OutDir = {},
        .PtTol = 1e-3f,
        .PtDamp = 0.90f,
        .PtCfl = 0.35f,
        .PtMaxIters = 2048,
        .Solver = SolverKind::Multigrid,
        .MgMaxIters = 40,
        .Validation = rhi::ValidationLayers::Full,
        .TraitsEnabled = true,
        .ThincEnabled = true,
        .DumpRawFrames = false,
        .DumpSolveStep = -1,
        .SpanMyOverride = 0.0,
        .CaptureEveryMy = 0.0,
        .BasalDragPaSPerM = k_EffectiveBasalDragPaSPerM,
        .Seed = 1u,
        .LandFraction = k_NoiseLandFraction,
    };

    if (!ParseOptions(arguments, options))
    {
        return 1;
    }

    const SphereMeshData mesh = BuildSphereMesh(options.Order);

    if (mesh.EdgeCount != 2 * mesh.CellCount)
    {
        std::cerr << std::format("PlanetContinuumSphere: bad edge count {} for {} cells\n",
                                 mesh.EdgeCount, mesh.CellCount);
        return 1;
    }

    const SphereSceneData scene = BuildSphereScene(options.Scene,
                                                   mesh,
                                                   options.TraitsEnabled,
                                                   options.SpanMyOverride,
                                                   options.CaptureEveryMy,
                                                   options.Seed,
                                                   options.LandFraction);
    const int32_t partialCount = (mesh.CellCount + k_ReduceThreads - 1) / k_ReduceThreads;

    const int32_t smoothSweeps = std::max(
        1,
        static_cast<int32_t>(std::ceil((k_LwKm * k_LwKm) / (2.0 * 0.18 * mesh.DxKm * mesh.DxKm))));
    const double hMeters = k_ChannelHMaxKm * 1000.0;
    const double kappaPerS = (k_RhoCrustKgPerM3 * k_GravityMPerS2) * (hMeters * hMeters * hMeters)
        / (12.0 * k_ChannelMuPaS);
    const double kFull = kappaPerS * 1e-6 * k_SecondsPerMy * k_ElevPerT;
    const int32_t channelSubsteps = std::max(
        1,
        static_cast<int32_t>(std::ceil(scene.DtMy * kFull / (0.18 * mesh.DxKm * mesh.DxKm))));

    if (mesh.Order < k_MgCoarsestOrder)
    {
        options.Solver = SolverKind::PseudoTransient;
    }

    const MultigridData mg = (options.Solver == SolverKind::Multigrid)
        ? BuildMultigridData(mesh)
        : MultigridData{ .LevelCount = 1, .ColourCount = 0u };
    std::vector<int32_t> levelCells{ mesh.CellCount };
    std::vector<int32_t> levelEdges{ mesh.EdgeCount };
    std::vector<int32_t> levelRestrictEntries{ 0 };
    std::vector<int32_t> levelGalEntries;

    for (const SphereMeshData& coarse : mg.CoarseMeshes)
    {
        levelCells.push_back(coarse.CellCount);
        levelEdges.push_back(coarse.EdgeCount);
        levelRestrictEntries.push_back(static_cast<int32_t>(mg.RestrictList[levelCells.size() - 1u].size() / 2u));
    }

    for (const std::vector<uint32_t>& cols : mg.GalCols)
    {
        levelGalEntries.push_back(static_cast<int32_t>(cols.size()));
    }

    if (options.Solver == SolverKind::Multigrid && levelCells.back() != k_GalDirectCells)
    {
        std::cerr << std::format("PlanetContinuumSphere: coarsest level has {} cells, GalDirectCS needs {}\n",
                                 levelCells.back(), k_GalDirectCells);
        return 1;
    }

    if (options.Solver == SolverKind::Multigrid && mg.ColourCount >= k_GalMaxColours)
    {
        std::cerr << std::format("PlanetContinuumSphere: probe colouring needs more than {} colours\n", k_GalMaxColours);
        return 1;
    }

    const GraphConfig graphCfg
    {
        .CellCount = mesh.CellCount,
        .EdgeCount = mesh.EdgeCount,
        .SmoothSweeps = smoothSweeps,
        .ChannelSubsteps = channelSubsteps,
        .PartialCount = partialCount,
        .SheetWidth = k_SheetWidth,
        .SheetHeight = k_SheetHeight,
        .LevelCells = levelCells,
        .LevelEdges = levelEdges,
        .LevelRestrictEntries = levelRestrictEntries,
        .LevelGalEntries = levelGalEntries,
        .ProbeColours = mg.ColourCount,
    };

    HeadlessBoot boot{};
    bootstrap::DeviceConfig deviceConfig{};
    deviceConfig.Validation = options.Validation;

    if (!StartHeadlessBoot(boot, arguments, k_Bundles, bootstrap::ShaderObjectNeeds(), deviceConfig))
    {
        return 1;
    }

    loom::GraphBuilder builder{ "ContinuumSphere", "planet_continuum_shaders" };
    std::vector<MgLevelKeys> levelKeys;
    BuildGraph(builder, graphCfg, levelKeys);

    loom::CollectingSink sink{};
    const rhi::Device& device = *boot.Device.Rhi().GetDevice();
    const bootstrap::DeviceFilter filter = boot.Device.Filter();
    const loom::CompileInputs compileInputs
    {
        .Bundle = boot.Content.Bundles().front().Bundle,
        .Supports = filter.Supports,
        .SupportsUser = filter.User,
        .ShaderLimits = loom::ShaderLimitsOf(device),
        .Limits = loom::LayoutLimitsOf(device),
    };

    std::optional<loom::CompiledGraph> compiled = loom::Compile(builder, compileInputs, sink);

    if (!compiled.has_value())
    {
        std::cerr << "PlanetContinuumSphere: loom::Compile failed\n";
        PrintDiagnostics(sink);
        return 1;
    }

    ResourceContext& resources = boot.Gpu.Resources();
    const loom::RealizeInputs realizeInputs
    {
        .Resources = resources,
        .Device = device,
        .FrameSlots = k_FrameSlots,
        .Timestamps = loom::PassTimestamps::On,
        .Aliasing = loom::MemoryAliasing::On,
        .Sink = sink,
        .FrameTargets = {},
        .TargetSettleSeconds = 0.0,
    };

    loom::RealizeResult realized = loom::Graph::Realize(std::move(*compiled), realizeInputs);

    if (!realized.has_value())
    {
        std::cerr << "PlanetContinuumSphere: loom::Graph::Realize failed\n";
        PrintDiagnostics(sink);
        return 1;
    }

    std::unique_ptr<loom::Graph> graph = std::move(*realized);

    const std::vector<float> zeroCells(static_cast<size_t>(mesh.CellCount), 0.0f);
    const std::vector<float> zeroCellVec4(static_cast<size_t>(mesh.CellCount) * 4u, 0.0f);
    const std::vector<float> zeroNorm(1u, 0.0f);
    const UniformsHost initialUniforms = MakeUniforms(mesh, scene, options, smoothSweeps, channelSubsteps);

    SimBuffers bufs{};
    const bool created =
        CreateAndSupplyUniformBuffer(resources, *graph, ParamsKey, initialUniforms, bufs.Params) &&
        CreateAndSupplyBufferBytes(resources, *graph, CellPosKey, std::as_bytes(std::span{ mesh.CellPos }), "Sphere.CellPos", bufs.CellPos) &&
        CreateAndSupplyBufferBytes(resources, *graph, CellEdgesKey, std::as_bytes(std::span{ mesh.CellEdges }), "Sphere.CellEdges", bufs.CellEdges) &&
        CreateAndSupplyBufferBytes(resources, *graph, EdgeCellsKey, std::as_bytes(std::span{ mesh.EdgeCells }), "Sphere.EdgeCells", bufs.EdgeCells) &&
        CreateAndSupplyBufferBytes(resources, *graph, EdgeNormalLenKey, std::as_bytes(std::span{ mesh.EdgeNormalLen }), "Sphere.EdgeNormalLen", bufs.EdgeNormalLen) &&
        CreateAndSupplyBufferBytes(resources, *graph, EdgeMidDistKey, std::as_bytes(std::span{ mesh.EdgeMidDist }), "Sphere.EdgeMidDist", bufs.EdgeMidDist) &&
        CreateAndSupplyBufferBytes(resources, *graph, ThicknessKey, std::as_bytes(std::span{ scene.T0 }), "Sphere.Thickness", bufs.Thickness) &&
        CreateAndSupplyBufferBytes(resources, *graph, VolcKey, std::as_bytes(std::span{ zeroCells }), "Sphere.Volc", bufs.Volc) &&
        CreateAndSupplyBufferBytes(resources, *graph, TraitKey, std::as_bytes(std::span{ scene.Trait0 }), "Sphere.Trait", bufs.Trait) &&
        CreateAndSupplyBufferBytes(resources, *graph, EdotKey, std::as_bytes(std::span{ zeroCells }), "Sphere.Edot", bufs.Edot) &&
        CreateAndSupplyBufferBytes(resources, *graph, DriveAKey, std::as_bytes(std::span{ scene.DriveA }), "Sphere.DriveA", bufs.DriveA) &&
        CreateAndSupplyBufferBytes(resources, *graph, DriveBKey, std::as_bytes(std::span{ scene.DriveB }), "Sphere.DriveB", bufs.DriveB) &&
        CreateAndSupplyBufferBytes(resources, *graph, VelKey, std::as_bytes(std::span{ zeroCellVec4 }), "Sphere.Vel", bufs.Vel) &&
        CreateAndSupplyBufferBytes(resources, *graph, PtDvKey, std::as_bytes(std::span{ zeroCellVec4 }), "Sphere.PtDv", bufs.PtDv) &&
        CreateAndSupplyBufferBytes(resources, *graph, NormResultKey, std::as_bytes(std::span{ zeroNorm }), "Sphere.NormResult", bufs.NormResult) &&
        CreateReadbackBuffer(resources, sizeof(float), "Sphere.NormReadback", bufs.NormReadback) &&
        CreateReadbackBuffer(resources, sizeof(float) * static_cast<uint64_t>(mesh.CellCount), "Sphere.CellReadback", bufs.CellReadback);

    // Multigrid level buffers: coarse meshes and their uniforms, transfer tables, and the BiCGStab scalars
    std::vector<GraphicsResource> mgImports;
    GraphicsResource bicgScalars{};
    GraphicsResource bicgScalarsReadback{};
    bool mgCreated = true;

    const auto supplyBytes = [&](loom::ResourceKey<loom::Buffer> key, std::span<const std::byte> bytes, const std::string& name)
    {
        GraphicsResource handle{};
        mgCreated = mgCreated && CreateAndSupplyBufferBytes(resources, *graph, key, bytes, name, handle);
        mgImports.push_back(handle);
    };

    for (size_t level = 0; level < levelKeys.size(); ++level)
    {
        const MgLevelKeys& keys = levelKeys[level];

        if (level > 0u)
        {
            const SphereMeshData& coarse = mg.CoarseMeshes[level - 1u];
            const UniformsHost levelUniforms = MakeUniforms(coarse, scene, options, smoothSweeps, channelSubsteps);
            GraphicsResource params{};
            mgCreated = mgCreated && CreateAndSupplyUniformBuffer(resources, *graph, keys.Params, levelUniforms, params);
            mgImports.push_back(params);
            supplyBytes(keys.CellPos, std::as_bytes(std::span{ coarse.CellPos }), keys.Prefix + "CellPos");
            supplyBytes(keys.RestrictStart, std::as_bytes(std::span{ mg.RestrictStart[level] }), keys.Prefix + "RestrictStart");
            supplyBytes(keys.RestrictList, std::as_bytes(std::span{ mg.RestrictList[level] }), keys.Prefix + "RestrictList");
        }
        else
        {
            supplyBytes(GalColourKey, std::as_bytes(std::span{ mg.Colour }), "Sphere.GalColour");
        }

        supplyBytes(keys.GalRowStart, std::as_bytes(std::span{ mg.GalRowStart[level] }), keys.Prefix + "GalRowStart");
        supplyBytes(keys.GalCols, std::as_bytes(std::span{ mg.GalCols[level] }), keys.Prefix + "GalCols");

        if (level + 1u < levelKeys.size())
        {
            supplyBytes(keys.ProlongIdx, std::as_bytes(std::span{ mg.ProlongIdx[level] }), keys.Prefix + "ProlongIdx");
            supplyBytes(keys.ProlongW, std::as_bytes(std::span{ mg.ProlongW[level] }), keys.Prefix + "ProlongW");
        }
    }

    const std::vector<float> zeroScalars(static_cast<size_t>(k_BicgScalarCount), 0.0f);

    if (!levelKeys.empty())
    {
        mgCreated = mgCreated
            && CreateAndSupplyBufferBytes(resources, *graph, BicgScalarsKey, std::as_bytes(std::span{ zeroScalars }), "Sphere.BicgScalars", bicgScalars)
            && CreateReadbackBuffer(resources, sizeof(float) * static_cast<uint64_t>(k_BicgScalarCount), "Sphere.BicgScalarsReadback", bicgScalarsReadback);
    }

    if (!created || !mgCreated)
    {
        std::cerr << "PlanetContinuumSphere: buffer creation failed\n";
        return 1;
    }

    const auto readyDeadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);

    while (!graph->Ready() && std::chrono::steady_clock::now() < readyDeadline)
    {
        std::this_thread::yield();
    }

    if (!graph->Ready())
    {
        std::cerr << "PlanetContinuumSphere: graph did not become ready\n";
        return 1;
    }

    std::unique_ptr<capture::FrameCapture> frameCapture;

    if (!options.OutDir.empty())
    {
        std::error_code ec{};
        std::filesystem::create_directories(options.OutDir, ec);

        if (ec)
        {
            std::cerr << std::format("PlanetContinuumSphere: failed to create {}\n", options.OutDir.string());
            return 1;
        }

        frameCapture = std::make_unique<capture::FrameCapture>(resources, 1u, options.OutDir, 4u);
    }

    // Initial volume and D9 fixed water volume (~30% land at start for Earth scene; sea level 0 for SpinPole)
    double v0 = 0.0;

    for (const float tVal : scene.T0)
    {
        v0 += static_cast<double>(tVal);
    }

    v0 *= mesh.CellAreaKm2;

    const double initialSeaLevel = (options.Scene == SphereSceneKind::G2Earth)
        ? SolveInitialSeaLevelForLandFraction(scene.T0, 0.30)
        : -0.5;
    const double targetWaterVolume = ComputeWaterVolumeForSeaLevel(scene.T0, mesh.CellAreaKm2, initialSeaLevel);

    std::vector<float> scratchCell(static_cast<size_t>(mesh.CellCount), 0.0f);
    std::vector<float> capturedT;
    std::vector<float> capturedVolc;
    std::vector<float> capturedTrait;
    std::vector<float> capturedEdot;
    std::vector<double> capturedTimes;
    std::vector<double> capturedSeaLevels;
    std::vector<int32_t> ptItersPerStep;
    ptItersPerStep.reserve(static_cast<size_t>(scene.Steps) + 1u);

    if (options.DumpRawFrames)
    {
        const size_t totalFloats = scene.CaptureSteps.size() * static_cast<size_t>(mesh.CellCount);
        capturedT.reserve(totalFloats);
        capturedVolc.reserve(totalFloats);
        capturedTrait.reserve(totalFloats);
        capturedEdot.reserve(totalFloats);
    }

    StepTimings totalTimings{ 0.0, 0.0, 0.0, 0.0, 0.0 };
    double maxRelResid = 0.0;
    float maxEdotSeen = 0.0f;
    float finalTMax = 0.0f;
    float finalTMin = 0.0f;
    double finalVol = v0;
    double finalPlumeVol = 0.0;
    double finalLandFrac = 0.0;
    size_t nextCaptureIdx = 0u;

    const auto wallStart = std::chrono::steady_clock::now();

    for (int32_t step = 0; step <= scene.Steps; ++step)
    {
        const double tMy = static_cast<double>(step) * scene.DtMy;
        float driveAlpha = 0.0f;

        if (scene.DriveBlendEndMy > scene.DriveBlendStartMy)
        {
            const double alphaD = (tMy - scene.DriveBlendStartMy) / (scene.DriveBlendEndMy - scene.DriveBlendStartMy);
            driveAlpha = static_cast<float>(std::clamp(alphaD, 0.0, 1.0));
        }

        const PrepForcePushParams prepPush{ .driveAlpha = driveAlpha };
        graph->Set(PrepForcePushKey, prepPush);

        double prepMs = 0.0;

        if (!TickGroup(*graph, resources, PrepGroup, prepMs))
        {
            return 1;
        }

        totalTimings.PrepMs += prepMs;

        int32_t iters = 0;
        double relResid = 1.0;
        float solveTol = options.PtTol;

        if (options.Solver == SolverKind::Multigrid)
        {
            double setupMs = 0.0;
            double initMs = 0.0;

            if (!TickGroup(*graph, resources, MgSetupGroup, setupMs) || !TickGroup(*graph, resources, BicgInitGroup, initMs))
            {
                return 1;
            }

            totalTimings.PtMs += setupMs + initMs;
            std::array<float, k_BicgScalarCount> scalars{};

            if (!ReadbackFloats(resources, *graph, bicgScalars, bicgScalarsReadback, scalars))
            {
                return 1;
            }

            const double fNorm = std::sqrt(std::max(static_cast<double>(scalars[k_SlotFF]), 1e-30));
            relResid = std::sqrt(std::max(static_cast<double>(scalars[k_SlotRR]), 0.0)) / fNorm;

            while (!(relResid <= static_cast<double>(solveTol)) && iters < options.MgMaxIters)
            {
                double iterMs = 0.0;

                // Restart from the true residual: in float32 the updated residual drifts from b - A x, and the
                // iteration stalls just above the tolerance (order 8, Earth scene, 150 My)
                if (iters > 0 && iters % k_BicgRestartIters == 0)
                {
                    double restartMs = 0.0;

                    if (!TickGroup(*graph, resources, BicgInitGroup, restartMs))
                    {
                        return 1;
                    }

                    totalTimings.PtMs += restartMs;
                }

                if (!TickGroup(*graph, resources, BicgIterGroup, iterMs))
                {
                    return 1;
                }

                totalTimings.PtMs += iterMs;
                ++iters;

                if (!ReadbackFloats(resources, *graph, bicgScalars, bicgScalarsReadback, scalars))
                {
                    return 1;
                }

                relResid = std::sqrt(std::max(static_cast<double>(scalars[k_SlotRR]), 0.0)) / fNorm;
            }

            double finalMs = 0.0;

            if (!TickGroup(*graph, resources, SolveFinalGroup, finalMs))
            {
                return 1;
            }

            totalTimings.PtMs += finalMs;
        }
        else
        {
            float bNormSq = 0.0f;

            if (!ReadbackFloats(resources, *graph, bufs.NormResult, bufs.NormReadback, std::span{ &bNormSq, 1u }))
            {
                return 1;
            }

            const double bNorm = std::sqrt(std::max(static_cast<double>(bNormSq), 1e-30));

            while (iters < options.PtMaxIters)
            {
                double ptMs = 0.0;

                if (!TickGroup(*graph, resources, PtBatchGroup, ptMs))
                {
                    return 1;
                }

                totalTimings.PtMs += ptMs;
                iters += k_PtBatchSize;

                float rNormSq = 0.0f;

                if (!ReadbackFloats(resources, *graph, bufs.NormResult, bufs.NormReadback, std::span{ &rNormSq, 1u }))
                {
                    return 1;
                }

                relResid = std::sqrt(std::max(static_cast<double>(rNormSq), 0.0)) / bNorm;

                if (relResid <= static_cast<double>(options.PtTol))
                {
                    break;
                }
            }
        }

        ptItersPerStep.push_back(iters);
        maxRelResid = std::max(maxRelResid, relResid);

        // Solver prototype input (multigrid work): the mesh, the solve inputs and the PT velocity of one step.
        if (step == options.DumpSolveStep && !options.OutDir.empty())
        {
            if (!DumpSolveState(resources, *graph, bufs, mesh, scene, initialUniforms, options.OutDir, driveAlpha, iters, relResid))
            {
                return 1;
            }
        }

        // A solve that misses its tolerance stops the run: its velocity is wrong, and its frames would look valid
        if (!(relResid <= static_cast<double>(solveTol)))
        {
            std::cerr << std::format(
                "PlanetContinuumSphere: velocity solve did not converge at step {} (t = {:.2f} My): relative residual "
                "{:.3e} after {} iterations, tolerance {:.1e}\n",
                step, tMy, relResid, iters, solveTol);
            return 1;
        }

        const PostSolvePushParams postPush{ .driveAlpha = driveAlpha };
        graph->Set(PostSolvePushKey, postPush);

        double velMs = 0.0;

        if (!TickGroup(*graph, resources, VelAndEdotGroup, velMs))
        {
            return 1;
        }

        totalTimings.VelMs += velMs;

        const bool shouldCapture = (nextCaptureIdx < scene.CaptureSteps.size() && scene.CaptureSteps[nextCaptureIdx] == step);
        const bool isFinal = (step == scene.Steps);

        if (shouldCapture || isFinal)
        {
            if (!ReadbackFloats(resources, *graph, bufs.Thickness, bufs.CellReadback, scratchCell))
            {
                return 1;
            }

            const double seaLevelKm = (options.Scene == SphereSceneKind::G2Earth)
                ? SolveSeaLevelForWaterVolume(scratchCell, mesh.CellAreaKm2, targetWaterVolume)
                : initialSeaLevel;

            if (isFinal)
            {
                finalVol = 0.0;
                finalTMax = 0.0f;
                finalTMin = 1e9f;
                int32_t landCells = 0;

                for (const float tVal : scratchCell)
                {
                    finalVol += static_cast<double>(tVal);
                    finalTMax = std::max(finalTMax, tVal);
                    finalTMin = std::min(finalTMin, tVal);

                    const double elev = (tVal > static_cast<float>(k_EpsKm))
                        ? (static_cast<double>(tVal) - k_T0Km) * k_ElevPerT
                        : k_OceanFloorKm;

                    if (elev >= seaLevelKm)
                    {
                        ++landCells;
                    }
                }

                finalVol *= mesh.CellAreaKm2;
                finalLandFrac = static_cast<double>(landCells) / static_cast<double>(mesh.CellCount);
            }

            if (options.DumpRawFrames && shouldCapture)
            {
                capturedT.insert(capturedT.end(), scratchCell.begin(), scratchCell.end());
            }

            if (!ReadbackFloats(resources, *graph, bufs.Volc, bufs.CellReadback, scratchCell))
            {
                return 1;
            }

            if (isFinal)
            {
                finalPlumeVol = 0.0;

                for (const float vVal : scratchCell)
                {
                    finalPlumeVol += static_cast<double>(vVal);
                }

                finalPlumeVol *= mesh.CellAreaKm2;
            }

            if (options.DumpRawFrames && shouldCapture)
            {
                capturedVolc.insert(capturedVolc.end(), scratchCell.begin(), scratchCell.end());
            }

            if (!ReadbackFloats(resources, *graph, bufs.Edot, bufs.CellReadback, scratchCell))
            {
                return 1;
            }

            for (const float eVal : scratchCell)
            {
                maxEdotSeen = std::max(maxEdotSeen, eVal);
            }

            if (options.DumpRawFrames && shouldCapture)
            {
                capturedEdot.insert(capturedEdot.end(), scratchCell.begin(), scratchCell.end());

                if (!ReadbackFloats(resources, *graph, bufs.Trait, bufs.CellReadback, scratchCell))
                {
                    return 1;
                }

                capturedTrait.insert(capturedTrait.end(), scratchCell.begin(), scratchCell.end());
            }

            if (shouldCapture)
            {
                capturedTimes.push_back(tMy);
                capturedSeaLevels.push_back(seaLevelKm);

                if (frameCapture)
                {
                    const RenderSheetPushParams sheetPush
                    {
                        .sheetParams =
                        {
                            static_cast<float>(k_SheetWidth),
                            static_cast<float>(k_SheetHeight),
                            static_cast<float>(seaLevelKm),
                            0.0f,
                        },
                    };
                    graph->Set(RenderSheetPushKey, sheetPush);

                    double renderMs = 0.0;

                    if (!TickGroup(*graph, resources, RenderSheetGroup, renderMs))
                    {
                        return 1;
                    }

                    totalTimings.RenderMs += renderMs;

                    const GraphicsResource sheetImage = graph->ImageOf(SheetImageKey);
                    const std::string capName = std::format("sheet_{:03d}_{:03d}my",
                                                            nextCaptureIdx,
                                                            static_cast<int32_t>(std::round(tMy)));

                    if (!CaptureSheetPng(device, *frameCapture, sheetImage, k_SheetWidth, k_SheetHeight, capName))
                    {
                        std::cerr << "PlanetContinuumSphere: FrameCapture failed\n";
                        return 1;
                    }

                    if (isFinal)
                    {
                        const RenderSheetPushParams polarPush
                        {
                            .sheetParams =
                            {
                                static_cast<float>(k_SheetWidth),
                                static_cast<float>(k_SheetHeight),
                                static_cast<float>(seaLevelKm),
                                1.0f,
                            },
                        };
                        graph->Set(RenderSheetPushKey, polarPush);

                        double polarMs = 0.0;

                        if (!TickGroup(*graph, resources, RenderSheetGroup, polarMs))
                        {
                            return 1;
                        }

                        totalTimings.RenderMs += polarMs;

                        if (!CaptureSheetPng(device, *frameCapture, sheetImage, k_SheetWidth, k_SheetHeight, "sheet_polar_final"))
                        {
                            std::cerr << "PlanetContinuumSphere: polar FrameCapture failed\n";
                            return 1;
                        }
                    }
                }

                ++nextCaptureIdx;
            }
        }

        if (isFinal)
        {
            break;
        }

        PlumePushParams plumePush{};

        for (size_t p = 0u; p < scene.Plumes.size() && p < 4u; ++p)
        {
            const SpherePlumeSpec& pl = scene.Plumes[p];
            const double ot = PlumeOnTime(tMy, tMy + scene.DtMy, pl.PeriodMy, pl.OnMy);
            const float weight = static_cast<float>(pl.PeakRateKmPerMy * ot);

            switch (p)
            {
            case 0u:
                plumePush.plumeWeights.x = weight;
                break;
            case 1u:
                plumePush.plumeWeights.y = weight;
                break;
            case 2u:
                plumePush.plumeWeights.z = weight;
                break;
            case 3u:
                plumePush.plumeWeights.w = weight;
                break;
            default:
                break;
            }
        }

        graph->Set(PlumePushKey, plumePush);

        double transportMs = 0.0;

        if (!TickGroup(*graph, resources, TransportGroup, transportMs))
        {
            return 1;
        }

        totalTimings.TransportMs += transportMs;
    }

    const auto wallEnd = std::chrono::steady_clock::now();
    const double wallSeconds = std::chrono::duration<double>(wallEnd - wallStart).count();

    if (frameCapture)
    {
        frameCapture->Flush();
    }

    const double ledgerRelErr = std::abs(finalVol - (v0 + finalPlumeVol)) / std::max(v0, 1e-12);
    int64_t totalPtIters = 0;
    int32_t maxPtIters = 0;

    for (const int32_t it : ptItersPerStep)
    {
        totalPtIters += static_cast<int64_t>(it);
        maxPtIters = std::max(maxPtIters, it);
    }

    const double stepCountD = static_cast<double>(scene.Steps + 1);
    const double meanPtIters = static_cast<double>(totalPtIters) / stepCountD;
    const double totalGpuMs = totalTimings.PrepMs + totalTimings.PtMs + totalTimings.VelMs + totalTimings.TransportMs;
    const double gpuMsPerStep = totalGpuMs / stepCountD;

    if (!options.OutDir.empty())
    {
        if (options.DumpRawFrames)
        {
            const bool wrote =
                WriteBinaryFloats(options.OutDir / "T_frames.f32", capturedT) &&
                WriteBinaryFloats(options.OutDir / "volc_frames.f32", capturedVolc) &&
                WriteBinaryFloats(options.OutDir / "trait_frames.f32", capturedTrait) &&
                WriteBinaryFloats(options.OutDir / "edot_frames.f32", capturedEdot);

            if (!wrote)
            {
                std::cerr << "PlanetContinuumSphere: failed to write raw frame binaries\n";
                return 1;
            }
        }

        std::string json{};
        json.reserve(4096u);
        json += "{\n";
        json += std::format("  \"name\": \"{}\",\n", scene.Name);
        json += std::format("  \"order\": {},\n", mesh.Order);
        json += std::format("  \"cell_count\": {},\n", mesh.CellCount);
        json += std::format("  \"edge_count\": {},\n", mesh.EdgeCount);
        json += std::format("  \"dx_km\": {:.4f},\n", mesh.DxKm);
        json += std::format("  \"dt_my\": {:.6f},\n", scene.DtMy);
        json += std::format("  \"n_steps\": {},\n", scene.Steps);
        json += std::format("  \"n_frames\": {},\n", capturedTimes.size());
        json += std::format("  \"mesh_max_closure_err\": {:.6e},\n", mesh.MaxClosureErr);
        json += std::format("  \"pt_iters_mean\": {:.2f},\n", meanPtIters);
        json += std::format("  \"pt_iters_max\": {},\n", maxPtIters);
        json += std::format("  \"max_rel_resid\": {:.6e},\n", maxRelResid);
        json += std::format("  \"max_edot\": {:.6e},\n", maxEdotSeen);
        json += std::format("  \"gpu_ms_per_step\": {:.4f},\n", gpuMsPerStep);
        json += std::format("  \"gpu_ms_prep\": {:.4f},\n", totalTimings.PrepMs / stepCountD);
        json += std::format("  \"gpu_ms_pt\": {:.4f},\n", totalTimings.PtMs / stepCountD);
        json += std::format("  \"gpu_ms_vel\": {:.4f},\n", totalTimings.VelMs / stepCountD);
        json += std::format("  \"gpu_ms_transport\": {:.4f},\n", totalTimings.TransportMs / stepCountD);
        json += std::format("  \"wall_seconds\": {:.3f},\n", wallSeconds);
        json += std::format("  \"final_tmax\": {:.4f},\n", finalTMax);
        json += std::format("  \"final_tmin\": {:.6f},\n", finalTMin);
        json += std::format("  \"final_land_frac\": {:.4f},\n", finalLandFrac);
        json += std::format("  \"ledger_rel_err\": {:.6e},\n", ledgerRelErr);
        json += std::format("  \"png_written\": {},\n", frameCapture ? frameCapture->WrittenCount() : 0u);
        json += std::format("  \"png_failed\": {}\n", frameCapture ? frameCapture->FailedCount() : 0u);
        json += "}\n";

        std::ofstream summaryFile(options.OutDir / "summary.json", std::ios::binary);
        summaryFile.write(json.data(), static_cast<std::streamsize>(json.size()));
    }

    std::cout << std::format(
        "[{}:o{}] cells={} dx={:.1f}km dt={:.3f}My steps={} frames={} Tmax={:.2f} Tmin={:.4f} "
        "land={:.1f}% edotMax={:.4f} ledger={:.2e} pt_mean={:.1f} pt_max={} resid={:.2e} "
        "gpu_ms/step={:.3f} (prep={:.3f} pt={:.3f} vel={:.3f} tr={:.3f}) wall={:.2f}s pngs={}\n",
        scene.Name, mesh.Order, mesh.CellCount, mesh.DxKm, scene.DtMy, scene.Steps, capturedTimes.size(),
        finalTMax, finalTMin, finalLandFrac * 100.0, maxEdotSeen, ledgerRelErr,
        meanPtIters, maxPtIters, maxRelResid, gpuMsPerStep,
        totalTimings.PrepMs / stepCountD, totalTimings.PtMs / stepCountD,
        totalTimings.VelMs / stepCountD, totalTimings.TransportMs / stepCountD,
        wallSeconds, frameCapture ? frameCapture->WrittenCount() : 0u);

    const rhi::GpuWait finalWait = graph->LastSubmit();

    if (finalWait.Semaphore.Get() != 0u)
    {
        const ConsumerTimelineValue pending{ graph->Timeline(), graph->PendingValue() };
        resources.Tick(std::span{ &pending, 1u });
        [[maybe_unused]] const bool waited = graph->WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs));
    }

    frameCapture.reset();
    graph.reset();

    for (const GraphicsResource handle : mgImports)
    {
        WaitAndDestroy(resources, handle);
    }

    if (!levelKeys.empty())
    {
        WaitAndDestroy(resources, bicgScalarsReadback);
        WaitAndDestroy(resources, bicgScalars);
    }

    WaitAndDestroy(resources, bufs.CellReadback);
    WaitAndDestroy(resources, bufs.NormReadback);
    WaitAndDestroy(resources, bufs.NormResult);
    WaitAndDestroy(resources, bufs.PtDv);
    WaitAndDestroy(resources, bufs.Vel);
    WaitAndDestroy(resources, bufs.DriveB);
    WaitAndDestroy(resources, bufs.DriveA);
    WaitAndDestroy(resources, bufs.Edot);
    WaitAndDestroy(resources, bufs.Trait);
    WaitAndDestroy(resources, bufs.Volc);
    WaitAndDestroy(resources, bufs.Thickness);
    WaitAndDestroy(resources, bufs.EdgeMidDist);
    WaitAndDestroy(resources, bufs.EdgeNormalLen);
    WaitAndDestroy(resources, bufs.EdgeCells);
    WaitAndDestroy(resources, bufs.CellEdges);
    WaitAndDestroy(resources, bufs.CellPos);
    WaitAndDestroy(resources, bufs.Params);

    return 0;
}

namespace
{
    Vec3d Add3(Vec3d a, Vec3d b) noexcept
    {
        return { a.X + b.X, a.Y + b.Y, a.Z + b.Z };
    }

    Vec3d Sub3(Vec3d a, Vec3d b) noexcept
    {
        return { a.X - b.X, a.Y - b.Y, a.Z - b.Z };
    }

    Vec3d Scale3(Vec3d a, double s) noexcept
    {
        return { a.X * s, a.Y * s, a.Z * s };
    }

    double Dot3(Vec3d a, Vec3d b) noexcept
    {
        return a.X * b.X + a.Y * b.Y + a.Z * b.Z;
    }

    Vec3d Cross3(Vec3d a, Vec3d b) noexcept
    {
        return
        {
            a.Y * b.Z - a.Z * b.Y,
            a.Z * b.X - a.X * b.Z,
            a.X * b.Y - a.Y * b.X,
        };
    }

    double Len3(Vec3d a) noexcept
    {
        return std::sqrt(Dot3(a, a));
    }

    Vec3d Norm3(Vec3d a) noexcept
    {
        const double len = Len3(a);

        if (len <= 1e-30)
        {
            return { 0.0, 0.0, 1.0 };
        }

        return Scale3(a, 1.0 / len);
    }

    Vec3d ProjectTangent3(Vec3d v, Vec3d r) noexcept
    {
        return Sub3(v, Scale3(r, Dot3(v, r)));
    }

    double GeodesicKm(Vec3d a, Vec3d b) noexcept
    {
        const double d = std::clamp(Dot3(a, b), -1.0, 1.0);
        return k_PlanetRadiusKm * std::acos(d);
    }

    // MixSeed64, ValueNoise3D and Fbm3D are copied from the plate generator (loom/PlanetPresets.cpp).
    uint64_t MixSeed64(uint64_t state) noexcept
    {
        state += 0x9e3779b97f4a7c15ull;
        state = (state ^ (state >> 30u)) * 0xbf58476d1ce4e5b9ull;
        state = (state ^ (state >> 27u)) * 0x94d049bb133111ebull;
        return state ^ (state >> 31u);
    }

    double ValueNoise3D(double x, double y, double z, uint32_t seed) noexcept
    {
        const double fx = std::floor(x);
        const double fy = std::floor(y);
        const double fz = std::floor(z);
        const int32_t ix = static_cast<int32_t>(fx);
        const int32_t iy = static_cast<int32_t>(fy);
        const int32_t iz = static_cast<int32_t>(fz);

        const double tx = x - fx;
        const double ty = y - fy;
        const double tz = z - fz;
        const double ux = tx * tx * tx * (tx * (tx * 6.0 - 15.0) + 10.0);
        const double uy = ty * ty * ty * (ty * (ty * 6.0 - 15.0) + 10.0);
        const double uz = tz * tz * tz * (tz * (tz * 6.0 - 15.0) + 10.0);

        const auto corner = [seed](int32_t cx, int32_t cy, int32_t cz) noexcept -> double
        {
            const uint32_t hx = static_cast<uint32_t>(cx) * 374761393u;
            const uint32_t hy = static_cast<uint32_t>(cy) * 668265263u;
            const uint32_t hz = static_cast<uint32_t>(cz) * 2147483647u;
            uint32_t h = hx ^ hy ^ hz ^ (seed * 1664525u + 1013904223u);
            h = (h ^ (h >> 13u)) * 1274126177u;
            h = h ^ (h >> 16u);
            return static_cast<double>(h & 0x00ffffffu) / 16777215.0;
        };

        const double x00 = corner(ix, iy, iz) + (corner(ix + 1, iy, iz) - corner(ix, iy, iz)) * ux;
        const double x10 = corner(ix, iy + 1, iz) + (corner(ix + 1, iy + 1, iz) - corner(ix, iy + 1, iz)) * ux;
        const double x01 = corner(ix, iy, iz + 1) + (corner(ix + 1, iy, iz + 1) - corner(ix, iy, iz + 1)) * ux;
        const double x11 = corner(ix, iy + 1, iz + 1) + (corner(ix + 1, iy + 1, iz + 1) - corner(ix, iy + 1, iz + 1)) * ux;
        const double y0 = x00 + (x10 - x00) * uy;
        const double y1 = x01 + (x11 - x01) * uy;
        return y0 + (y1 - y0) * uz;
    }

    double Fbm3D(Vec3d p, uint32_t seed, int32_t octaves) noexcept
    {
        double sum = 0.0;
        double norm = 0.0;
        double amp = 1.0;
        double freq = 1.0;

        for (int32_t o = 0; o < octaves; ++o)
        {
            sum += amp * ValueNoise3D(p.X * freq, p.Y * freq, p.Z * freq, seed + static_cast<uint32_t>(o) * 97u);
            norm += amp;
            amp *= k_NoiseGain;
            freq *= k_NoiseLacunarity;
        }

        return (norm > 0.0) ? (sum / norm) : 0.0;
    }

    void SeedNoiseContinents(const SphereMeshData& mesh,
                             uint32_t seed,
                             double land_fraction,
                             bool traits_enabled,
                             SphereSceneData& scene)
    {
        const size_t nCells = static_cast<size_t>(mesh.CellCount);
        const uint32_t noiseSeed = static_cast<uint32_t>(MixSeed64(seed) & 0xffffffffu);
        std::vector<double> score(nCells, 0.0);
        std::vector<double> province(nCells, 0.0);

        // Continent score: domain-warped macro fBm plus unwarped detail. Provinces: an independent warped fBm.
        for (size_t i = 0u; i < nCells; ++i)
        {
            const Vec3d r = mesh.CellDirs[i];
            const Vec3d pw = Scale3(r, k_NoiseWarpFreq);
            const Vec3d warp
            {
                Fbm3D(Add3(pw, Vec3d{ 3.1, -1.7, 0.5 }), noiseSeed + 101u, k_NoiseWarpOctaves) - 0.5,
                Fbm3D(Add3(pw, Vec3d{ -4.3, 2.9, -1.2 }), noiseSeed + 202u, k_NoiseWarpOctaves) - 0.5,
                Fbm3D(Add3(pw, Vec3d{ 1.4, 3.7, 2.3 }), noiseSeed + 303u, k_NoiseWarpOctaves) - 0.5,
            };
            const Vec3d w = Norm3(Add3(r, Scale3(warp, k_NoiseWarpAmp)));

            const double macro = Fbm3D(Scale3(w, k_NoiseMacroFreq), noiseSeed + 707u, k_NoiseMacroOctaves);
            const double detail = Fbm3D(Scale3(r, k_NoiseDetailFreq), noiseSeed + 808u, k_NoiseDetailOctaves);
            score[i] = k_NoiseMacroWeight * macro + (1.0 - k_NoiseMacroWeight) * detail;
            province[i] = Fbm3D(Scale3(w, k_NoiseProvinceFreq), noiseSeed + 909u, k_NoiseProvinceOctaves);
        }

        // Land is the land_fraction of cells with the highest score
        std::vector<double> sorted = score;
        const size_t landCount = static_cast<size_t>(std::clamp(land_fraction, 0.0, 1.0) * static_cast<double>(nCells));
        const size_t threshIdx = nCells - std::max<size_t>(landCount, 1u);
        std::nth_element(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(threshIdx), sorted.end());
        const double threshold = sorted[threshIdx];

        // Distance from each land cell to the nearest ocean cell (Dijkstra over cell centres)
        using QueueEntry = std::pair<double, uint32_t>;
        std::priority_queue<QueueEntry, std::vector<QueueEntry>, std::greater<QueueEntry>> frontier;
        std::vector<double> coastKm(nCells, std::numeric_limits<double>::infinity());

        for (size_t i = 0u; i < nCells; ++i)
        {
            if (score[i] < threshold)
            {
                coastKm[i] = 0.0;
                frontier.emplace(0.0, static_cast<uint32_t>(i));
            }
        }

        while (!frontier.empty())
        {
            const auto [dist, cell] = frontier.top();
            frontier.pop();

            if (dist > coastKm[cell])
            {
                continue;
            }

            for (uint32_t k = 0u; k < 4u; ++k)
            {
                const uint32_t edge = mesh.CellEdges[static_cast<size_t>(cell) * 4u + k] & ~k_EdgeSignMask;
                const uint32_t a = mesh.EdgeCells[static_cast<size_t>(edge) * 2u + 0u];
                const uint32_t b = mesh.EdgeCells[static_cast<size_t>(edge) * 2u + 1u];
                const uint32_t nb = (a == cell) ? b : a;
                const double next = dist + static_cast<double>(mesh.EdgeMidDist[static_cast<size_t>(edge) * 4u + 3u]);

                if (next < coastKm[nb])
                {
                    coastKm[nb] = next;
                    frontier.emplace(next, nb);
                }
            }
        }

        // Province rank among land cells sets the trait: uniform in [-1, 1], independent of the noise amplitude
        std::vector<uint32_t> landCells;
        landCells.reserve(landCount);

        for (size_t i = 0u; i < nCells; ++i)
        {
            const double tVal = k_T0Km * std::clamp(coastKm[i] / k_NoiseCoastRampKm, 0.0, 1.0);
            scene.T0[i] = static_cast<float>(tVal);
            scene.Trait0[i] = 0.0f;

            if (tVal > 0.0)
            {
                landCells.push_back(static_cast<uint32_t>(i));
            }
        }

        if (!traits_enabled || landCells.size() < 2u)
        {
            return;
        }

        const auto byProvince = [&province](uint32_t lhs, uint32_t rhs) noexcept
        {
            return province[lhs] < province[rhs];
        };
        std::sort(landCells.begin(), landCells.end(), byProvince);
        const double rankScale = 2.0 / static_cast<double>(landCells.size() - 1u);

        for (size_t rank = 0u; rank < landCells.size(); ++rank)
        {
            const uint32_t i = landCells[rank];
            const double trait = static_cast<double>(rank) * rankScale - 1.0;
            scene.Trait0[i] = static_cast<float>(static_cast<double>(scene.T0[i]) * trait);
        }
    }

    bool ParseOptions(std::span<char* const> arguments, RunOptions& out_options)
    {
        for (size_t idx = 1u; idx < arguments.size(); ++idx)
        {
            const std::string_view arg{ arguments[idx] };

            if (arg.starts_with("--scene="))
            {
                const std::string_view val = arg.substr(8u);

                if (val == "spin_pole")
                {
                    out_options.Scene = SphereSceneKind::SpinPole;
                }
                else if (val == "g2_earth")
                {
                    out_options.Scene = SphereSceneKind::G2Earth;
                }
                else if (val == "noise_earth")
                {
                    out_options.Scene = SphereSceneKind::NoiseEarth;
                }
                else
                {
                    std::cerr << std::format("Unknown --scene={}\n", val);
                    return false;
                }
            }
            else if (arg.starts_with("--order="))
            {
                uint32_t parsed = 0u;
                const std::string_view val = arg.substr(8u);
                const auto [ptr, ec] = std::from_chars(val.data(), val.data() + val.size(), parsed);

                if (ec != std::errc{} || ptr != val.data() + val.size() || parsed < 1u || parsed > 9u)
                {
                    std::cerr << std::format("Invalid --order={} (expected 1..9)\n", val);
                    return false;
                }

                out_options.Order = parsed;
            }
            else if (arg.starts_with("--out-dir="))
            {
                out_options.OutDir = std::filesystem::path(arg.substr(10u));
            }
            else if (arg.starts_with("--pt-tol="))
            {
                out_options.PtTol = std::stof(std::string(arg.substr(9u)));
            }
            else if (arg.starts_with("--pt-damp="))
            {
                out_options.PtDamp = std::stof(std::string(arg.substr(10u)));
            }
            else if (arg.starts_with("--pt-cfl="))
            {
                out_options.PtCfl = std::stof(std::string(arg.substr(9u)));
            }
            else if (arg == "--solver=pt")
            {
                out_options.Solver = SolverKind::PseudoTransient;
            }
            else if (arg == "--solver=mg")
            {
                out_options.Solver = SolverKind::Multigrid;
            }
            else if (arg.starts_with("--mg-max-iters="))
            {
                out_options.MgMaxIters = std::stoi(std::string(arg.substr(15u)));
            }
            else if (arg.starts_with("--pt-max-iters="))
            {
                out_options.PtMaxIters = std::stoi(std::string(arg.substr(15u)));
            }
            else if (arg.starts_with("--span-my="))
            {
                out_options.SpanMyOverride = std::stod(std::string(arg.substr(10u)));
            }
            else if (arg.starts_with("--capture-every-my="))
            {
                out_options.CaptureEveryMy = std::stod(std::string(arg.substr(19u)));
            }
            else if (arg.starts_with("--basal-drag="))
            {
                out_options.BasalDragPaSPerM = std::stod(std::string(arg.substr(13u)));
            }
            else if (arg.starts_with("--seed="))
            {
                out_options.Seed = static_cast<uint32_t>(std::stoul(std::string(arg.substr(7u))));
            }
            else if (arg.starts_with("--land-fraction="))
            {
                out_options.LandFraction = std::stod(std::string(arg.substr(16u)));
            }
            else if (arg == "--no-traits")
            {
                out_options.TraitsEnabled = false;
            }
            else if (arg == "--traits")
            {
                out_options.TraitsEnabled = true;
            }
            else if (arg == "--no-thinc")
            {
                out_options.ThincEnabled = false;
            }
            else if (arg.starts_with("--dump-solve-step="))
            {
                out_options.DumpSolveStep = std::stoi(std::string(arg.substr(18u)));
            }
            else if (arg == "--dump-raw")
            {
                out_options.DumpRawFrames = true;
            }
            else if (arg.starts_with("--validation="))
            {
                const std::string_view val = arg.substr(13u);

                if (val == "none")
                {
                    out_options.Validation = rhi::ValidationLayers::None;
                }
                else if (val == "full")
                {
                    out_options.Validation = rhi::ValidationLayers::Full;
                }
                else
                {
                    std::cerr << std::format("Unknown --validation={}\n", val);
                    return false;
                }
            }
            else
            {
                std::cerr << std::format("Unknown option {}\n", arg);
                return false;
            }
        }

        return true;
    }

    MultigridData BuildMultigridData(const SphereMeshData& fine)
    {
        MultigridData data{};
        data.LevelCount = static_cast<int32_t>(fine.Order - k_MgCoarsestOrder) + 1;
        data.ProlongIdx.resize(static_cast<size_t>(data.LevelCount));
        data.ProlongW.resize(static_cast<size_t>(data.LevelCount));
        data.RestrictStart.resize(static_cast<size_t>(data.LevelCount));
        data.RestrictList.resize(static_cast<size_t>(data.LevelCount));

        for (int32_t level = 1; level < data.LevelCount; ++level)
        {
            data.CoarseMeshes.push_back(BuildSphereMesh(fine.Order - static_cast<uint32_t>(level)));
        }

        const auto meshOf = [&](int32_t level) -> const SphereMeshData&
        {
            return (level == 0) ? fine : data.CoarseMeshes[static_cast<size_t>(level - 1)];
        };

        for (int32_t level = 0; level + 1 < data.LevelCount; ++level)
        {
            const SphereMeshData& f = meshOf(level);
            const SphereMeshData& c = meshOf(level + 1);
            const auto neighbours = [&c](uint32_t cell, std::vector<uint32_t>& out)
            {
                for (size_t k = 0; k < 4u; ++k)
                {
                    const uint32_t edge = c.CellEdges[static_cast<size_t>(cell) * 4u + k] & ~k_EdgeSignMask;
                    const uint32_t a = c.EdgeCells[static_cast<size_t>(edge) * 2u];
                    const uint32_t b = c.EdgeCells[static_cast<size_t>(edge) * 2u + 1u];
                    out.push_back((a == cell) ? b : a);
                }
            };

            std::vector<uint32_t>& idx = data.ProlongIdx[static_cast<size_t>(level)];
            std::vector<float>& w = data.ProlongW[static_cast<size_t>(level)];
            idx.resize(static_cast<size_t>(f.CellCount) * 4u);
            w.resize(static_cast<size_t>(f.CellCount) * 4u);
            std::vector<uint32_t> ring;
            std::vector<uint32_t> candidates;

            for (int32_t i = 0; i < f.CellCount; ++i)
            {
                // The parent first, then the 3 nearest distinct coarse cells among its neighbours and theirs
                const uint32_t parent = static_cast<uint32_t>(i) / 4u;
                const Vec3d ri = f.CellDirs[static_cast<size_t>(i)];
                ring.clear();
                candidates.clear();
                neighbours(parent, ring);

                for (const uint32_t nb : ring)
                {
                    candidates.push_back(nb);
                    neighbours(nb, candidates);
                }

                std::sort(candidates.begin(), candidates.end());
                candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
                std::erase(candidates, parent);

                const auto nearer = [&](uint32_t a, uint32_t b)
                {
                    return Len3(Sub3(c.CellDirs[a], ri)) < Len3(Sub3(c.CellDirs[b], ri));
                };

                std::partial_sort(candidates.begin(), candidates.begin() + 3, candidates.end(), nearer);
                const size_t base = static_cast<size_t>(i) * 4u;
                idx[base + 0u] = parent;
                idx[base + 1u] = candidates[0];
                idx[base + 2u] = candidates[1];
                idx[base + 3u] = candidates[2];

                for (size_t s = 0; s < 4u; ++s)
                {
                    w[base + s] = k_MgProlongWeights[s];
                }
            }

            // The transpose as CSR on the coarse level: each coarse cell lists the (fine cell, slot) pairs that name it
            std::vector<uint32_t>& start = data.RestrictStart[static_cast<size_t>(level + 1)];
            std::vector<uint32_t>& list = data.RestrictList[static_cast<size_t>(level + 1)];
            start.assign(static_cast<size_t>(c.CellCount) + 1u, 0u);

            for (const uint32_t coarse : idx)
            {
                ++start[static_cast<size_t>(coarse) + 1u];
            }

            for (size_t j = 1; j < start.size(); ++j)
            {
                start[j] += start[j - 1u];
            }

            std::vector<uint32_t> fill(start.begin(), start.end() - 1);
            list.resize(idx.size() * 2u);

            for (size_t e = 0; e < idx.size(); ++e)
            {
                const uint32_t at = fill[idx[e]]++;
                list[static_cast<size_t>(at) * 2u] = static_cast<uint32_t>(e / 4u);
                list[static_cast<size_t>(at) * 2u + 1u] = static_cast<uint32_t>(e % 4u);
            }
        }

        BuildGalerkinPatterns(fine, data);
        return data;
    }

    void BuildGalerkinPatterns(const SphereMeshData& fine, MultigridData& data)
    {
        data.GalRowStart.resize(static_cast<size_t>(data.LevelCount));
        data.GalCols.resize(static_cast<size_t>(data.LevelCount));

        // Rows are stored with the diagonal first, then the other columns in ascending order
        const auto appendRow = [](uint32_t row, std::vector<uint32_t>& cols_scratch, std::vector<uint32_t>& out_cols)
        {
            std::sort(cols_scratch.begin(), cols_scratch.end());
            cols_scratch.erase(std::unique(cols_scratch.begin(), cols_scratch.end()), cols_scratch.end());
            std::erase(cols_scratch, row);
            out_cols.push_back(row);
            out_cols.insert(out_cols.end(), cols_scratch.begin(), cols_scratch.end());
        };

        // Level 0: the operator couples a cell to its neighbours and theirs (gradients of the neighbours enter the
        // edge tractions)
        {
            std::vector<uint32_t>& start = data.GalRowStart[0];
            std::vector<uint32_t>& cols = data.GalCols[0];
            start.assign(static_cast<size_t>(fine.CellCount) + 1u, 0u);
            std::vector<uint32_t> scratch;
            std::vector<uint32_t> ring;

            for (int32_t cell = 0; cell < fine.CellCount; ++cell)
            {
                scratch.clear();
                ring.clear();
                AppendCellNeighbours(fine, static_cast<uint32_t>(cell), ring);

                for (const uint32_t nb : ring)
                {
                    scratch.push_back(nb);
                    AppendCellNeighbours(fine, nb, scratch);
                }

                appendRow(static_cast<uint32_t>(cell), scratch, cols);
                start[static_cast<size_t>(cell) + 1u] = static_cast<uint32_t>(cols.size());
            }
        }

        // Level k + 1: row I of R A_k P has the columns P names for every column of A_k in the rows R gathers into I
        for (int32_t level = 0; level + 1 < data.LevelCount; ++level)
        {
            const std::vector<uint32_t>& fineStart = data.GalRowStart[static_cast<size_t>(level)];
            const std::vector<uint32_t>& fineCols = data.GalCols[static_cast<size_t>(level)];
            const std::vector<uint32_t>& prolong = data.ProlongIdx[static_cast<size_t>(level)];
            const std::vector<uint32_t>& rStart = data.RestrictStart[static_cast<size_t>(level + 1)];
            const std::vector<uint32_t>& rList = data.RestrictList[static_cast<size_t>(level + 1)];
            std::vector<uint32_t>& start = data.GalRowStart[static_cast<size_t>(level + 1)];
            std::vector<uint32_t>& cols = data.GalCols[static_cast<size_t>(level + 1)];
            const size_t coarseCells = rStart.size() - 1u;
            start.assign(coarseCells + 1u, 0u);
            std::vector<uint32_t> scratch;

            for (size_t row = 0; row < coarseCells; ++row)
            {
                scratch.clear();

                for (uint32_t e = rStart[row]; e < rStart[row + 1u]; ++e)
                {
                    const uint32_t a = rList[static_cast<size_t>(e) * 2u];

                    for (uint32_t s = fineStart[a]; s < fineStart[static_cast<size_t>(a) + 1u]; ++s)
                    {
                        const size_t b = fineCols[s];
                        scratch.insert(scratch.end(), prolong.begin() + static_cast<std::ptrdiff_t>(b * 4u),
                                       prolong.begin() + static_cast<std::ptrdiff_t>(b * 4u + 4u));
                    }
                }

                appendRow(static_cast<uint32_t>(row), scratch, cols);
                start[row + 1u] = static_cast<uint32_t>(cols.size());
            }
        }

        // Level 0 probe colours: two cells may share a colour only if no row holds both (greedy, in cell order)
        const std::vector<uint32_t>& start0 = data.GalRowStart[0];
        const std::vector<uint32_t>& cols0 = data.GalCols[0];
        data.Colour.assign(static_cast<size_t>(fine.CellCount), k_GalMaxColours);
        data.ColourCount = 0u;
        std::array<uint32_t, k_GalMaxColours> stamp{};
        uint32_t stampValue = 0u;

        for (int32_t cell = 0; cell < fine.CellCount; ++cell)
        {
            ++stampValue;

            for (uint32_t s = start0[static_cast<size_t>(cell)]; s < start0[static_cast<size_t>(cell) + 1u]; ++s)
            {
                const uint32_t j = cols0[s];

                for (uint32_t t = start0[j]; t < start0[static_cast<size_t>(j) + 1u]; ++t)
                {
                    const uint32_t used = data.Colour[cols0[t]];

                    if (used < k_GalMaxColours)
                    {
                        stamp[used] = stampValue;
                    }
                }
            }

            uint32_t colour = 0u;

            while (colour < k_GalMaxColours && stamp[colour] == stampValue)
            {
                ++colour;
            }

            data.Colour[static_cast<size_t>(cell)] = colour;
            data.ColourCount = std::max(data.ColourCount, colour + 1u);
        }
    }

    void AppendCellNeighbours(const SphereMeshData& mesh, uint32_t cell, std::vector<uint32_t>& out)
    {
        for (size_t k = 0; k < 4u; ++k)
        {
            const uint32_t edge = mesh.CellEdges[static_cast<size_t>(cell) * 4u + k] & ~k_EdgeSignMask;
            const uint32_t a = mesh.EdgeCells[static_cast<size_t>(edge) * 2u];
            const uint32_t b = mesh.EdgeCells[static_cast<size_t>(edge) * 2u + 1u];
            out.push_back((a == cell) ? b : a);
        }
    }

    SphereMeshData BuildSphereMesh(uint32_t order)
    {
        const int32_t cellCount = static_cast<int32_t>(planet::HealpixPixelCount(order));
        const double sphereAreaKm2 = 4.0 * std::numbers::pi * k_PlanetRadiusKm * k_PlanetRadiusKm;
        const double cellAreaKm2 = sphereAreaKm2 / static_cast<double>(cellCount);
        const double invCellAreaKm2 = 1.0 / cellAreaKm2;
        const double dxKm = std::sqrt(cellAreaKm2);

        SphereMeshData mesh{};
        mesh.Order = order;
        mesh.CellCount = cellCount;
        mesh.CellAreaKm2 = cellAreaKm2;
        mesh.DxKm = dxKm;
        mesh.CellDirs.resize(static_cast<size_t>(cellCount));
        mesh.CellPos.resize(static_cast<size_t>(cellCount) * 4u);
        mesh.CellEdges.resize(static_cast<size_t>(cellCount) * 4u, 0u);

        for (int32_t i = 0; i < cellCount; ++i)
        {
            const std::array<double, 3> p = planet::HealpixPixToVec(static_cast<uint32_t>(i), order);
            mesh.CellDirs[static_cast<size_t>(i)] = { p[0], p[1], p[2] };
            const size_t base = static_cast<size_t>(i) * 4u;
            mesh.CellPos[base + 0u] = static_cast<float>(p[0]);
            mesh.CellPos[base + 1u] = static_cast<float>(p[1]);
            mesh.CellPos[base + 2u] = static_cast<float>(p[2]);
            mesh.CellPos[base + 3u] = static_cast<float>(invCellAreaKm2);
        }

        // Cardinal directions in HealpixNeighbors8: 0 = W(-X), 2 = N(+Y), 4 = E(+X), 6 = S(-Y)
        // Adjacent corners around each cardinal edge k:
        //   edge 0 (W): corners SW (7) and NW (1)
        //   edge 1 (N): corners NW (1) and NE (3)
        //   edge 2 (E): corners NE (3) and SE (5)
        //   edge 3 (S): corners SE (5) and SW (7)
        constexpr std::array<int32_t, 4> k_CardinalIdx{ 0, 2, 4, 6 };
        constexpr std::array<int32_t, 4> k_CornerDiag{ 1, 3, 5, 7 }; // NW, NE, SE, SW
        constexpr std::array<std::array<int32_t, 2>, 4> k_CornerCards
        {{
            { 0, 2 }, // NW uses W, N
            { 2, 4 }, // NE uses N, E
            { 4, 6 }, // SE uses E, S
            { 6, 0 }, // SW uses S, W
        }};
        constexpr std::array<std::array<int32_t, 2>, 4> k_EdgeCornerPair
        {{
            { 3, 0 }, // W edge: SW -> NW
            { 0, 1 }, // N edge: NW -> NE
            { 1, 2 }, // E edge: NE -> SE
            { 2, 3 }, // S edge: SE -> SW
        }};

        std::unordered_map<uint64_t, uint32_t> edgeLookup;
        edgeLookup.reserve(static_cast<size_t>(cellCount) * 3u);

        mesh.EdgeCells.reserve(static_cast<size_t>(cellCount) * 4u);
        mesh.EdgeNormalLen.reserve(static_cast<size_t>(cellCount) * 8u);
        mesh.EdgeMidDist.reserve(static_cast<size_t>(cellCount) * 8u);

        for (int32_t i = 0; i < cellCount; ++i)
        {
            const std::array<int32_t, 8> n8 = planet::HealpixNeighbors8(static_cast<uint32_t>(i), order);
            const Vec3d rI = mesh.CellDirs[static_cast<size_t>(i)];

            // Compute 4 dual corner vertices of cell i (works cleanly for both 4-way and 24 3-way corners)
            std::array<Vec3d, 4> corners{};

            for (int32_t c = 0; c < 4; ++c)
            {
                Vec3d sum = Add3(rI, Add3(mesh.CellDirs[static_cast<size_t>(n8[static_cast<size_t>(k_CornerCards[static_cast<size_t>(c)][0])])],
                                          mesh.CellDirs[static_cast<size_t>(n8[static_cast<size_t>(k_CornerCards[static_cast<size_t>(c)][1])])]));
                const int32_t diag = n8[static_cast<size_t>(k_CornerDiag[static_cast<size_t>(c)])];

                if (diag >= 0)
                {
                    sum = Add3(sum, mesh.CellDirs[static_cast<size_t>(diag)]);
                }

                corners[static_cast<size_t>(c)] = Norm3(sum);
            }

            for (int32_t k = 0; k < 4; ++k)
            {
                const int32_t nb = n8[static_cast<size_t>(k_CardinalIdx[static_cast<size_t>(k)])];
                const int32_t a = std::min(i, nb);
                const int32_t b = std::max(i, nb);
                const uint64_t edgeKey = (static_cast<uint64_t>(a) << 32u) | static_cast<uint64_t>(b);

                auto it = edgeLookup.find(edgeKey);
                uint32_t edgeIdx = 0u;

                if (it == edgeLookup.end())
                {
                    edgeIdx = static_cast<uint32_t>(mesh.EdgeCells.size() / 2u);
                    edgeLookup.emplace(edgeKey, edgeIdx);

                    const Vec3d v0 = corners[static_cast<size_t>(k_EdgeCornerPair[static_cast<size_t>(k)][0])];
                    const Vec3d v1 = corners[static_cast<size_t>(k_EdgeCornerPair[static_cast<size_t>(k)][1])];
                    const Vec3d mE = Norm3(Add3(v0, v1));
                    const double edgeLen = GeodesicKm(v0, v1);

                    const Vec3d rA = mesh.CellDirs[static_cast<size_t>(a)];
                    const Vec3d rB = mesh.CellDirs[static_cast<size_t>(b)];
                    const double distAB = GeodesicKm(rA, rB);

                    Vec3d nE = Norm3(Cross3(Sub3(v1, v0), mE));

                    if (Dot3(nE, Sub3(rB, rA)) < 0.0)
                    {
                        nE = Scale3(nE, -1.0);
                    }

                    mesh.EdgeCells.push_back(static_cast<uint32_t>(a));
                    mesh.EdgeCells.push_back(static_cast<uint32_t>(b));

                    mesh.EdgeNormalLen.push_back(static_cast<float>(nE.X));
                    mesh.EdgeNormalLen.push_back(static_cast<float>(nE.Y));
                    mesh.EdgeNormalLen.push_back(static_cast<float>(nE.Z));
                    mesh.EdgeNormalLen.push_back(static_cast<float>(edgeLen));

                    mesh.EdgeMidDist.push_back(static_cast<float>(mE.X));
                    mesh.EdgeMidDist.push_back(static_cast<float>(mE.Y));
                    mesh.EdgeMidDist.push_back(static_cast<float>(mE.Z));
                    mesh.EdgeMidDist.push_back(static_cast<float>(distAB));
                }
                else
                {
                    edgeIdx = it->second;
                }

                const uint32_t packed = (i == a) ? edgeIdx : (edgeIdx | k_EdgeSignMask);
                mesh.CellEdges[static_cast<size_t>(i) * 4u + static_cast<size_t>(k)] = packed;
            }
        }

        mesh.EdgeCount = static_cast<int32_t>(mesh.EdgeCells.size() / 2u);

        // Validate discrete Gauss-Green closure sum_k (s_k * L_k * n_k) projected onto cell tangent plane
        double maxClosure = 0.0;

        for (int32_t i = 0; i < cellCount; ++i)
        {
            Vec3d sum{ 0.0, 0.0, 0.0 };

            for (int32_t k = 0; k < 4; ++k)
            {
                const uint32_t packed = mesh.CellEdges[static_cast<size_t>(i) * 4u + static_cast<size_t>(k)];
                const uint32_t eIdx = packed & ~k_EdgeSignMask;
                const double sgn = ((packed & k_EdgeSignMask) != 0u) ? -1.0 : 1.0;
                const size_t eBase = static_cast<size_t>(eIdx) * 4u;
                const double len = static_cast<double>(mesh.EdgeNormalLen[eBase + 3u]);
                const Vec3d nVec
                {
                    static_cast<double>(mesh.EdgeNormalLen[eBase + 0u]),
                    static_cast<double>(mesh.EdgeNormalLen[eBase + 1u]),
                    static_cast<double>(mesh.EdgeNormalLen[eBase + 2u]),
                };
                sum = Add3(sum, Scale3(nVec, sgn * len));
            }

            const Vec3d tang = ProjectTangent3(sum, mesh.CellDirs[static_cast<size_t>(i)]);
            maxClosure = std::max(maxClosure, Len3(tang) / dxKm);
        }

        mesh.MaxClosureErr = maxClosure;
        return mesh;
    }

    SphereSceneData BuildSphereScene(SphereSceneKind kind,
                                     const SphereMeshData& mesh,
                                     bool traits_enabled,
                                     double span_my_override,
                                     double capture_every_my,
                                     uint32_t seed,
                                     double land_fraction)
    {
        SphereSceneData scene{};
        const size_t nCells = static_cast<size_t>(mesh.CellCount);
        scene.T0.assign(nCells, 0.0f);
        scene.Trait0.assign(nCells, 0.0f);
        scene.DriveA.assign(nCells * 4u, 0.0f);
        scene.DriveB.assign(nCells * 4u, 0.0f);

        // CFL-based dt: Courant ~ 0.35 at 50 km/My for clean SSP-RK2 stability across skewed cells
        scene.DtMy = 0.35 * mesh.DxKm / k_DriveSpeedKmPerMy;

        if (kind == SphereSceneKind::SpinPole)
        {
            scene.Name = "spin_pole";
            const double spanMy = (span_my_override > 0.0) ? span_my_override : 150.0;
            scene.Steps = std::max(1, static_cast<int32_t>(std::round(spanMy / scene.DtMy)));
            scene.DriveBlendStartMy = 0.0;
            scene.DriveBlendEndMy = 0.0;

            // Place an asymmetric continent (main disc + attached peninsula) across a polar seam and 7-neighbor corner
            const Vec3d cMain = Norm3({ 0.55, 0.55, 0.63 });
            const Vec3d cPen = Norm3({ 0.25, 0.72, 0.65 });
            const double rMainKm = 2100.0;
            const double rPenKm = 950.0;
            const double rampKm = 180.0;

            // Rigid-body rotation axis tilted so the continent sweeps directly across the North Pole and seams
            const Vec3d omegaDir = Norm3({ 0.82, -0.57, 0.0 });
            const double omegaRadPerMy = k_DriveSpeedKmPerMy / k_PlanetRadiusKm;
            const Vec3d omega = Scale3(omegaDir, omegaRadPerMy);

            for (size_t i = 0u; i < nCells; ++i)
            {
                const Vec3d r = mesh.CellDirs[i];
                const double dMain = GeodesicKm(r, cMain);
                const double dPen = GeodesicKm(r, cPen);

                const double tMain = k_T0Km * std::clamp((rMainKm - dMain) / rampKm, 0.0, 1.0);
                const double tPen = k_T0Km * std::clamp((rPenKm - dPen) / rampKm, 0.0, 1.0);
                const double tVal = std::max(tMain, tPen);
                scene.T0[i] = static_cast<float>(tVal);

                if (traits_enabled && tVal > 0.0)
                {
                    const double traitVal = (dMain < 1400.0) ? 0.85 : -0.65;
                    scene.Trait0[i] = static_cast<float>(tVal * traitVal);
                }

                // Pure rigid rotation v = omega x (R * r)
                const Vec3d v = Cross3(omega, Scale3(r, k_PlanetRadiusKm));
                scene.DriveA[i * 4u + 0u] = static_cast<float>(v.X);
                scene.DriveA[i * 4u + 1u] = static_cast<float>(v.Y);
                scene.DriveA[i * 4u + 2u] = static_cast<float>(v.Z);
                scene.DriveB[i * 4u + 0u] = static_cast<float>(v.X);
                scene.DriveB[i * 4u + 1u] = static_cast<float>(v.Y);
                scene.DriveB[i * 4u + 2u] = static_cast<float>(v.Z);
            }

            scene.CaptureSteps = BuildCaptureSteps(scene.Steps, scene.DtMy, capture_every_my);

            return scene;
        }

        // G2 Earth-like 300 My scene: 5 continents (craton cores + soft margins),
        // D4 smooth spherical-harmonic poloidal + toroidal drive with supercontinent assembly -> breakup,
        // and 2 pulsed mantle plumes.
        // noise_earth has the same drive and plumes; only the continents and their traits come from noise.
        const bool noiseContinents = kind == SphereSceneKind::NoiseEarth;
        scene.Name = noiseContinents ? "noise_earth" : "g2_earth";
        const double spanMy = (span_my_override > 0.0) ? span_my_override : 300.0;
        scene.Steps = std::max(1, static_cast<int32_t>(std::round(spanMy / scene.DtMy)));
        scene.DriveBlendStartMy = 0.45 * spanMy;
        scene.DriveBlendEndMy = 0.60 * spanMy;

        // Smooth low-degree spherical-harmonic continent seed (independent of HEALPix order -> exact G2b invariance)
        struct ContLobe
        {
            Vec3d Center;
            double RadiusKm;
            double Trait;
        };

        const std::array<ContLobe, 7> lobes
        {{
            { Norm3({  0.85,  0.35,  0.38 }), 3100.0,  0.85 }, // Northern craton A
            { Norm3({  0.65,  0.68,  0.33 }), 1650.0, -0.75 }, // Soft peninsula on A
            { Norm3({ -0.30,  0.88,  0.37 }), 2850.0,  0.75 }, // Eastern craton B
            { Norm3({ -0.82,  0.22, -0.52 }), 3200.0,  0.80 }, // Southern craton C
            { Norm3({ -0.55, -0.72, -0.42 }), 1750.0, -0.70 }, // Soft belt on C
            { Norm3({  0.42, -0.84, -0.34 }), 2650.0,  0.65 }, // Western continent D
            { Norm3({  0.15, -0.25,  0.95 }), 1500.0, -0.85 }, // Polar terrane E (tests pole crossing!)
        }};

        const double rampKm = 260.0;
        const std::span<const ContLobe> activeLobes = noiseContinents
            ? std::span<const ContLobe>{}
            : std::span<const ContLobe>{ lobes };

        // D4 smooth poloidal (Phi) + toroidal (Psi) potentials evaluated analytically from low-degree harmonics
        // (zero toroidal l=1, pure l=2..4 spherical harmonics -> completely resolution-independent).
        const auto evalDrive = [](Vec3d r, bool breakupPhase) -> Vec3d
        {
            const double x = r.X;
            const double y = r.Y;
            const double z = r.Z;

            // Analytic gradients of smooth l=2,3 spherical harmonics on the unit sphere (grad_s f = ProjectTangent(grad f, r))
            Vec3d gradPhi{};
            Vec3d gradPsi{};

            if (!breakupPhase)
            {
                // Assembly: downwelling near (+0.2, +0.9, +0.2) and (-0.2, -0.9, -0.2) + toroidal shear/spin
                // Phi1 = x*y + 0.6*y*z + 0.4*(3*z^2 - 1)/2 + 0.5*(x^2 - y^2)
                gradPhi =
                {
                    y + 1.0 * x - 0.8 * z,
                    x + 0.6 * z - 1.0 * y + 0.9 * (1.0 - 2.0 * y * y),
                    0.6 * y + 1.2 * z - 0.8 * x,
                };
                // Toroidal Psi (l=2,3 only, zero l=1): gives continent rotation and oblique collision
                gradPsi =
                {
                    0.7 * z - 0.5 * y,
                    0.7 * z - 0.5 * x,
                    0.7 * (x + y) + 0.6 * (x * x - y * y),
                };
            }
            else
            {
                // Breakup: upwelling under assembled supercontinent + new orthogonal convergence
                gradPhi =
                {
                    -0.9 * x - 0.7 * y + 0.6 * z,
                    -0.7 * x + 1.1 * y - 0.8 * z,
                    0.6 * x - 0.8 * y - 0.9 * z,
                };
                gradPsi =
                {
                    -0.6 * z + 0.8 * y,
                    0.8 * x + 0.5 * z,
                    -0.6 * x + 0.5 * y - 0.5 * (x * x - y * y),
                };
            }

            const Vec3d uPol = ProjectTangent3(gradPhi, r);
            const Vec3d uTor = Cross3(r, ProjectTangent3(gradPsi, r));
            return Add3(Scale3(uPol, 28.0), Scale3(uTor, 22.0));
        };

        // Normalize peak drive speed to 50 km/My so CFL is exact
        double maxSpeedA = 1.0;
        double maxSpeedB = 1.0;

        for (size_t i = 0u; i < nCells; ++i)
        {
            maxSpeedA = std::max(maxSpeedA, Len3(evalDrive(mesh.CellDirs[i], false)));
            maxSpeedB = std::max(maxSpeedB, Len3(evalDrive(mesh.CellDirs[i], true)));
        }

        const double scaleA = k_DriveSpeedKmPerMy / maxSpeedA;
        const double scaleB = k_DriveSpeedKmPerMy / maxSpeedB;

        for (size_t i = 0u; i < nCells; ++i)
        {
            const Vec3d r = mesh.CellDirs[i];

            // Perturb radius slightly with smooth l=3,4 harmonics so coastlines are organic (not circles)
            const double coastWarpKm = 280.0 * (r.X * r.Y * r.Z * 3.0 + 0.35 * (r.X * r.X - r.Y * r.Y) * r.Z);

            double tBest = 0.0;
            double traitWeighted = 0.0;
            double weightSum = 0.0;

            for (const ContLobe& lobe : activeLobes)
            {
                const double d = GeodesicKm(r, lobe.Center) + coastWarpKm;
                const double tLobe = k_T0Km * std::clamp((lobe.RadiusKm - d) / rampKm, 0.0, 1.0);

                if (tLobe > 0.0)
                {
                    tBest = std::max(tBest, tLobe);
                    const double w = tLobe * tLobe;
                    traitWeighted += w * lobe.Trait;
                    weightSum += w;
                }
            }

            scene.T0[i] = static_cast<float>(tBest);

            if (traits_enabled && tBest > 0.0 && weightSum > 0.0)
            {
                const double tr = std::clamp(traitWeighted / weightSum, -1.0, 1.0);
                scene.Trait0[i] = static_cast<float>(tBest * tr);
            }

            const Vec3d vA = Scale3(evalDrive(r, false), scaleA);
            const Vec3d vB = Scale3(evalDrive(r, true), scaleB);
            scene.DriveA[i * 4u + 0u] = static_cast<float>(vA.X);
            scene.DriveA[i * 4u + 1u] = static_cast<float>(vA.Y);
            scene.DriveA[i * 4u + 2u] = static_cast<float>(vA.Z);
            scene.DriveB[i * 4u + 0u] = static_cast<float>(vB.X);
            scene.DriveB[i * 4u + 1u] = static_cast<float>(vB.Y);
            scene.DriveB[i * 4u + 2u] = static_cast<float>(vB.Z);
        }

        if (noiseContinents)
        {
            SeedNoiseContinents(mesh, seed, land_fraction, traits_enabled, scene);
        }

        // Two pulsed mantle plumes
        scene.Plumes.push_back(SpherePlumeSpec
        {
            .Dir = Norm3({ 0.45, 0.78, 0.42 }),
            .SigmaKm = 220.0,
            .PeakRateKmPerMy = 0.70,
            .PeriodMy = 40.0,
            .OnMy = 12.0,
        });
        scene.Plumes.push_back(SpherePlumeSpec
        {
            .Dir = Norm3({ -0.60, -0.55, -0.58 }),
            .SigmaKm = 240.0,
            .PeakRateKmPerMy = 0.65,
            .PeriodMy = 45.0,
            .OnMy = 14.0,
        });

        scene.CaptureSteps = BuildCaptureSteps(scene.Steps, scene.DtMy, capture_every_my);

        return scene;
    }

    std::vector<int32_t> BuildCaptureSteps(int32_t total_steps, double dt_my, double capture_every_my)
    {
        std::vector<int32_t> steps;

        if (capture_every_my > 0.0 && dt_my > 0.0)
        {
            const double spanMy = static_cast<double>(total_steps) * dt_my;
            const int32_t count = std::max(1, static_cast<int32_t>(std::floor(spanMy / capture_every_my + 1e-6)));
            steps.reserve(static_cast<size_t>(count) + 2u);

            for (int32_t f = 0; f <= count; ++f)
            {
                const int32_t st = std::clamp(
                    static_cast<int32_t>(std::round(static_cast<double>(f) * capture_every_my / dt_my)),
                    0,
                    total_steps);

                if (steps.empty() || steps.back() != st)
                {
                    steps.push_back(st);
                }
            }

            if (steps.empty() || steps.back() != total_steps)
            {
                steps.push_back(total_steps);
            }

            return steps;
        }

        const int32_t frameCount = 7;
        steps.reserve(static_cast<size_t>(frameCount));

        for (int32_t f = 0; f < frameCount; ++f)
        {
            const int32_t st = static_cast<int32_t>(std::round(
                static_cast<double>(f) * static_cast<double>(total_steps) / static_cast<double>(frameCount - 1)));
            steps.push_back(st);
        }

        return steps;
    }

    double ComputeWaterVolumeForSeaLevel(std::span<const float> thickness, double cell_area_km2, double sea_level_km) noexcept
    {
        double vol = 0.0;

        for (const float tVal : thickness)
        {
            const double elev = (tVal > static_cast<float>(k_EpsKm))
                ? (static_cast<double>(tVal) - k_T0Km) * k_ElevPerT
                : k_OceanFloorKm;

            if (sea_level_km > elev)
            {
                vol += (sea_level_km - elev);
            }
        }

        return vol * cell_area_km2;
    }

    double SolveSeaLevelForWaterVolume(std::span<const float> thickness, double cell_area_km2, double target_water_vol) noexcept
    {
        double lo = -6.0;
        double hi = 10.0;

        for (int32_t it = 0; it < 40; ++it)
        {
            const double mid = 0.5 * (lo + hi);
            const double vol = ComputeWaterVolumeForSeaLevel(thickness, cell_area_km2, mid);

            if (vol < target_water_vol)
            {
                lo = mid;
            }
            else
            {
                hi = mid;
            }
        }

        return 0.5 * (lo + hi);
    }

    double SolveInitialSeaLevelForLandFraction(std::span<const float> thickness, double target_land_frac) noexcept
    {
        std::vector<double> elevs;
        elevs.reserve(thickness.size());

        for (const float tVal : thickness)
        {
            const double elev = (tVal > static_cast<float>(k_EpsKm))
                ? (static_cast<double>(tVal) - k_T0Km) * k_ElevPerT
                : k_OceanFloorKm;
            elevs.push_back(elev);
        }

        std::ranges::sort(elevs);
        const size_t idx = std::min(
            elevs.size() - 1u,
            static_cast<size_t>(std::round((1.0 - target_land_frac) * static_cast<double>(elevs.size()))));
        return std::max(elevs[idx], -0.8);
    }

    double PlumeOnTime(double t0, double t1, double period_my, double on_my) noexcept
    {
        if (period_my <= 0.0 || on_my <= 0.0)
        {
            return 0.0;
        }

        const int64_t kStart = static_cast<int64_t>(std::floor(t0 / period_my));
        const int64_t kEnd = static_cast<int64_t>(std::floor(t1 / period_my));
        double total = 0.0;

        for (int64_t k = kStart; k <= kEnd; ++k)
        {
            const double winStart = static_cast<double>(k) * period_my;
            const double winEnd = winStart + on_my;
            const double lo = std::max(t0, winStart);
            const double hi = std::min(t1, winEnd);

            if (hi > lo)
            {
                total += (hi - lo);
            }
        }

        return total;
    }

    UniformsHost MakeUniforms(const SphereMeshData& mesh,
                              const SphereSceneData& scene,
                              const RunOptions& options,
                              int32_t smooth_sweeps,
                              int32_t channel_substeps)
    {
        // Physical Airy GPE: KgOverA0 = g * rho_c * (1 - rho_c / rho_m) / (2 * a0_eff) * sec_per_My
        const double basalDrag = std::max(options.BasalDragPaSPerM, 1e10);
        const double kgOverA0 = k_GravityMPerS2 * k_RhoCrustKgPerM3 * k_ElevPerT
            / (2.0 * basalDrag) * k_SecondsPerMy;
        const double lcKm = std::sqrt(
            2.0 * kgOverA0 * k_LithosphereKm * k_LithosphereKm * k_LithosphereKm / (k_Argand * k_ArgandU0));

        const double edotDecayW = std::exp(-scene.DtMy / k_TauEMy);
        const double smoothK = (k_LwKm * k_LwKm) / (2.0 * static_cast<double>(smooth_sweeps));

        const double hMeters = k_ChannelHMaxKm * 1000.0;
        const double kappaPerS = (k_RhoCrustKgPerM3 * k_GravityMPerS2) * (hMeters * hMeters * hMeters)
            / (12.0 * k_ChannelMuPaS);
        const double kFull = kappaPerS * 1e-6 * k_SecondsPerMy * k_ElevPerT;
        const double channelKSub = (scene.DtMy / static_cast<double>(channel_substeps)) * kFull;

        UniformsHost u{};
        u.CellCount = static_cast<uint32_t>(mesh.CellCount);
        u.EdgeCount = static_cast<uint32_t>(mesh.EdgeCount);
        u.Order = mesh.Order;
        u.PlanetRadiusKm = static_cast<float>(k_PlanetRadiusKm);

        u.CellAreaKm2 = static_cast<float>(mesh.CellAreaKm2);
        u.InvCellAreaKm2 = static_cast<float>(1.0 / mesh.CellAreaKm2);
        u.DxKm = static_cast<float>(mesh.DxKm);
        u.DtMy = static_cast<float>(scene.DtMy);

        u.T0Km = static_cast<float>(k_T0Km);
        u.EpsKm = static_cast<float>(k_EpsKm);
        u.ExWKm = static_cast<float>(k_ExWKm);
        u.LcKm = static_cast<float>(lcKm);

        u.LminKm = static_cast<float>(k_LminKm);
        u.KgOverA0 = static_cast<float>(kgOverA0);
        u.EdotYPerMy = static_cast<float>(k_EdotYPerMy);
        u.AFloor = static_cast<float>(k_AFloor);

        u.EdotDecayW = static_cast<float>(edotDecayW);
        u.SmoothK = static_cast<float>(smoothK);
        u.ThincBeta = static_cast<float>(k_ThincBeta);
        // A sea level below every thickness turns THINC off: no coast cell passes the test in AdvectEdgeFluxCS.
        u.ThincSeaKm = options.ThincEnabled ? static_cast<float>(k_ThincSeaKm) : -1.0f;

        u.ChannelKSub = static_cast<float>(channelKSub);
        u.ChannelOnsetKm = static_cast<float>(k_ChannelOnsetKm);
        u.ChannelHMaxKm = static_cast<float>(k_ChannelHMaxKm);
        u.ChannelRecvLoKm = static_cast<float>(k_ChannelRecvLoKm);

        u.ChannelRecvHiKm = static_cast<float>(k_ChannelRecvHiKm);
        u.PtCfl = options.PtCfl;
        u.PtDamp = options.PtDamp;
        u.TraitLog2Span = options.TraitsEnabled ? 2.0f : 0.0f;

        u.PlumeRampLoKm = static_cast<float>(k_PlumeRampLoKm);
        u.PlumeRampWidthKm = static_cast<float>(k_PlumeRampWidthKm);
        u.PlumeCount = static_cast<uint32_t>(std::min<size_t>(scene.Plumes.size(), 4u));
        u.Flags = 0u;

        for (size_t p = 0u; p < scene.Plumes.size() && p < 4u; ++p)
        {
            const SpherePlumeSpec& pl = scene.Plumes[p];
            u.Plumes[p].x = static_cast<float>(pl.Dir.X);
            u.Plumes[p].y = static_cast<float>(pl.Dir.Y);
            u.Plumes[p].z = static_cast<float>(pl.Dir.Z);
            u.Plumes[p].w = static_cast<float>(1.0 / (2.0 * pl.SigmaKm * pl.SigmaKm));
        }

        u.RuptureKm = static_cast<float>(k_T0Km / k_RuptureStretchFactor);

        return u;
    }

    void BuildGraph(loom::GraphBuilder& graph, const GraphConfig& cfg, std::vector<MgLevelKeys>& out_level_keys)
    {
        const int64_t cellF1Bytes = static_cast<int64_t>(cfg.CellCount) * static_cast<int64_t>(sizeof(float));
        const int64_t cellF2Bytes = cellF1Bytes * 2;
        const int64_t cellF4Bytes = cellF1Bytes * 4;
        const int64_t cellU4Bytes = static_cast<int64_t>(cfg.CellCount) * static_cast<int64_t>(sizeof(uint32_t)) * 4;
        const int64_t edgeU2Bytes = static_cast<int64_t>(cfg.EdgeCount) * static_cast<int64_t>(sizeof(uint32_t)) * 2;
        const int64_t edgeF1Bytes = static_cast<int64_t>(cfg.EdgeCount) * static_cast<int64_t>(sizeof(float));
        const int64_t edgeF4Bytes = edgeF1Bytes * 4;
        const int64_t partialBytes = static_cast<int64_t>(cfg.PartialCount) * static_cast<int64_t>(sizeof(float));

        // Imported persistent buffers
        graph.Import(loom::BufferImportDeclaration{ .Key = ParamsKey, .ByteSize = static_cast<int64_t>(sizeof(UniformsHost)) });
        graph.Import(loom::BufferImportDeclaration{ .Key = CellPosKey, .ByteSize = cellF4Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = CellEdgesKey, .ByteSize = cellU4Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = EdgeCellsKey, .ByteSize = edgeU2Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = EdgeNormalLenKey, .ByteSize = edgeF4Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = EdgeMidDistKey, .ByteSize = edgeF4Bytes });

        graph.Import(loom::BufferImportDeclaration{ .Key = ThicknessKey, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = VolcKey, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = TraitKey, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = EdotKey, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = DriveAKey, .ByteSize = cellF4Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = DriveBKey, .ByteSize = cellF4Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = VelKey, .ByteSize = cellF4Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = PtDvKey, .ByteSize = cellF4Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = NormResultKey, .ByteSize = static_cast<int64_t>(sizeof(float)) });

        const auto declarePersistent = [&](loom::ResourceKey<loom::Buffer> key, int64_t bytes)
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
        };

        const auto declareFrame = [&](loom::ResourceKey<loom::Buffer> key, int64_t bytes)
        {
            graph.Declare(loom::BufferDeclaration
            {
                .Key = key,
                .Lifetime = loom::ResourceLifetime::Frame,
                .Size = loom::SizeSource::Bytes(bytes),
                .Cpu = loom::CpuAccess::None,
                .HistoryDepth = 0,
                .NoHistoryAction = loom::OnNoHistory::Invalid,
            });
        };

        // Persistent graph-owned solve buffers (live across Prep -> PtBatch -> VelAndEdot)
        declarePersistent(CellCoeffKey, cellF4Bytes);
        declarePersistent(CellForceKey, cellF4Bytes);
        declarePersistent(CellGradKey, cellF4Bytes);
        declarePersistent(EdgeTractionKey, edgeF4Bytes);

        // Multigrid levels: level 0 shares the simulation's mesh, coefficient, gradient and traction keys. The
        // pseudo-transient solve has no levels.
        const int32_t levelCount = cfg.LevelGalEntries.empty() ? 0 : static_cast<int32_t>(cfg.LevelCells.size());
        const auto runtimeKey = [&graph](const std::string& name)
        {
            return *loom::ResourceKey<loom::Buffer>::FromName(graph, name);
        };

        out_level_keys.clear();

        for (int32_t level = 0; level < levelCount; ++level)
        {
            const std::string prefix = (level == 0) ? std::string{ "Sphere." } : std::format("Sphere.L{}.", level);
            out_level_keys.push_back(MgLevelKeys
            {
                .Prefix = prefix,
                .Params = runtimeKey(prefix + "Params"),
                .CellPos = runtimeKey(prefix + "CellPos"),
                .CellEdges = runtimeKey(prefix + "CellEdges"),
                .EdgeCells = runtimeKey(prefix + "EdgeCells"),
                .EdgeNormalLen = runtimeKey(prefix + "EdgeNormalLen"),
                .EdgeMidDist = runtimeKey(prefix + "EdgeMidDist"),
                .CellCoeff = runtimeKey(prefix + "CellCoeff"),
                .CellGrad = runtimeKey(prefix + "CellGrad"),
                .EdgeTraction = runtimeKey(prefix + "EdgeTraction"),
                .MgX = runtimeKey(prefix + "MgX"),
                .MgB = runtimeKey(prefix + "MgB"),
                .MgR = runtimeKey(prefix + "MgR"),
                .GalRowStart = runtimeKey(prefix + "GalRowStart"),
                .GalCols = runtimeKey(prefix + "GalCols"),
                .GalBlocks = runtimeKey(prefix + "GalBlocks"),
                .ProlongIdx = runtimeKey(prefix + "ProlongIdx"),
                .ProlongW = runtimeKey(prefix + "ProlongW"),
                .ProlongNorm = runtimeKey(prefix + "ProlongNorm"),
                .RestrictStart = runtimeKey(prefix + "RestrictStart"),
                .RestrictList = runtimeKey(prefix + "RestrictList"),
            });
        }

        for (int32_t level = 0; level < levelCount; ++level)
        {
            const MgLevelKeys& keys = out_level_keys[static_cast<size_t>(level)];
            const int64_t cells = cfg.LevelCells[static_cast<size_t>(level)];
            const int64_t f1 = cells * static_cast<int64_t>(sizeof(float));
            const int64_t galEntries = cfg.LevelGalEntries[static_cast<size_t>(level)];

            // Coarse levels are Galerkin: they need positions, land masks and the transfer tables, not the mesh edges
            if (level > 0)
            {
                graph.Import(loom::BufferImportDeclaration{ .Key = keys.Params, .ByteSize = static_cast<int64_t>(sizeof(UniformsHost)) });
                graph.Import(loom::BufferImportDeclaration{ .Key = keys.CellPos, .ByteSize = f1 * 4 });
                graph.Import(loom::BufferImportDeclaration{ .Key = keys.RestrictStart, .ByteSize = (cells + 1) * 4 });
                graph.Import(loom::BufferImportDeclaration
                {
                    .Key = keys.RestrictList,
                    .ByteSize = static_cast<int64_t>(cfg.LevelRestrictEntries[static_cast<size_t>(level)]) * 8,
                });
                declarePersistent(keys.CellCoeff, f1 * 4);
            }
            else
            {
                graph.Import(loom::BufferImportDeclaration{ .Key = GalColourKey, .ByteSize = f1 });
                declarePersistent(GalProbeXKey, f1 * 4);
                declarePersistent(GalProbeYKey, f1 * 4);
            }

            graph.Import(loom::BufferImportDeclaration{ .Key = keys.GalRowStart, .ByteSize = (cells + 1) * 4 });
            graph.Import(loom::BufferImportDeclaration{ .Key = keys.GalCols, .ByteSize = galEntries * 4 });
            declarePersistent(keys.GalBlocks, galEntries * 16);

            // The residual and the transfer tables exist on every level but the coarsest
            if (level + 1 < levelCount)
            {
                graph.Import(loom::BufferImportDeclaration{ .Key = keys.ProlongIdx, .ByteSize = f1 * 4 });
                graph.Import(loom::BufferImportDeclaration{ .Key = keys.ProlongW, .ByteSize = f1 * 4 });
                declarePersistent(keys.ProlongNorm, f1);
                declarePersistent(keys.MgR, f1 * 4);
            }

            declarePersistent(keys.MgX, f1 * 4);
            declarePersistent(keys.MgB, f1 * 4);
        }

        if (levelCount > 0)
        {
            graph.Import(loom::BufferImportDeclaration{ .Key = BicgScalarsKey, .ByteSize = k_BicgScalarCount * static_cast<int64_t>(sizeof(float)) });

            for (const loom::ResourceKey<loom::Buffer> key : { BiRKey, BiR0Key, BiPKey, BiVKey, BiSKey, BiTKey, BiPhKey, BiShKey })
            {
                declarePersistent(key, cellF4Bytes);
            }
        }

        // Frame-lifetime scratch buffers
        declareFrame(PartialNormKey, partialBytes);
        declareFrame(SmoothAKey, cellF1Bytes);
        declareFrame(SmoothBKey, cellF1Bytes);
        declareFrame(AdvectGradKey, cellF4Bytes);
        declareFrame(AdvectRangeKey, cellF2Bytes);
        declareFrame(EdgeFluxKey, edgeF1Bytes);
        declareFrame(ScaleKey, cellF1Bytes);
        declareFrame(ThicknessStage1Key, cellF1Bytes);
        declareFrame(VolcStage1Key, cellF1Bytes);
        declareFrame(TraitStage1Key, cellF1Bytes);
        declareFrame(ThicknessScratchKey, cellF1Bytes);
        declareFrame(VolcScratchKey, cellF1Bytes);
        declareFrame(TraitScratchKey, cellF1Bytes);

        // GPU map sheet image for FrameCapture
        graph.Declare(loom::ImageDeclaration
        {
            .Key = SheetImageKey,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Format = lodestone::TextureFormat::RGBA8Unorm,
            .Extent = loom::ExtentSource::Fixed(static_cast<int32_t>(cfg.SheetWidth),
                                                static_cast<int32_t>(cfg.SheetHeight),
                                                1),
            .Mips = loom::MipSource::One(),
            .Layers = loom::LayerSource::Fixed(1),
            .Cpu = loom::CpuAccess::Readback,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid,
        });

        const auto makeKey = [&](std::string_view name) -> loom::PassKey
        {
            return *loom::PassKey::FromName(graph, name);
        };

        constexpr loom::RunPolicy k_Trigger = loom::RunPolicy::OnTrigger;
        constexpr loom::QueueAffinity k_Queue = loom::QueueAffinity::Graphics;

        const auto buildSequence = [&](loom::SequenceBuilder& seq)
        {
            // -----------------------------------------------------------------
            // Group 1: PrepGroup
            // -----------------------------------------------------------------
            {
                loom::PassGroupScope scope = seq.OpenGroup(PrepGroup);

                const auto prepCells = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "PrepCellsCS");
                    pass.Bind("Uniforms", ParamsKey);
                    pass.BindFrameStart("ThicknessIn", ThicknessKey);
                    pass.BindFrameStart("TraitIn", TraitKey);
                    pass.BindFrameStart("EdotIn", EdotKey);
                    pass.Bind("CellCoeffOut", CellCoeffKey, loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(cfg.CellCount, 1, 1);
                };

                const auto prepForce = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "PrepForceCS");
                    pass.Bind("Uniforms", ParamsKey);
                    pass.Bind("CellPosIn", CellPosKey);
                    pass.Bind("CellEdgesIn", CellEdgesKey);
                    pass.Bind("EdgeCellsIn", EdgeCellsKey);
                    pass.Bind("EdgeNormalLenIn", EdgeNormalLenKey);
                    pass.Bind("EdgeMidDistIn", EdgeMidDistKey);
                    pass.Bind("CellCoeffIn", CellCoeffKey);
                    pass.Bind("DriveAIn", DriveAKey);
                    pass.Bind("DriveBIn", DriveBKey);
                    pass.Bind("CellForceOut", CellForceKey, loom::AccessModifier::WriteOnly);
                    pass.Params(PrepForcePushKey);
                    pass.DispatchThreads(cfg.CellCount, 1, 1);
                };

                const auto rhsNorm = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "RhsNormCS");
                    pass.Bind("Uniforms", ParamsKey);
                    pass.Bind("CellCoeffIn", CellCoeffKey);
                    pass.Bind("CellForceIn", CellForceKey);
                    pass.Bind("PartialNormOut", PartialNormKey, loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(cfg.CellCount, 1, 1);
                };

                const auto rhsFinish = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "ReduceNormFinishCS");
                    pass.Bind("PartialNormIn", PartialNormKey);
                    pass.Bind("NormResultOut", NormResultKey, loom::AccessModifier::WriteOnly);
                    pass.StaticParams(ReduceFinishParams{ .partialCount = static_cast<uint32_t>(cfg.PartialCount) });
                    pass.DispatchThreads(k_ReduceThreads, 1, 1);
                };

                seq.AddDispatch(makeKey("Sphere.PrepCells"), k_Trigger, k_Queue, prepCells);
                seq.AddDispatch(makeKey("Sphere.PrepForce"), k_Trigger, k_Queue, prepForce);
                seq.AddDispatch(makeKey("Sphere.RhsNorm"), k_Trigger, k_Queue, rhsNorm);
                seq.AddDispatch(makeKey("Sphere.RhsNormFinish"), k_Trigger, k_Queue, rhsFinish);
            }

            // -----------------------------------------------------------------
            // Group 2: PtBatchGroup (32 PT iters + residual norm)
            // -----------------------------------------------------------------
            {
                loom::PassGroupScope scope = seq.OpenGroup(PtBatchGroup);

                const auto ptGrad = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "PtCellGradCS");
                    pass.Bind("Uniforms", ParamsKey);
                    pass.Bind("CellPosIn", CellPosKey);
                    pass.Bind("CellEdgesIn", CellEdgesKey);
                    pass.Bind("EdgeCellsIn", EdgeCellsKey);
                    pass.Bind("EdgeNormalLenIn", EdgeNormalLenKey);
                    pass.Bind("CellCoeffIn", CellCoeffKey);
                    pass.Bind("VelIn", VelKey);
                    pass.Bind("CellGradOut", CellGradKey, loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(cfg.CellCount, 1, 1);
                };

                const auto ptTraction = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "PtEdgeTractionCS");
                    pass.Bind("Uniforms", ParamsKey);
                    pass.Bind("CellPosIn", CellPosKey);
                    pass.Bind("EdgeCellsIn", EdgeCellsKey);
                    pass.Bind("EdgeNormalLenIn", EdgeNormalLenKey);
                    pass.Bind("EdgeMidDistIn", EdgeMidDistKey);
                    pass.Bind("CellCoeffIn", CellCoeffKey);
                    pass.Bind("VelIn", VelKey);
                    pass.Bind("CellGradIn", CellGradKey);
                    pass.Bind("EdgeTractionOut", EdgeTractionKey, loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(cfg.EdgeCount, 1, 1);
                };

                const auto ptUpdate = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "PtUpdateCS");
                    pass.Bind("Uniforms", ParamsKey);
                    pass.Bind("CellPosIn", CellPosKey);
                    pass.Bind("CellEdgesIn", CellEdgesKey);
                    pass.Bind("CellCoeffIn", CellCoeffKey);
                    pass.Bind("CellForceIn", CellForceKey);
                    pass.Bind("EdgeTractionIn", EdgeTractionKey);
                    pass.Bind("VelRW", VelKey);
                    pass.Bind("PtDvRW", PtDvKey);
                    pass.DispatchThreads(cfg.CellCount, 1, 1);
                };

                for (int32_t iter = 0; iter < k_PtBatchSize; ++iter)
                {
                    seq.AddDispatch(makeKey(std::format("Sphere.PtGrad_{}", iter)), k_Trigger, k_Queue, ptGrad);
                    seq.AddDispatch(makeKey(std::format("Sphere.PtTraction_{}", iter)), k_Trigger, k_Queue, ptTraction);
                    seq.AddDispatch(makeKey(std::format("Sphere.PtUpdate_{}", iter)), k_Trigger, k_Queue, ptUpdate);
                }

                // Final stress/grad refresh + residual norm
                seq.AddDispatch(makeKey("Sphere.PtGradFinal"), k_Trigger, k_Queue, ptGrad);
                seq.AddDispatch(makeKey("Sphere.PtTractionFinal"), k_Trigger, k_Queue, ptTraction);

                const auto ptResid = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "PtResidualNormCS");
                    pass.Bind("Uniforms", ParamsKey);
                    pass.Bind("CellPosIn", CellPosKey);
                    pass.Bind("CellEdgesIn", CellEdgesKey);
                    pass.Bind("CellCoeffIn", CellCoeffKey);
                    pass.Bind("CellForceIn", CellForceKey);
                    pass.Bind("EdgeTractionIn", EdgeTractionKey);
                    pass.Bind("VelIn", VelKey);
                    pass.Bind("PartialNormOut", PartialNormKey, loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(cfg.CellCount, 1, 1);
                };

                const auto ptResidFinish = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "ReduceNormFinishCS");
                    pass.Bind("PartialNormIn", PartialNormKey);
                    pass.Bind("NormResultOut", NormResultKey, loom::AccessModifier::WriteOnly);
                    pass.StaticParams(ReduceFinishParams{ .partialCount = static_cast<uint32_t>(cfg.PartialCount) });
                    pass.DispatchThreads(k_ReduceThreads, 1, 1);
                };

                seq.AddDispatch(makeKey("Sphere.PtResidNorm"), k_Trigger, k_Queue, ptResid);
                seq.AddDispatch(makeKey("Sphere.PtResidFinish"), k_Trigger, k_Queue, ptResidFinish);
            }

            // -----------------------------------------------------------------
            // Groups 2b: multigrid-preconditioned BiCGStab (MgSetup, BicgInit, BicgIter, SolveFinal)
            // Each multigrid pass binds by name under its level's prefix; explicit binds are for the slots that read
            // another level or a BiCGStab vector.
            // -----------------------------------------------------------------
            if (levelCount > 0)
            {
                namespace sc = shaders::ContinuumSphere;
                const auto levelKeys = [&](int32_t level) -> const MgLevelKeys&
                {
                    return out_level_keys[static_cast<size_t>(level)];
                };

                const auto cellsOf = [&](int32_t level)
                {
                    return cfg.LevelCells[static_cast<size_t>(level)];
                };

                const auto edgesOf = [&](int32_t level)
                {
                    return cfg.LevelEdges[static_cast<size_t>(level)];
                };

                const auto setLevel = [&](int32_t level)
                {
                    seq.SetBindPrefix(levelKeys(level).Prefix);
                };

                const auto addByName = [&](const std::string& name, std::string_view entry,
                                           std::span<const std::string_view> bindings, int32_t threads)
                {
                    const auto build = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", entry);
                        pass.BindByName(bindings);
                        pass.DispatchThreads(threads, 1, 1);
                    };

                    seq.AddDispatch(makeKey(name), k_Trigger, k_Queue, build);
                };

                // Gradient and edge tractions of a level 0 vector (the BiCGStab products and the final velocity)
                const auto addTractionsOf = [&](const std::string& name, loom::ResourceKey<loom::Buffer> vec)
                {
                    const auto grad = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "PtCellGradCS");
                        pass.BindByName(sc::PtCellGradCS::Bindings);
                        pass.Bind("VelIn", vec);
                        pass.DispatchThreads(cfg.CellCount, 1, 1);
                    };

                    const auto traction = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "PtEdgeTractionCS");
                        pass.BindByName(sc::PtEdgeTractionCS::Bindings);
                        pass.Bind("VelIn", vec);
                        pass.DispatchThreads(cfg.EdgeCount, 1, 1);
                    };

                    seq.AddDispatch(makeKey(name + "Grad"), k_Trigger, k_Queue, grad);
                    seq.AddDispatch(makeKey(name + "Traction"), k_Trigger, k_Queue, traction);
                };

                // Block Jacobi sweeps on one level. Level 0 is matrix-free: gradient, tractions, update. Coarse levels
                // are Galerkin: residual, update.
                const auto addSweeps = [&](const std::string& name, int32_t level, uint32_t sweeps)
                {
                    const int32_t cells = cellsOf(level);
                    const int32_t edges = edgesOf(level);
                    const auto fineSweep = [&](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
                    {
                        switch (iteration.Index % 3u)
                        {
                        case 0u:
                            pass.Shader("ContinuumSphere", "PtCellGradCS");
                            pass.BindByName(sc::PtCellGradCS::Bindings);
                            pass.DispatchThreads(cells, 1, 1);
                            break;
                        case 1u:
                            pass.Shader("ContinuumSphere", "PtEdgeTractionCS");
                            pass.BindByName(sc::PtEdgeTractionCS::Bindings);
                            pass.DispatchThreads(edges, 1, 1);
                            break;
                        default:
                            pass.Shader("ContinuumSphere", "GalJacobiFineCS");
                            pass.BindByName(sc::GalJacobiFineCS::Bindings);
                            pass.StaticParams(GalJacobiFineParams{ .omega = k_GalJacobiOmega });
                            pass.DispatchThreads(cells, 1, 1);
                            break;
                        }
                    };

                    const auto coarseSweep = [&](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
                    {
                        switch (iteration.Index % 2u)
                        {
                        case 0u:
                            pass.Shader("ContinuumSphere", "GalResidualCS");
                            pass.BindByName(sc::GalResidualCS::Bindings);
                            pass.DispatchThreads(cells, 1, 1);
                            break;
                        default:
                            pass.Shader("ContinuumSphere", "GalUpdateCS");
                            pass.BindByName(sc::GalUpdateCS::Bindings);
                            pass.StaticParams(GalUpdateParams{ .omega = k_GalJacobiOmega });
                            pass.DispatchThreads(cells, 1, 1);
                            break;
                        }
                    };

                    if (level == 0)
                    {
                        seq.AddIterated(makeKey(name), sweeps * 3u, k_Trigger, k_Queue, fineSweep);
                    }
                    else
                    {
                        seq.AddIterated(makeKey(name), sweeps * 2u, k_Trigger, k_Queue, coarseSweep);
                    }
                };

                const auto addCopy = [&](const std::string& name, loom::ResourceKey<loom::Buffer> src,
                                         loom::ResourceKey<loom::Buffer> dst)
                {
                    const auto build = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "VecCopyCS");
                        pass.BindByName(sc::VecCopyCS::Bindings);
                        pass.Bind("VecSrcIn", src);
                        pass.Bind("VecDstOut", dst, loom::AccessModifier::WriteOnly);
                        pass.DispatchThreads(cfg.CellCount, 1, 1);
                    };

                    seq.AddDispatch(makeKey(name), k_Trigger, k_Queue, build);
                };

                const auto addZero = [&](const std::string& name, loom::ResourceKey<loom::Buffer> vec)
                {
                    const auto build = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "MgZeroCS");
                        pass.BindByName(sc::MgZeroCS::Bindings);
                        pass.Bind("MgX", vec);
                        pass.DispatchThreads(cfg.CellCount, 1, 1);
                    };

                    seq.AddDispatch(makeKey(name), k_Trigger, k_Queue, build);
                };

                const auto addApply = [&](const std::string& name, loom::ResourceKey<loom::Buffer> x,
                                          loom::ResourceKey<loom::Buffer> y)
                {
                    addTractionsOf(name, x);
                    const auto build = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "ApplyOpCS");
                        pass.BindByName(sc::ApplyOpCS::Bindings);
                        pass.Bind("OpXIn", x);
                        pass.Bind("OpOut", y, loom::AccessModifier::WriteOnly);
                        pass.DispatchThreads(cfg.CellCount, 1, 1);
                    };

                    seq.AddDispatch(makeKey(name + "Apply"), k_Trigger, k_Queue, build);
                };

                const auto addDot = [&](const std::string& name, loom::ResourceKey<loom::Buffer> a,
                                        loom::ResourceKey<loom::Buffer> b, uint32_t slot)
                {
                    const auto partial = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "DotPartialCS");
                        pass.BindByName(sc::DotPartialCS::Bindings);
                        pass.Bind("DotAIn", a);
                        pass.Bind("DotBIn", b);
                        pass.DispatchThreads(cfg.CellCount, 1, 1);
                    };

                    const auto finish = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "DotFinishCS");
                        pass.BindByName(sc::DotFinishCS::Bindings);
                        pass.StaticParams(DotFinishParams{ .partialCount = static_cast<uint32_t>(cfg.PartialCount), .slot = slot });
                        pass.DispatchThreads(k_ReduceThreads, 1, 1);
                    };

                    seq.AddDispatch(makeKey(name + "Partial"), k_Trigger, k_Queue, partial);
                    seq.AddDispatch(makeKey(name + "Finish"), k_Trigger, k_Queue, finish);
                };

                const auto addScalars = [&](const std::string& name, uint32_t mode)
                {
                    const auto build = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "BicgScalarsCS");
                        pass.BindByName(sc::BicgScalarsCS::Bindings);
                        pass.StaticParams(BicgScalarsParams{ .mode = mode });
                        pass.DispatchThreads(1, 1, 1);
                    };

                    seq.AddDispatch(makeKey(name), k_Trigger, k_Queue, build);
                };

                // z = M^-1 b: one V-cycle, b in level 0's MgB, z in level 0's MgX
                const auto addVCycle = [&](const std::string& tag)
                {
                    for (int32_t level = 0; level + 1 < levelCount; ++level)
                    {
                        const std::string at = std::format("Sphere.{}L{}", tag, level);
                        const MgLevelKeys& fine = levelKeys(level);
                        setLevel(level);
                        addByName(at + "Zero", "MgZeroCS", sc::MgZeroCS::Bindings, cellsOf(level));
                        addSweeps(at + "Pre", level, k_MgPreSweeps);

                        if (level == 0)
                        {
                            addByName(at + "ResGrad", "PtCellGradCS", sc::PtCellGradCS::Bindings, cellsOf(level));
                            addByName(at + "ResTraction", "PtEdgeTractionCS", sc::PtEdgeTractionCS::Bindings, edgesOf(level));
                            addByName(at + "Residual", "MgResidualCS", sc::MgResidualCS::Bindings, cellsOf(level));
                        }
                        else
                        {
                            addByName(at + "Residual", "GalResidualCS", sc::GalResidualCS::Bindings, cellsOf(level));
                        }

                        setLevel(level + 1);
                        const int32_t coarseCells = cellsOf(level + 1);
                        const auto restrictPass = [&](loom::DispatchBuilder& pass)
                        {
                            pass.Shader("ContinuumSphere", "MgRestrictCS");
                            pass.BindByName(sc::MgRestrictCS::Bindings);
                            pass.Bind("FineCoeffIn", fine.CellCoeff);
                            pass.Bind("FineRIn", fine.MgR);
                            pass.Bind("FineProlongWIn", fine.ProlongW);
                            pass.Bind("FineProlongNormIn", fine.ProlongNorm);
                            pass.DispatchThreads(coarseCells, 1, 1);
                        };

                        seq.AddDispatch(makeKey(at + "Restrict"), k_Trigger, k_Queue, restrictPass);
                    }

                    const int32_t coarsest = levelCount - 1;
                    const std::string atCoarsest = std::format("Sphere.{}L{}", tag, coarsest);
                    setLevel(coarsest);
                    addByName(atCoarsest + "Direct", "GalDirectCS", sc::GalDirectCS::Bindings, k_GalDirectThreads);

                    for (int32_t level = levelCount - 2; level >= 0; --level)
                    {
                        const std::string at = std::format("Sphere.{}L{}", tag, level);
                        const MgLevelKeys& coarse = levelKeys(level + 1);
                        setLevel(level);
                        const int32_t cells = cellsOf(level);
                        const auto prolongPass = [&](loom::DispatchBuilder& pass)
                        {
                            pass.Shader("ContinuumSphere", "MgProlongAddCS");
                            pass.BindByName(sc::MgProlongAddCS::Bindings);
                            pass.Bind("CoarseCoeffIn", coarse.CellCoeff);
                            pass.Bind("CoarseXIn", coarse.MgX);
                            pass.DispatchThreads(cells, 1, 1);
                        };

                        seq.AddDispatch(makeKey(at + "Prolong"), k_Trigger, k_Queue, prolongPass);
                        addSweeps(at + "Post", level, k_MgPostSweeps);
                    }

                    setLevel(0);
                };

                // MgSetup: coarse land masks, prolongation weight sums, the probed level 0 blocks, then R A P per level
                {
                    loom::PassGroupScope scope = seq.OpenGroup(MgSetupGroup);
                    setLevel(0);

                    for (int32_t level = 1; level < levelCount; ++level)
                    {
                        const MgLevelKeys& fine = levelKeys(level - 1);
                        setLevel(level);
                        const int32_t cells = cellsOf(level);
                        const auto coarsen = [&](loom::DispatchBuilder& pass)
                        {
                            pass.Shader("ContinuumSphere", "MgCoarsenCS");
                            pass.BindByName(sc::MgCoarsenCS::Bindings);
                            pass.Bind("FineCoeffIn", fine.CellCoeff);
                            pass.DispatchThreads(cells, 1, 1);
                        };

                        seq.AddDispatch(makeKey(std::format("Sphere.MgSetupCoarsenL{}", level)), k_Trigger, k_Queue, coarsen);

                        const MgLevelKeys& coarse = levelKeys(level);
                        setLevel(level - 1);
                        const int32_t fineCells = cellsOf(level - 1);
                        const auto norm = [&](loom::DispatchBuilder& pass)
                        {
                            pass.Shader("ContinuumSphere", "MgProlongNormCS");
                            pass.BindByName(sc::MgProlongNormCS::Bindings);
                            pass.Bind("CoarseCoeffIn", coarse.CellCoeff);
                            pass.DispatchThreads(fineCells, 1, 1);
                        };

                        seq.AddDispatch(makeKey(std::format("Sphere.MgSetupNormL{}", level - 1)), k_Trigger, k_Queue, norm);
                    }

                    // Probe the level 0 operator: per colour and frame axis, set the probe vector, apply the operator,
                    // scatter the result into the blocks of the rows it reaches
                    setLevel(0);
                    const int32_t cells0 = cellsOf(0);
                    const int32_t edges0 = edgesOf(0);
                    const auto probe = [&](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
                    {
                        const uint32_t probeIndex = iteration.Index / 5u;
                        const uint32_t colour = probeIndex / 2u;
                        const uint32_t comp = probeIndex % 2u;

                        switch (iteration.Index % 5u)
                        {
                        case 0u:
                            pass.Shader("ContinuumSphere", "GalProbeSetCS");
                            pass.BindByName(sc::GalProbeSetCS::Bindings);
                            pass.StaticParams(GalProbeSetParams{ .colour = colour, .comp = comp });
                            pass.DispatchThreads(cells0, 1, 1);
                            break;
                        case 1u:
                            pass.Shader("ContinuumSphere", "PtCellGradCS");
                            pass.BindByName(sc::PtCellGradCS::Bindings);
                            pass.Bind("VelIn", GalProbeXKey);
                            pass.DispatchThreads(cells0, 1, 1);
                            break;
                        case 2u:
                            pass.Shader("ContinuumSphere", "PtEdgeTractionCS");
                            pass.BindByName(sc::PtEdgeTractionCS::Bindings);
                            pass.Bind("VelIn", GalProbeXKey);
                            pass.DispatchThreads(edges0, 1, 1);
                            break;
                        case 3u:
                            pass.Shader("ContinuumSphere", "ApplyOpCS");
                            pass.BindByName(sc::ApplyOpCS::Bindings);
                            pass.Bind("OpXIn", GalProbeXKey);
                            pass.Bind("OpOut", GalProbeYKey, loom::AccessModifier::WriteOnly);
                            pass.DispatchThreads(cells0, 1, 1);
                            break;
                        default:
                            pass.Shader("ContinuumSphere", "GalProbeScatterCS");
                            pass.BindByName(sc::GalProbeScatterCS::Bindings);
                            pass.StaticParams(GalProbeScatterParams{ .colour = colour, .comp = comp });
                            pass.DispatchThreads(cells0, 1, 1);
                            break;
                        }
                    };

                    seq.AddIterated(makeKey("Sphere.MgSetupProbe"), cfg.ProbeColours * 2u * 5u, k_Trigger, k_Queue, probe);

                    for (int32_t level = 1; level < levelCount; ++level)
                    {
                        const MgLevelKeys& fine = levelKeys(level - 1);
                        setLevel(level);
                        const int32_t cells = cellsOf(level);
                        const auto rap = [&](loom::DispatchBuilder& pass)
                        {
                            pass.Shader("ContinuumSphere", "GalRapCS");
                            pass.BindByName(sc::GalRapCS::Bindings);
                            pass.Bind("FineCoeffIn", fine.CellCoeff);
                            pass.Bind("FineCellPosIn", fine.CellPos);
                            pass.Bind("FineProlongIdxIn", fine.ProlongIdx);
                            pass.Bind("FineProlongWIn", fine.ProlongW);
                            pass.Bind("FineProlongNormIn", fine.ProlongNorm);
                            pass.Bind("FineGalRowStartIn", fine.GalRowStart);
                            pass.Bind("FineGalColsIn", fine.GalCols);
                            pass.Bind("FineGalBlocksIn", fine.GalBlocks);
                            pass.DispatchThreads(cells, 1, 1);
                        };

                        seq.AddDispatch(makeKey(std::format("Sphere.MgSetupRapL{}", level)), k_Trigger, k_Queue, rap);
                    }

                    setLevel(0);
                }

                // BicgInit: r = f - A x (x = the last step's velocity), r0 = r, p = v = 0, the scalars, (f, f), (r, r)
                {
                    loom::PassGroupScope scope = seq.OpenGroup(BicgInitGroup);
                    setLevel(0);
                    addTractionsOf("Sphere.BicgInitVel", VelKey);
                    const auto residual = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "MgResidualCS");
                        pass.BindByName(sc::MgResidualCS::Bindings);
                        pass.Bind("MgBIn", CellForceKey);
                        pass.Bind("MgXIn", VelKey);
                        pass.Bind("MgROut", BiRKey, loom::AccessModifier::WriteOnly);
                        pass.DispatchThreads(cfg.CellCount, 1, 1);
                    };

                    seq.AddDispatch(makeKey("Sphere.BicgInitResidual"), k_Trigger, k_Queue, residual);
                    addCopy("Sphere.BicgInitR0", BiRKey, BiR0Key);
                    addZero("Sphere.BicgInitZeroP", BiPKey);
                    addZero("Sphere.BicgInitZeroV", BiVKey);
                    addScalars("Sphere.BicgInitScalars", 0u);
                    addDot("Sphere.BicgInitDotFF", CellForceKey, CellForceKey, k_SlotFF);
                    addDot("Sphere.BicgInitDotRR", BiRKey, BiRKey, k_SlotRR);
                }

                // BicgIter: one preconditioned BiCGStab iteration (van der Vorst 1992)
                {
                    loom::PassGroupScope scope = seq.OpenGroup(BicgIterGroup);
                    setLevel(0);
                    const MgLevelKeys& top = levelKeys(0);
                    addDot("Sphere.BicgDotR0R", BiR0Key, BiRKey, k_SlotRhoNew);
                    addScalars("Sphere.BicgBeta", 1u);
                    addByName("Sphere.BicgUpdateP", "BicgUpdatePCS", sc::BicgUpdatePCS::Bindings, cfg.CellCount);
                    addCopy("Sphere.BicgCopyPToB", BiPKey, top.MgB);
                    addVCycle("VcA");
                    addCopy("Sphere.BicgCopyXToPh", top.MgX, BiPhKey);
                    addApply("Sphere.BicgApplyPh", BiPhKey, BiVKey);
                    addDot("Sphere.BicgDotR0V", BiR0Key, BiVKey, k_SlotR0V);
                    addScalars("Sphere.BicgAlpha", 2u);
                    addByName("Sphere.BicgUpdateS", "BicgUpdateSCS", sc::BicgUpdateSCS::Bindings, cfg.CellCount);
                    addCopy("Sphere.BicgCopySToB", BiSKey, top.MgB);
                    addVCycle("VcB");
                    addCopy("Sphere.BicgCopyXToSh", top.MgX, BiShKey);
                    addApply("Sphere.BicgApplySh", BiShKey, BiTKey);
                    addDot("Sphere.BicgDotTS", BiTKey, BiSKey, k_SlotTS);
                    addDot("Sphere.BicgDotTT", BiTKey, BiTKey, k_SlotTT);
                    addScalars("Sphere.BicgOmega", 3u);
                    addByName("Sphere.BicgUpdateXR", "BicgUpdateXRCS", sc::BicgUpdateXRCS::Bindings, cfg.CellCount);
                    addDot("Sphere.BicgDotRR", BiRKey, BiRKey, k_SlotRR);
                }

                // SolveFinal: the gradient of the solved velocity, which PostSolveStrainCS reads
                {
                    loom::PassGroupScope scope = seq.OpenGroup(SolveFinalGroup);
                    setLevel(0);
                    const auto grad = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "PtCellGradCS");
                        pass.BindByName(sc::PtCellGradCS::Bindings);
                        pass.Bind("VelIn", VelKey);
                        pass.DispatchThreads(cfg.CellCount, 1, 1);
                    };

                    seq.AddDispatch(makeKey("Sphere.SolveFinalGrad"), k_Trigger, k_Queue, grad);
                }

                seq.SetBindPrefix("");
            }

            // -----------------------------------------------------------------
            // Group 3: VelAndEdotGroup
            // -----------------------------------------------------------------
            {
                loom::PassGroupScope scope = seq.OpenGroup(VelAndEdotGroup);

                const auto postStrain = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "PostSolveStrainCS");
                    pass.Bind("Uniforms", ParamsKey);
                    pass.Bind("CellPosIn", CellPosKey);
                    pass.Bind("CellCoeffIn", CellCoeffKey);
                    pass.Bind("CellGradIn", CellGradKey);
                    pass.Bind("DriveAIn", DriveAKey);
                    pass.Bind("DriveBIn", DriveBKey);
                    pass.Bind("VelRW", VelKey);
                    pass.Bind("SmoothOut", SmoothAKey, loom::AccessModifier::WriteOnly);
                    pass.Params(PostSolvePushKey);
                    pass.DispatchThreads(cfg.CellCount, 1, 1);
                };
                seq.AddDispatch(makeKey("Sphere.PostSolveStrain"), k_Trigger, k_Queue, postStrain);

                loom::ResourceKey<loom::Buffer> smoothSrc = SmoothAKey;
                loom::ResourceKey<loom::Buffer> smoothDst = SmoothBKey;

                for (int32_t sw = 0; sw < cfg.SmoothSweeps; ++sw)
                {
                    const auto smoothPass = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "SmoothEdotCS");
                        pass.Bind("Uniforms", ParamsKey);
                        pass.Bind("CellPosIn", CellPosKey);
                        pass.Bind("CellEdgesIn", CellEdgesKey);
                        pass.Bind("EdgeCellsIn", EdgeCellsKey);
                        pass.Bind("EdgeNormalLenIn", EdgeNormalLenKey);
                        pass.Bind("EdgeMidDistIn", EdgeMidDistKey);
                        pass.Bind("CellCoeffIn", CellCoeffKey);
                        pass.Bind("SmoothIn", smoothSrc);
                        pass.Bind("SmoothOut", smoothDst, loom::AccessModifier::WriteOnly);
                        pass.DispatchThreads(cfg.CellCount, 1, 1);
                    };
                    seq.AddDispatch(makeKey(std::format("Sphere.SmoothEdot_{}", sw)), k_Trigger, k_Queue, smoothPass);
                    std::swap(smoothSrc, smoothDst);
                }

                const auto updateEdot = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "UpdateEdotCS");
                    pass.Bind("Uniforms", ParamsKey);
                    pass.Bind("CellCoeffIn", CellCoeffKey);
                    pass.Bind("SmoothIn", smoothSrc);
                    pass.Bind("EdotRW", EdotKey);
                    pass.DispatchThreads(cfg.CellCount, 1, 1);
                };
                seq.AddDispatch(makeKey("Sphere.UpdateEdot"), k_Trigger, k_Queue, updateEdot);
            }

            // -----------------------------------------------------------------
            // Group 4: TransportGroup (SSP-RK2 advection + Channel flow + Plumes)
            // -----------------------------------------------------------------
            {
                loom::PassGroupScope scope = seq.OpenGroup(TransportGroup);

                const auto bindBaseOrBuf = [](loom::DispatchBuilder& pass,
                                              std::string_view slot,
                                              loom::ResourceKey<loom::Buffer> buf)
                {
                    if (buf == ThicknessKey || buf == VolcKey || buf == TraitKey)
                    {
                        pass.BindFrameStart(slot, buf);
                    }
                    else
                    {
                        pass.Bind(slot, buf);
                    }
                };

                const auto addAdvectStage = [&](std::string_view tag,
                                                loom::ResourceKey<loom::Buffer> tIn,
                                                loom::ResourceKey<loom::Buffer> vIn,
                                                loom::ResourceKey<loom::Buffer> trIn,
                                                loom::ResourceKey<loom::Buffer> tOut,
                                                loom::ResourceKey<loom::Buffer> vOut,
                                                loom::ResourceKey<loom::Buffer> trOut,
                                                uint32_t isStage2)
                {
                    const auto gradPass = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "AdvectGradCS");
                        pass.Bind("Uniforms", ParamsKey);
                        pass.Bind("CellPosIn", CellPosKey);
                        pass.Bind("CellEdgesIn", CellEdgesKey);
                        pass.Bind("EdgeCellsIn", EdgeCellsKey);
                        pass.Bind("EdgeNormalLenIn", EdgeNormalLenKey);
                        pass.Bind("EdgeMidDistIn", EdgeMidDistKey);
                        bindBaseOrBuf(pass, "ThicknessIn", tIn);
                        pass.Bind("AdvectGradOut", AdvectGradKey, loom::AccessModifier::WriteOnly);
                        pass.Bind("AdvectRangeOut", AdvectRangeKey, loom::AccessModifier::WriteOnly);
                        pass.DispatchThreads(cfg.CellCount, 1, 1);
                    };

                    const auto fluxPass = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "AdvectEdgeFluxCS");
                        pass.Bind("Uniforms", ParamsKey);
                        pass.Bind("CellPosIn", CellPosKey);
                        pass.Bind("EdgeCellsIn", EdgeCellsKey);
                        pass.Bind("EdgeNormalLenIn", EdgeNormalLenKey);
                        pass.Bind("EdgeMidDistIn", EdgeMidDistKey);
                        pass.Bind("VelIn", VelKey);
                        bindBaseOrBuf(pass, "ThicknessIn", tIn);
                        pass.Bind("AdvectGradIn", AdvectGradKey);
                        pass.Bind("AdvectRangeIn", AdvectRangeKey);
                        pass.Bind("EdgeFluxOut", EdgeFluxKey, loom::AccessModifier::WriteOnly);
                        pass.DispatchThreads(cfg.EdgeCount, 1, 1);
                    };

                    const auto posPass = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "AdvectPositivityCS");
                        pass.Bind("Uniforms", ParamsKey);
                        pass.Bind("CellEdgesIn", CellEdgesKey);
                        bindBaseOrBuf(pass, "ThicknessIn", tIn);
                        pass.Bind("EdgeFluxIn", EdgeFluxKey);
                        pass.Bind("ScaleOut", ScaleKey, loom::AccessModifier::WriteOnly);
                        pass.DispatchThreads(cfg.CellCount, 1, 1);
                    };

                    const auto applyPass = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "AdvectApplyCS");
                        pass.Bind("Uniforms", ParamsKey);
                        pass.Bind("CellPosIn", CellPosKey);
                        pass.Bind("CellEdgesIn", CellEdgesKey);
                        pass.Bind("EdgeCellsIn", EdgeCellsKey);
                        bindBaseOrBuf(pass, "ThicknessIn", tIn);
                        bindBaseOrBuf(pass, "VolcIn", vIn);
                        bindBaseOrBuf(pass, "TraitIn", trIn);
                        pass.BindFrameStart("ThicknessBaseIn", ThicknessKey);
                        pass.BindFrameStart("VolcBaseIn", VolcKey);
                        pass.BindFrameStart("TraitBaseIn", TraitKey);
                        pass.Bind("EdgeFluxIn", EdgeFluxKey);
                        pass.Bind("ScaleIn", ScaleKey);
                        pass.Bind("ThicknessOut", tOut, loom::AccessModifier::WriteOnly);
                        pass.Bind("VolcOut", vOut, loom::AccessModifier::WriteOnly);
                        pass.Bind("TraitOut", trOut, loom::AccessModifier::WriteOnly);
                        pass.StaticParams(AdvectApplyPushParams{ .isStage2 = isStage2 });
                        pass.DispatchThreads(cfg.CellCount, 1, 1);
                    };

                    seq.AddDispatch(makeKey(std::format("Sphere.AdvectGrad_{}", tag)), k_Trigger, k_Queue, gradPass);
                    seq.AddDispatch(makeKey(std::format("Sphere.AdvectFlux_{}", tag)), k_Trigger, k_Queue, fluxPass);
                    seq.AddDispatch(makeKey(std::format("Sphere.AdvectPos_{}", tag)), k_Trigger, k_Queue, posPass);
                    seq.AddDispatch(makeKey(std::format("Sphere.AdvectApply_{}", tag)), k_Trigger, k_Queue, applyPass);
                };

                // SSP-RK2 Stage 1: Base -> Stage1
                addAdvectStage("S1",
                               ThicknessKey, VolcKey, TraitKey,
                               ThicknessStage1Key, VolcStage1Key, TraitStage1Key,
                               0u);

                // SSP-RK2 Stage 2: Stage1 + Base -> Scratch
                addAdvectStage("S2",
                               ThicknessStage1Key, VolcStage1Key, TraitStage1Key,
                               ThicknessScratchKey, VolcScratchKey, TraitScratchKey,
                               1u);

                // Explicit Clark & Royden channel flow substeps ping-ponging Scratch <-> Stage1
                loom::ResourceKey<loom::Buffer> chSrcT = ThicknessScratchKey;
                loom::ResourceKey<loom::Buffer> chSrcV = VolcScratchKey;
                loom::ResourceKey<loom::Buffer> chSrcTr = TraitScratchKey;
                loom::ResourceKey<loom::Buffer> chDstT = ThicknessStage1Key;
                loom::ResourceKey<loom::Buffer> chDstV = VolcStage1Key;
                loom::ResourceKey<loom::Buffer> chDstTr = TraitStage1Key;

                for (int32_t sub = 0; sub < cfg.ChannelSubsteps; ++sub)
                {
                    const auto chFlux = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "ChannelFluxCS");
                        pass.Bind("Uniforms", ParamsKey);
                        pass.Bind("EdgeCellsIn", EdgeCellsKey);
                        pass.Bind("EdgeNormalLenIn", EdgeNormalLenKey);
                        pass.Bind("EdgeMidDistIn", EdgeMidDistKey);
                        pass.Bind("ThicknessIn", chSrcT);
                        pass.Bind("EdgeFluxOut", EdgeFluxKey, loom::AccessModifier::WriteOnly);
                        pass.DispatchThreads(cfg.EdgeCount, 1, 1);
                    };

                    const auto chApply = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "ChannelApplyCS");
                        pass.Bind("Uniforms", ParamsKey);
                        pass.Bind("CellPosIn", CellPosKey);
                        pass.Bind("CellEdgesIn", CellEdgesKey);
                        pass.Bind("EdgeCellsIn", EdgeCellsKey);
                        pass.Bind("ThicknessIn", chSrcT);
                        pass.Bind("VolcIn", chSrcV);
                        pass.Bind("TraitIn", chSrcTr);
                        pass.Bind("EdgeFluxIn", EdgeFluxKey);
                        pass.Bind("ThicknessOut", chDstT, loom::AccessModifier::WriteOnly);
                        pass.Bind("VolcOut", chDstV, loom::AccessModifier::WriteOnly);
                        pass.Bind("TraitOut", chDstTr, loom::AccessModifier::WriteOnly);
                        pass.DispatchThreads(cfg.CellCount, 1, 1);
                    };

                    seq.AddDispatch(makeKey(std::format("Sphere.ChFlux_{}", sub)), k_Trigger, k_Queue, chFlux);
                    seq.AddDispatch(makeKey(std::format("Sphere.ChApply_{}", sub)), k_Trigger, k_Queue, chApply);

                    std::swap(chSrcT, chDstT);
                    std::swap(chSrcV, chDstV);
                    std::swap(chSrcTr, chDstTr);
                }

                // Copy final state back into persistent Thickness/Volc/Trait
                const auto copyBack = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "CopyStateCS");
                    pass.Bind("Uniforms", ParamsKey);
                    pass.Bind("ThicknessIn", chSrcT);
                    pass.Bind("VolcIn", chSrcV);
                    pass.Bind("TraitIn", chSrcTr);
                    pass.Bind("ThicknessRW", ThicknessKey);
                    pass.Bind("VolcRW", VolcKey);
                    pass.Bind("TraitRW", TraitKey);
                    pass.DispatchThreads(cfg.CellCount, 1, 1);
                };
                seq.AddDispatch(makeKey("Sphere.CopyState"), k_Trigger, k_Queue, copyBack);

                // Pulsed mantle plumes
                const auto plumePass = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "PlumeDepositCS");
                    pass.Bind("Uniforms", ParamsKey);
                    pass.Bind("CellPosIn", CellPosKey);
                    pass.Bind("ThicknessRW", ThicknessKey);
                    pass.Bind("VolcRW", VolcKey);
                    pass.Params(PlumePushKey);
                    pass.DispatchThreads(cfg.CellCount, 1, 1);
                };
                seq.AddDispatch(makeKey("Sphere.PlumeDeposit"), k_Trigger, k_Queue, plumePass);
            }

            // -----------------------------------------------------------------
            // Group 5: RenderSheetGroup (GPU 2x2 diagnostic sheet for FrameCapture)
            // -----------------------------------------------------------------
            {
                loom::PassGroupScope scope = seq.OpenGroup(RenderSheetGroup);

                const auto renderSheet = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "RenderSheetCS");
                    pass.Bind("Uniforms", ParamsKey);
                    pass.Bind("ThicknessIn", ThicknessKey);
                    pass.Bind("VolcIn", VolcKey);
                    pass.Bind("TraitIn", TraitKey);
                    pass.Bind("EdotIn", EdotKey);
                    pass.Bind("VelIn", VelKey);
                    pass.Bind("SheetImageOut", SheetImageKey, loom::AccessModifier::WriteOnly);
                    pass.Params(RenderSheetPushKey);
                    pass.DispatchThreads(static_cast<int32_t>(cfg.SheetWidth),
                                         static_cast<int32_t>(cfg.SheetHeight),
                                         1);
                };
                seq.AddDispatch(makeKey("Sphere.RenderSheet"), k_Trigger, k_Queue, renderSheet);
            }
        };

        graph.AddSequence(MainSequence, buildSequence);
    }

    void PrintDiagnostics(const loom::CollectingSink& sink)
    {
        for (const loom::Diagnostic& diagnostic : sink.Diagnostics())
        {
            std::cerr << std::format("{} {}: {} (pass '{}', resource '{}')\n",
                                     loom::ToString(diagnostic.Code), loom::ToString(diagnostic.Severity),
                                     loom::SummaryOf(diagnostic.Code), diagnostic.Pass.Name, diagnostic.Resource.Name);
        }
    }

    bool WaitAndDestroy(ResourceContext& resources, GraphicsResource handle)
    {
        if (!handle)
        {
            return true;
        }

        rhi::OperationFuture reply = resources.DestroyResource(handle);
        return resources.Wait(reply, k_TimeoutNs) == rhi::FutureState::Complete;
    }

    bool CreateAndSupplyBufferBytes(ResourceContext& resources,
                                    loom::Graph& graph,
                                    loom::ResourceKey<loom::Buffer> key,
                                    std::span<const std::byte> initial_bytes,
                                    std::string_view name,
                                    GraphicsResource& out_handle)
    {
        const RhiBufferResourceData init{ initial_bytes, 0u };
        BufferCreateInfo info{};
        info.Domain = ResourceDomain::GPUOnly;
        info.Usage = BufferUsageBits::ComputeShaderUAV | BufferUsageBits::TransferSource;
        info.Size = initial_bytes.size();
        info.Name = name;

        rhi::ResourceFuture<GraphicsResource> reply = resources.CreateBuffer(info, std::span{ &init, 1u });

        if (resources.Wait(reply, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            return false;
        }

        out_handle = reply.Get();
        graph.Supply(key, std::move(reply));
        return true;
    }

    bool CreateAndSupplyUniformBuffer(ResourceContext& resources,
                                      loom::Graph& graph,
                                      loom::ResourceKey<loom::Buffer> key,
                                      const UniformsHost& initial,
                                      GraphicsResource& out_handle)
    {
        const std::span<const std::byte> bytes{ reinterpret_cast<const std::byte*>(&initial), sizeof(UniformsHost) };
        const RhiBufferResourceData init{ bytes, 0u };
        BufferCreateInfo info{};
        info.Domain = ResourceDomain::CPUToGPU;
        info.Usage = BufferUsageBits::ComputeShaderUBO;
        info.Size = sizeof(UniformsHost);
        info.Name = "Sphere.Params";

        rhi::ResourceFuture<GraphicsResource> reply = resources.CreateBuffer(info, std::span{ &init, 1u });

        if (resources.Wait(reply, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            return false;
        }

        out_handle = reply.Get();
        graph.Supply(key, std::move(reply));
        return true;
    }

    bool CreateReadbackBuffer(ResourceContext& resources,
                              uint64_t byte_size,
                              std::string_view name,
                              GraphicsResource& out_handle)
    {
        BufferCreateInfo info{};
        info.Domain = ResourceDomain::GPUToCPU;
        info.Usage = BufferUsageBits::TransferDestination;
        info.Size = byte_size;
        info.Name = name;

        rhi::ResourceFuture<GraphicsResource> reply = resources.CreateBuffer(info, {});

        if (resources.Wait(reply, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            return false;
        }

        out_handle = reply.Get();
        return true;
    }

    bool TickGroup(loom::Graph& graph,
                   ResourceContext& resources,
                   loom::PassGroupKey group,
                   double& out_gpu_ms)
    {
        out_gpu_ms = 0.0;

        const std::optional<std::span<const int32_t>> triggerSet = graph.Compiled().TriggerSetOf(group.ToRef());
        const int32_t expectedRan = triggerSet.has_value() ? static_cast<int32_t>(triggerSet->size()) : 0;

        if (!graph.Trigger(group))
        {
            std::cerr << std::format("PlanetContinuumSphere: Trigger('{}') failed\n", group.Name);
            return false;
        }

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);

        while (std::chrono::steady_clock::now() < deadline)
        {
            const ConsumerTimelineValue pending{ graph.Timeline(), graph.PendingValue() };
            resources.Tick(std::span{ &pending, 1u });

            const loom::TickResult result = graph.Tick(std::chrono::duration<double>{ 1.0 / 60.0 });

            switch (result.Status)
            {
            case loom::TickStatus::Submitted:
            {
                if (result.Ran != expectedRan)
                {
                    std::cerr << std::format("PlanetContinuumSphere: '{}' ran {} of {} pass(es):\n{}",
                                             group.Name, result.Ran, expectedRan, graph.ExplainLastTick());
                    return false;
                }

                const std::optional<rhi::GpuTimingBlock> timings = graph.LatestTimings();

                if (timings.has_value())
                {
                    for (const rhi::GpuTiming& timing : timings->Timings)
                    {
                        out_gpu_ms += static_cast<double>(timing.Nanoseconds) * 1e-6;
                    }
                }

                return true;
            }
            case loom::TickStatus::NoFrameSlot:
                if (!graph.WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs)))
                {
                    std::cerr << "PlanetContinuumSphere: frame slot timeout\n";
                    return false;
                }

                break;
            case loom::TickStatus::NothingToRun:
                std::this_thread::yield();
                break;
            case loom::TickStatus::Invalid:
                [[fallthrough]];
            case loom::TickStatus::TargetNotReady:
                [[fallthrough]];
            case loom::TickStatus::Failed:
                std::cerr << std::format("PlanetContinuumSphere: Tick('{}') failed\n", group.Name);
                return false;
            }
        }

        std::cerr << std::format("PlanetContinuumSphere: Tick('{}') timed out\n", group.Name);
        return false;
    }

    bool ReadbackFloats(ResourceContext& resources,
                        const loom::Graph& graph,
                        GraphicsResource src,
                        GraphicsResource staging,
                        std::span<float> dst)
    {
        const rhi::GpuWait last = graph.LastSubmit();
        const rhi::TransferWait afterGraph{ last.Semaphore, last.Value };
        rhi::OperationFuture copyReply = resources.CopyBufferContents(src, staging, std::span{ &afterGraph, 1u });
        rhi::ResourceFuture<void*> mapReply = resources.MapBuffer(staging, dst.size_bytes(), 0u);

        if (resources.Wait(copyReply, k_TimeoutNs) != rhi::FutureState::Complete ||
            resources.Wait(mapReply, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            std::cerr << "PlanetContinuumSphere: readback copy or map failed\n";
            return false;
        }

        std::memcpy(dst.data(), mapReply.Get(), dst.size_bytes());
        rhi::OperationFuture unmapReply = resources.UnmapBuffer(staging, dst.size_bytes(), 0u);
        return resources.Wait(unmapReply, k_TimeoutNs) == rhi::FutureState::Complete;
    }

    bool CaptureSheetPng(const rhi::Device& device,
                         capture::FrameCapture& frame_capture,
                         GraphicsResource sheet_image,
                         uint32_t width,
                         uint32_t height,
                         const std::string& name)
    {
        if (!sheet_image)
        {
            return false;
        }

        rhi::CommandPool pool
        {
            device.Handle(),
            rhi::CommandPool::Type::Compute,
            device.GetQueueFamilyIndices().Graphics,
        };

        if (!pool.AllocateCommandBuffers(1u).IsSuccess())
        {
            return false;
        }

        rhi::CommandBuffer cmd{ pool.GetCommandBuffer(0u) };

        if (!cmd.Begin().IsSuccess())
        {
            return false;
        }

        const capture::CaptureSource source
        {
            .Image = rhi::ImageHandle{ sheet_image.VkHandle },
            .Width = width,
            .Height = height,
            .Format = ImageFormat{ ImageComponentFormats::RGBA8, ImageDataType::UNorm },
            .Encoding = capture::CaptureEncoding::sRGB,
            .CurrentLayout = rhi::ImageLayout::General,
            .SrcStages = rhi::PipelineStage::ComputeShader,
            .SrcAccess = rhi::Access::ShaderStorageWrite,
            .LinearScale = 1.0f,
            .FinalLayout = rhi::ImageLayout::General,
            .DstStages = rhi::PipelineStage::AllCommands,
            .DstAccess = rhi::Access::MemoryRead | rhi::Access::MemoryWrite,
            .Aspect = rhi::ImageAspect::Color,
            .OffsetX = 0,
            .OffsetY = 0,
            .Downsample = 1u,
        };

        if (!frame_capture.RecordCopy(cmd, 0u, source, name) || !cmd.End().IsSuccess())
        {
            return false;
        }

        const rhi::CommandBufferHandle handle = cmd.Handle();
        rhi::Fence fence{ device.Handle() };
        const rhi::Result submitted = rhi::QueueSubmit(
            device.GetGeneralQueue(),
            rhi::SubmitInfo{ {}, std::span{ &handle, 1u }, {} },
            fence.Handle());

        if (!submitted.IsSuccess() || !fence.Wait())
        {
            return false;
        }

        frame_capture.Collect(0u);
        return true;
    }

    bool WriteBinaryFloats(const std::filesystem::path& path, std::span<const float> values)
    {
        std::ofstream out(path, std::ios::binary);

        if (!out)
        {
            return false;
        }

        out.write(reinterpret_cast<const char*>(values.data()),
                  static_cast<std::streamsize>(values.size() * sizeof(float)));
        return out.good();
    }

    bool DumpSolveState(ResourceContext& resources,
                        const loom::Graph& graph,
                        const SimBuffers& bufs,
                        const SphereMeshData& mesh,
                        const SphereSceneData& scene,
                        const UniformsHost& uniforms,
                        const std::filesystem::path& out_dir,
                        float drive_alpha,
                        int32_t pt_iters,
                        double rel_resid)
    {
        const std::filesystem::path dir = out_dir / "solve_dump";
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);

        if (ec)
        {
            return false;
        }

        const size_t cells = static_cast<size_t>(mesh.CellCount);
        std::vector<float> cellScratch(cells, 0.0f);
        std::vector<float> vecScratch(cells * 4u, 0.0f);
        GraphicsResource vecReadback{};

        if (!CreateReadbackBuffer(resources, sizeof(float) * 4u * cells, "Sphere.DumpVecReadback", vecReadback))
        {
            return false;
        }

        const auto writeCells = [&](GraphicsResource src, const char* name)
        {
            return ReadbackFloats(resources, graph, src, bufs.CellReadback, cellScratch)
                && WriteBinaryFloats(dir / name, cellScratch);
        };

        bool ok = writeCells(bufs.Thickness, "thickness.f32")
            && writeCells(bufs.Edot, "edot.f32")
            && writeCells(bufs.Trait, "trait.f32")
            && ReadbackFloats(resources, graph, bufs.Vel, vecReadback, vecScratch)
            && WriteBinaryFloats(dir / "vel_pt.f32", vecScratch);

        if (!WaitAndDestroy(resources, vecReadback))
        {
            std::cerr << "PlanetContinuumSphere: dump readback buffer was not destroyed\n";
        }

        std::vector<float> drive(cells * 4u, 0.0f);

        for (size_t i = 0; i < drive.size(); ++i)
        {
            drive[i] = scene.DriveA[i] + (scene.DriveB[i] - scene.DriveA[i]) * drive_alpha;
        }

        ok = ok
            && WriteBinaryFloats(dir / "drive.f32", drive)
            && WriteBinaryFloats(dir / "cell_pos.f32", mesh.CellPos)
            && WriteBinaryFloats(dir / "edge_normal_len.f32", mesh.EdgeNormalLen)
            && WriteBinaryFloats(dir / "edge_mid_dist.f32", mesh.EdgeMidDist);

        std::ofstream edgesOut(dir / "cell_edges.u32", std::ios::binary);
        edgesOut.write(reinterpret_cast<const char*>(mesh.CellEdges.data()),
                       static_cast<std::streamsize>(mesh.CellEdges.size() * sizeof(uint32_t)));
        std::ofstream edgeCellsOut(dir / "edge_cells.u32", std::ios::binary);
        edgeCellsOut.write(reinterpret_cast<const char*>(mesh.EdgeCells.data()),
                           static_cast<std::streamsize>(mesh.EdgeCells.size() * sizeof(uint32_t)));

        std::ofstream meta(dir / "meta.json");
        meta << "{\n";
        meta << std::format("  \"order\": {},\n  \"cells\": {},\n  \"edges\": {},\n  \"dx_km\": {},\n",
                            mesh.Order, mesh.CellCount, mesh.EdgeCount, mesh.DxKm);
        meta << std::format("  \"lc_km\": {},\n  \"lmin_km\": {},\n  \"kg_over_a0\": {},\n  \"t0_km\": {},\n",
                            uniforms.LcKm, uniforms.LminKm, uniforms.KgOverA0, uniforms.T0Km);
        meta << std::format("  \"eps_km\": {},\n  \"rupture_km\": {},\n  \"exw_km\": {},\n  \"edot_y\": {},\n  \"a_floor\": {},\n",
                            uniforms.EpsKm, uniforms.RuptureKm, uniforms.ExWKm, uniforms.EdotYPerMy, uniforms.AFloor);
        meta << std::format("  \"trait_log2_span\": {},\n  \"drive_alpha\": {},\n  \"pt_iters\": {},\n  \"pt_rel_resid\": {}\n",
                            uniforms.TraitLog2Span, drive_alpha, pt_iters, rel_resid);
        meta << "}\n";
        return ok && edgesOut.good() && edgeCellsOut.good() && meta.good();
    }
}
