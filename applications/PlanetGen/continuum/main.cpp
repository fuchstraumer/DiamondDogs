#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "Declarations.hpp"
#include "Device.hpp"
#include "DeviceConfig.hpp"
#include "DeviceStage.hpp"
#include "FramePlan.hpp"
#include "GpuTimers.hpp"
#include "GraphBuilder.hpp"
#include "HeadlessBoot.hpp"
#include "LoadedBundle.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "ResourceContext.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiFlags.hpp"
#include "RhiResourceFlags.hpp"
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
#include <iostream>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace
{
    namespace shaders = planet_continuum_shaders;
    using UniformsHost = shaders::ContinuumUniforms<shaders::CookProfile::Spirv, ::lodestone::LayoutRule::Std140>;
    using ReduceFinishParams = shaders::ContinuumFlat::ReduceNormFinishCS::Params<shaders::CookProfile::Spirv>;
    using PlumePushParams = shaders::ContinuumFlat::PlumeDepositCS::Params<shaders::CookProfile::Spirv>;

    constexpr uint64_t k_TimeoutNs = 10'000'000'000ull;
    constexpr int32_t k_FrameSlots = 2;
    constexpr int32_t k_PtBatchSize = 32;
    constexpr int32_t k_ReduceThreads = 256;

    // G0i physical parameters (units: km, My, km/My, 1/My; matches params_g0i.py)
    constexpr double k_DxKm = 50.0;
    constexpr double k_T0Km = 35.0;
    constexpr double k_EpsKm = 0.5;
    constexpr double k_SeaKm = 28.0;
    constexpr double k_ExWKm = 10.0;
    constexpr double k_StallKm = 55.0;
    constexpr double k_Argand = 3.0;
    constexpr double k_LithosphereKm = 100.0;
    constexpr double k_ArgandU0 = 50.0;
    constexpr double k_LminKm = 28.867513459481287;
    constexpr double k_KgOverA0 = 62.5;
    constexpr double k_EdotYPerMy = 0.04;
    constexpr double k_AFloor = 1e-6 / 0.06;
    constexpr double k_LwKm = 200.0;
    constexpr double k_ThincBeta = 1.5;
    constexpr double k_PlumeRampLoKm = 20.0;
    constexpr double k_PlumeRampWidthKm = 8.0;
    constexpr double k_ChannelRhoG = 2800.0 * 9.81;
    constexpr double k_ChannelHMaxKm = 15.0;
    constexpr double k_ChannelMuPaS = 1e19;
    constexpr double k_ChannelOnsetKm = 35.0;
    constexpr double k_ChannelRecvLoKm = 28.0;
    constexpr double k_ChannelRecvHiKm = 30.0;
    constexpr double k_ElevPerT = 0.15;
    constexpr double k_SecondsPerMy = 3.15576e13;

    // Physical Airy GPE constants (Option B: g * rho_c * (1 - rho_c / rho_m) / (2 * a0_eff))
    constexpr double k_GravityMPerS2 = 9.81;
    constexpr double k_RhoCrustKgPerM3 = 2800.0;
    constexpr double k_RhoMantleKgPerM3 = 3300.0;
    constexpr double k_EffectiveBasalDragPaSPerM = 5.0e15;

    // Scene geometry constants (matches scenes_flat.py)
    constexpr double k_ContinentTKm = 36.0;
    constexpr double k_EdgeRampKm = 150.0;
    constexpr double k_DriveSpeed = 50.0;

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
    constexpr loom::ResourceKey<loom::Buffer> ParamsKey{ "Continuum.Params" };
    constexpr loom::ResourceKey<loom::Buffer> ThicknessKey{ "Continuum.Thickness" };
    constexpr loom::ResourceKey<loom::Buffer> VolcKey{ "Continuum.Volc" };
    constexpr loom::ResourceKey<loom::Buffer> TraitKey{ "Continuum.Trait" };
    constexpr loom::ResourceKey<loom::Buffer> EdotKey{ "Continuum.Edot" };
    constexpr loom::ResourceKey<loom::Buffer> DriveXKey{ "Continuum.DriveX" };
    constexpr loom::ResourceKey<loom::Buffer> DriveYKey{ "Continuum.DriveY" };
    constexpr loom::ResourceKey<loom::Buffer> VelUKey{ "Continuum.VelU" };
    constexpr loom::ResourceKey<loom::Buffer> VelVKey{ "Continuum.VelV" };
    constexpr loom::ResourceKey<loom::Buffer> PtDuKey{ "Continuum.PtDu" };
    constexpr loom::ResourceKey<loom::Buffer> PtDvKey{ "Continuum.PtDv" };
    constexpr loom::ResourceKey<loom::Buffer> NormResultKey{ "Continuum.NormResult" };
    constexpr loom::ResourceKey<loom::Buffer> CellVelKey{ "Continuum.CellVel" };

    constexpr loom::ResourceKey<loom::Buffer> CellCoeffKey{ "Continuum.CellCoeff" };
    constexpr loom::ResourceKey<loom::Buffer> CellForceKey{ "Continuum.CellForce" };
    constexpr loom::ResourceKey<loom::Buffer> CornerCcKey{ "Continuum.CornerCc" };
    constexpr loom::ResourceKey<loom::Buffer> FaceDataUKey{ "Continuum.FaceDataU" };
    constexpr loom::ResourceKey<loom::Buffer> FaceDataVKey{ "Continuum.FaceDataV" };
    constexpr loom::ResourceKey<loom::Buffer> CourantXKey{ "Continuum.CourantX" };
    constexpr loom::ResourceKey<loom::Buffer> CourantYKey{ "Continuum.CourantY" };

    constexpr loom::ResourceKey<loom::Buffer> TauNormalKey{ "Continuum.TauNormal" };
    constexpr loom::ResourceKey<loom::Buffer> TauShearKey{ "Continuum.TauShear" };
    constexpr loom::ResourceKey<loom::Buffer> PartialNormKey{ "Continuum.PartialNorm" };
    constexpr loom::ResourceKey<loom::Buffer> SmoothAKey{ "Continuum.SmoothA" };
    constexpr loom::ResourceKey<loom::Buffer> SmoothBKey{ "Continuum.SmoothB" };
    constexpr loom::ResourceKey<loom::Buffer> FluxKey{ "Continuum.Flux" };
    constexpr loom::ResourceKey<loom::Buffer> ScaleKey{ "Continuum.Scale" };
    constexpr loom::ResourceKey<loom::Buffer> ThicknessScratchKey{ "Continuum.ThicknessScratch" };
    constexpr loom::ResourceKey<loom::Buffer> VolcScratchKey{ "Continuum.VolcScratch" };
    constexpr loom::ResourceKey<loom::Buffer> TraitScratchKey{ "Continuum.TraitScratch" };

    constexpr loom::SequenceKey MainSequence{ "Continuum.Main" };
    constexpr loom::PassGroupKey PrepGroup{ "Continuum.Group.Prep" };
    constexpr loom::PassGroupKey PtBatchGroup{ "Continuum.Group.PtBatch" };
    constexpr loom::PassGroupKey VelAndEdotGroup{ "Continuum.Group.VelAndEdot" };
    constexpr loom::PassGroupKey TransportGroup{ "Continuum.Group.Transport" };
    constexpr loom::PassGroupKey TransportYXGroup{ "Continuum.Group.TransportYX" };
    constexpr loom::ParamsKey<PlumePushParams> PlumePushKey{ "Continuum.PlumePush" };

    enum class SceneKind : uint8_t
    {
        Invalid = 0,
        TwoCircles = 1,
        PeninsulaPlume = 2,
        Cup = 3,
        Spin = 4,
        G1Combined = 5,
    };

    struct PlumeSpec
    {
        double XKm;
        double YKm;
        double SigmaKm;
        double PeakRateKmPerMy;
        double PeriodMy;
        double OnMy;
    };

    constexpr uint32_t k_FlagStaggeredAdvect = 1u;
    constexpr uint32_t k_FlagPhysicalGpe = 2u;
    constexpr uint32_t k_FlagNoStall = 4u;

    struct RunOptions
    {
        SceneKind Scene;
        std::filesystem::path OutDir;
        float PtTol;
        float PtDamp;
        float PtCfl;
        int32_t PtMaxIters;
        rhi::ValidationLayers Validation;
        std::optional<double> DxKmOverride;
        std::optional<double> DtMyOverride;
        bool StrangSplit;
        bool StaggeredAdvect;
        bool PhysicalGpe;
        bool NoStall;
        bool TraitsEnabled;
    };

    struct SceneData
    {
        std::string Name;
        int32_t Width;
        int32_t Height;
        double DxKm;
        double DtMy;
        int32_t Steps;
        std::vector<int32_t> CaptureSteps;
        std::vector<float> T0;
        std::vector<float> Trait0;
        std::vector<float> DriveX;
        std::vector<float> DriveY;
        std::vector<PlumeSpec> Plumes;
    };

    struct GraphConfig
    {
        int32_t Width;
        int32_t Height;
        int32_t SmoothSweeps;
        int32_t ChannelSubsteps;
        int32_t PartialCount;
    };

    struct SimBuffers
    {
        GraphicsResource Params;
        GraphicsResource Thickness;
        GraphicsResource Volc;
        GraphicsResource Trait;
        GraphicsResource Edot;
        GraphicsResource DriveX;
        GraphicsResource DriveY;
        GraphicsResource VelU;
        GraphicsResource VelV;
        GraphicsResource PtDu;
        GraphicsResource PtDv;
        GraphicsResource NormResult;
        GraphicsResource CellVel;
        GraphicsResource NormReadback;
    };

    struct StepTimings
    {
        double PrepMs;
        double PtMs;
        double VelMs;
        double TransportMs;
    };

    // Declarations of anonymous helpers (defined at the bottom of the file)
    bool ParseOptions(std::span<char* const> arguments, RunOptions& out_options);
    double DiscThickness(double x, double y, double cx, double cy, double radius_km) noexcept;
    double EllipseThickness(double x, double y, double cx, double cy, double rx_km, double ry_km) noexcept;
    double PeninsulaBodyB(double x, double y) noexcept;
    double PlumeOnTime(double t0, double t1, double period_my, double on_my) noexcept;
    SceneData BuildScene(SceneKind kind,
                         std::optional<double> dx_override,
                         std::optional<double> dt_override,
                         bool traits_enabled);
    UniformsHost MakeUniforms(const SceneData& scene,
                              const RunOptions& options,
                              int32_t smooth_sweeps,
                              int32_t channel_substeps,
                              double t_my);
    void BuildGraph(loom::GraphBuilder& graph, const GraphConfig& cfg);
    void PrintDiagnostics(const loom::CollectingSink& sink);
    bool WaitAndDestroy(ResourceContext& resources, GraphicsResource handle);
    bool CreateAndSupplyDeviceBuffer(ResourceContext& resources,
                                     loom::Graph& graph,
                                     loom::ResourceKey<loom::Buffer> key,
                                     std::span<const float> initial_data,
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
    bool WriteBinaryFloats(const std::filesystem::path& path, std::span<const float> values);
}

int main(int argc, char** argv)
{
    const std::span<char* const> arguments{ argv, static_cast<size_t>(argc) };
    RunOptions options
    {
        .Scene = SceneKind::TwoCircles,
        .OutDir = {},
        .PtTol = 1e-3f,
        .PtDamp = 0.96f,
        .PtCfl = 0.85f,
        .PtMaxIters = 2048,
        .Validation = rhi::ValidationLayers::Full,
        .DxKmOverride = std::nullopt,
        .DtMyOverride = std::nullopt,
        .StrangSplit = false,
        .StaggeredAdvect = true,
        .PhysicalGpe = true,
        .NoStall = true,
        .TraitsEnabled = false,
    };

    if (!ParseOptions(arguments, options))
    {
        return 1;
    }

    const SceneData scene = BuildScene(options.Scene, options.DxKmOverride, options.DtMyOverride, options.TraitsEnabled);
    const int32_t cellCount = scene.Width * scene.Height;
    const int32_t uCount = scene.Height * (scene.Width + 1);
    const int32_t vCount = (scene.Height + 1) * scene.Width;
    const int32_t totalFaceSlots = (scene.Width + 1) * (scene.Height + 1);
    const int32_t partialCount = (totalFaceSlots + k_ReduceThreads - 1) / k_ReduceThreads;

    const int32_t smoothSweeps = std::max(
        1,
        static_cast<int32_t>(std::ceil((k_LwKm * k_LwKm) / (2.0 * 0.2 * scene.DxKm * scene.DxKm))));
    const double hMeters = k_ChannelHMaxKm * 1000.0;
    const double kappaPerS = k_ChannelRhoG * (hMeters * hMeters * hMeters) / (12.0 * k_ChannelMuPaS);
    const double kFull = kappaPerS * 1e-6 * k_SecondsPerMy * k_ElevPerT;
    const int32_t channelSubsteps = std::max(
        1,
        static_cast<int32_t>(std::ceil(scene.DtMy * kFull / (0.2 * scene.DxKm * scene.DxKm))));

    const GraphConfig graphCfg
    {
        .Width = scene.Width,
        .Height = scene.Height,
        .SmoothSweeps = smoothSweeps,
        .ChannelSubsteps = channelSubsteps,
        .PartialCount = partialCount,
    };

    HeadlessBoot boot{};
    bootstrap::DeviceConfig deviceConfig{};
    deviceConfig.Validation = options.Validation;

    if (!StartHeadlessBoot(boot, arguments, k_Bundles, bootstrap::ShaderObjectNeeds(), deviceConfig))
    {
        return 1;
    }

    loom::GraphBuilder builder{ "ContinuumFlat", "planet_continuum_shaders" };
    BuildGraph(builder, graphCfg);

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
        std::cerr << "ContinuumFlat: loom::Compile failed\n";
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
        std::cerr << "ContinuumFlat: loom::Graph::Realize failed\n";
        PrintDiagnostics(sink);
        return 1;
    }

    std::unique_ptr<loom::Graph> graph = std::move(*realized);

    const std::vector<float> zeroCells(static_cast<size_t>(cellCount), 0.0f);
    const std::vector<float> zeroCellVec2(static_cast<size_t>(cellCount) * 2u, 0.0f);
    const std::vector<float> zeroU(static_cast<size_t>(uCount), 0.0f);
    const std::vector<float> zeroV(static_cast<size_t>(vCount), 0.0f);
    const std::vector<float> zeroNorm(1u, 0.0f);

    SimBuffers bufs{};
    const UniformsHost initialUniforms = MakeUniforms(scene, options, smoothSweeps, channelSubsteps, 0.0);

    const bool created =
        CreateAndSupplyUniformBuffer(resources, *graph, ParamsKey, initialUniforms, bufs.Params) &&
        CreateAndSupplyDeviceBuffer(resources, *graph, ThicknessKey, scene.T0, "Continuum.Thickness", bufs.Thickness) &&
        CreateAndSupplyDeviceBuffer(resources, *graph, VolcKey, zeroCells, "Continuum.Volc", bufs.Volc) &&
        CreateAndSupplyDeviceBuffer(resources, *graph, TraitKey, scene.Trait0, "Continuum.Trait", bufs.Trait) &&
        CreateAndSupplyDeviceBuffer(resources, *graph, EdotKey, zeroCells, "Continuum.Edot", bufs.Edot) &&
        CreateAndSupplyDeviceBuffer(resources, *graph, DriveXKey, scene.DriveX, "Continuum.DriveX", bufs.DriveX) &&
        CreateAndSupplyDeviceBuffer(resources, *graph, DriveYKey, scene.DriveY, "Continuum.DriveY", bufs.DriveY) &&
        CreateAndSupplyDeviceBuffer(resources, *graph, VelUKey, zeroU, "Continuum.VelU", bufs.VelU) &&
        CreateAndSupplyDeviceBuffer(resources, *graph, VelVKey, zeroV, "Continuum.VelV", bufs.VelV) &&
        CreateAndSupplyDeviceBuffer(resources, *graph, PtDuKey, zeroU, "Continuum.PtDu", bufs.PtDu) &&
        CreateAndSupplyDeviceBuffer(resources, *graph, PtDvKey, zeroV, "Continuum.PtDv", bufs.PtDv) &&
        CreateAndSupplyDeviceBuffer(resources, *graph, NormResultKey, zeroNorm, "Continuum.NormResult", bufs.NormResult) &&
        CreateAndSupplyDeviceBuffer(resources, *graph, CellVelKey, zeroCellVec2, "Continuum.CellVel", bufs.CellVel) &&
        CreateReadbackBuffer(resources, sizeof(float), "Continuum.NormReadback", bufs.NormReadback);

    if (!created)
    {
        std::cerr << "ContinuumFlat: buffer creation failed\n";
        return 1;
    }

    GraphicsResource cellReadback{};
    GraphicsResource cellVelReadback{};

    if (!CreateReadbackBuffer(resources, sizeof(float) * static_cast<uint64_t>(cellCount), "Continuum.CellReadback", cellReadback) ||
        !CreateReadbackBuffer(resources, sizeof(float) * 2u * static_cast<uint64_t>(cellCount), "Continuum.CellVelReadback", cellVelReadback))
    {
        std::cerr << "ContinuumFlat: readback buffer creation failed\n";
        return 1;
    }

    const auto readyDeadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);

    while (!graph->Ready() && std::chrono::steady_clock::now() < readyDeadline)
    {
        std::this_thread::yield();
    }

    if (!graph->Ready())
    {
        std::cerr << "ContinuumFlat: graph did not become ready\n";
        return 1;
    }

    double v0 = 0.0;

    for (const float thickness : scene.T0)
    {
        v0 += static_cast<double>(thickness);
    }

    v0 *= scene.DxKm * scene.DxKm;

    std::vector<float> capturedT;
    std::vector<float> capturedVolc;
    std::vector<float> capturedTrait;
    std::vector<float> capturedVx;
    std::vector<float> capturedVy;
    std::vector<float> capturedEdot;
    std::vector<double> capturedTimes;
    std::vector<int32_t> ptItersPerStep;

    capturedT.reserve(scene.CaptureSteps.size() * static_cast<size_t>(cellCount));
    capturedVolc.reserve(scene.CaptureSteps.size() * static_cast<size_t>(cellCount));
    capturedTrait.reserve(scene.CaptureSteps.size() * static_cast<size_t>(cellCount));
    capturedVx.reserve(scene.CaptureSteps.size() * static_cast<size_t>(cellCount));
    capturedVy.reserve(scene.CaptureSteps.size() * static_cast<size_t>(cellCount));
    capturedEdot.reserve(scene.CaptureSteps.size() * static_cast<size_t>(cellCount));
    ptItersPerStep.reserve(static_cast<size_t>(scene.Steps) + 1u);

    std::vector<float> scratchCell(static_cast<size_t>(cellCount), 0.0f);
    std::vector<float> scratchVel(static_cast<size_t>(cellCount) * 2u, 0.0f);

    StepTimings totalTimings{ 0.0, 0.0, 0.0, 0.0 };
    double maxRelResid = 0.0;
    size_t nextCaptureIdx = 0u;

    const auto wallStart = std::chrono::steady_clock::now();

    for (int32_t step = 0; step <= scene.Steps; ++step)
    {
        const double tMy = static_cast<double>(step) * scene.DtMy;

        double prepMs = 0.0;

        if (!TickGroup(*graph, resources, PrepGroup, prepMs))
        {
            return 1;
        }

        totalTimings.PrepMs += prepMs;

        float bNormSq = 0.0f;

        if (!ReadbackFloats(resources, *graph, bufs.NormResult, bufs.NormReadback, std::span{ &bNormSq, 1u }))
        {
            return 1;
        }

        const double bNorm = std::sqrt(std::max(static_cast<double>(bNormSq), 1e-30));
        int32_t iters = 0;
        double relResid = 1.0;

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

        ptItersPerStep.push_back(iters);
        maxRelResid = std::max(maxRelResid, relResid);

        double velMs = 0.0;

        if (!TickGroup(*graph, resources, VelAndEdotGroup, velMs))
        {
            return 1;
        }

        totalTimings.VelMs += velMs;

        if (nextCaptureIdx < scene.CaptureSteps.size() && scene.CaptureSteps[nextCaptureIdx] == step)
        {
            if (!ReadbackFloats(resources, *graph, bufs.Thickness, cellReadback, scratchCell))
            {
                return 1;
            }

            capturedT.insert(capturedT.end(), scratchCell.begin(), scratchCell.end());

            if (!ReadbackFloats(resources, *graph, bufs.Volc, cellReadback, scratchCell))
            {
                return 1;
            }

            capturedVolc.insert(capturedVolc.end(), scratchCell.begin(), scratchCell.end());

            if (!ReadbackFloats(resources, *graph, bufs.Trait, cellReadback, scratchCell))
            {
                return 1;
            }

            capturedTrait.insert(capturedTrait.end(), scratchCell.begin(), scratchCell.end());

            if (!ReadbackFloats(resources, *graph, bufs.Edot, cellReadback, scratchCell))
            {
                return 1;
            }

            capturedEdot.insert(capturedEdot.end(), scratchCell.begin(), scratchCell.end());

            if (!ReadbackFloats(resources, *graph, bufs.CellVel, cellVelReadback, scratchVel))
            {
                return 1;
            }

            for (int32_t idx = 0; idx < cellCount; ++idx)
            {
                capturedVx.push_back(scratchVel[static_cast<size_t>(idx) * 2u]);
                capturedVy.push_back(scratchVel[static_cast<size_t>(idx) * 2u + 1u]);
            }

            capturedTimes.push_back(tMy);
            ++nextCaptureIdx;
        }

        if (step == scene.Steps)
        {
            break;
        }

        PlumePushParams plumePush{};

        for (size_t p = 0u; p < scene.Plumes.size() && p < 4u; ++p)
        {
            const PlumeSpec& pl = scene.Plumes[p];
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

        const loom::PassGroupKey transportKey = (options.StrangSplit && ((step & 1) != 0))
            ? TransportYXGroup
            : TransportGroup;
        double transportMs = 0.0;

        if (!TickGroup(*graph, resources, transportKey, transportMs))
        {
            return 1;
        }

        totalTimings.TransportMs += transportMs;
    }

    const auto wallEnd = std::chrono::steady_clock::now();
    const double wallSeconds = std::chrono::duration<double>(wallEnd - wallStart).count();

    // Final volume ledger check from last captured T and volc
    double finalVol = 0.0;
    double finalPlumeVol = 0.0;
    float finalTMax = 0.0f;
    const size_t lastFrameOffset = (capturedTimes.size() - 1u) * static_cast<size_t>(cellCount);

    for (int32_t idx = 0; idx < cellCount; ++idx)
    {
        const float tVal = capturedT[lastFrameOffset + static_cast<size_t>(idx)];
        const float vVal = capturedVolc[lastFrameOffset + static_cast<size_t>(idx)];
        finalVol += static_cast<double>(tVal);
        finalPlumeVol += static_cast<double>(vVal);
        finalTMax = std::max(finalTMax, tVal);
    }

    finalVol *= scene.DxKm * scene.DxKm;
    finalPlumeVol *= scene.DxKm * scene.DxKm;
    const double ledgerRelErr = std::abs(finalVol - v0 - finalPlumeVol) / std::max(v0, 1e-12);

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
        std::error_code ec{};
        std::filesystem::create_directories(options.OutDir, ec);

        if (ec)
        {
            std::cerr << std::format("ContinuumFlat: failed to create {}\n", options.OutDir.string());
            return 1;
        }

        const bool wrote =
            WriteBinaryFloats(options.OutDir / "T_frames.f32", capturedT) &&
            WriteBinaryFloats(options.OutDir / "volc_frames.f32", capturedVolc) &&
            WriteBinaryFloats(options.OutDir / "trait_frames.f32", capturedTrait) &&
            WriteBinaryFloats(options.OutDir / "vx_frames.f32", capturedVx) &&
            WriteBinaryFloats(options.OutDir / "vy_frames.f32", capturedVy) &&
            WriteBinaryFloats(options.OutDir / "edot_frames.f32", capturedEdot);

        if (!wrote)
        {
            std::cerr << "ContinuumFlat: failed to write binary frames\n";
            return 1;
        }

        std::string json{};
        json.reserve(4096u);
        json += "{\n";
        json += std::format("  \"name\": \"{}\",\n", scene.Name);
        json += std::format("  \"W\": {},\n", scene.Width);
        json += std::format("  \"H\": {},\n", scene.Height);
        json += std::format("  \"dx_km\": {:.6f},\n", scene.DxKm);
        json += std::format("  \"dt_my\": {:.6f},\n", scene.DtMy);
        json += std::format("  \"n_steps\": {},\n", scene.Steps);
        json += std::format("  \"n_frames\": {},\n", capturedTimes.size());
        json += std::format("  \"pt_tol\": {:.6e},\n", options.PtTol);
        json += std::format("  \"pt_damp\": {:.4f},\n", options.PtDamp);
        json += std::format("  \"pt_cfl\": {:.4f},\n", options.PtCfl);
        json += std::format("  \"pt_iters_mean\": {:.2f},\n", meanPtIters);
        json += std::format("  \"pt_iters_max\": {},\n", maxPtIters);
        json += std::format("  \"max_rel_resid\": {:.6e},\n", maxRelResid);
        json += std::format("  \"gpu_ms_per_step\": {:.4f},\n", gpuMsPerStep);
        json += std::format("  \"gpu_ms_prep\": {:.4f},\n", totalTimings.PrepMs / stepCountD);
        json += std::format("  \"gpu_ms_pt\": {:.4f},\n", totalTimings.PtMs / stepCountD);
        json += std::format("  \"gpu_ms_vel\": {:.4f},\n", totalTimings.VelMs / stepCountD);
        json += std::format("  \"gpu_ms_transport\": {:.4f},\n", totalTimings.TransportMs / stepCountD);
        json += std::format("  \"wall_seconds\": {:.3f},\n", wallSeconds);
        json += std::format("  \"final_tmax\": {:.4f},\n", finalTMax);
        json += std::format("  \"ledger_rel_err\": {:.6e},\n", ledgerRelErr);
        json += "  \"t_frames\": [";

        for (size_t k = 0u; k < capturedTimes.size(); ++k)
        {
            if (k > 0u)
            {
                json += ", ";
            }

            json += std::format("{:.6f}", capturedTimes[k]);
        }

        json += "],\n  \"pt_iters_per_step\": [";

        for (size_t k = 0u; k < ptItersPerStep.size(); ++k)
        {
            if (k > 0u)
            {
                json += ", ";
            }

            json += std::format("{}", ptItersPerStep[k]);
        }

        json += "]\n}\n";

        std::ofstream summaryFile(options.OutDir / "summary.json", std::ios::binary);
        summaryFile.write(json.data(), static_cast<std::streamsize>(json.size()));
    }

    std::cout << std::format(
        "[{}] steps={} frames={} Tmax={:.2f} ledger={:.2e} pt_iters_mean={:.1f} pt_iters_max={} "
        "gpu_ms/step={:.3f} (prep={:.3f} pt={:.3f} vel={:.3f} tr={:.3f}) wall={:.2f}s\n",
        scene.Name, scene.Steps, capturedTimes.size(), finalTMax, ledgerRelErr,
        meanPtIters, maxPtIters, gpuMsPerStep,
        totalTimings.PrepMs / stepCountD, totalTimings.PtMs / stepCountD,
        totalTimings.VelMs / stepCountD, totalTimings.TransportMs / stepCountD, wallSeconds);

    // Wait for idle and clean up imported resources before HeadlessBoot tears down
    const rhi::GpuWait finalWait = graph->LastSubmit();

    if (finalWait.Semaphore.Get() != 0u)
    {
        const ConsumerTimelineValue pending{ graph->Timeline(), graph->PendingValue() };
        resources.Tick(std::span{ &pending, 1u });
        [[maybe_unused]] const bool waited = graph->WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs));
    }

    graph.reset();

    WaitAndDestroy(resources, cellVelReadback);
    WaitAndDestroy(resources, cellReadback);
    WaitAndDestroy(resources, bufs.NormReadback);
    WaitAndDestroy(resources, bufs.CellVel);
    WaitAndDestroy(resources, bufs.NormResult);
    WaitAndDestroy(resources, bufs.PtDv);
    WaitAndDestroy(resources, bufs.PtDu);
    WaitAndDestroy(resources, bufs.VelV);
    WaitAndDestroy(resources, bufs.VelU);
    WaitAndDestroy(resources, bufs.DriveY);
    WaitAndDestroy(resources, bufs.DriveX);
    WaitAndDestroy(resources, bufs.Edot);
    WaitAndDestroy(resources, bufs.Trait);
    WaitAndDestroy(resources, bufs.Volc);
    WaitAndDestroy(resources, bufs.Thickness);
    WaitAndDestroy(resources, bufs.Params);

    return 0;
}

namespace
{
    bool ParseOptions(std::span<char* const> arguments, RunOptions& out_options)
    {
        for (size_t idx = 1u; idx < arguments.size(); ++idx)
        {
            const std::string_view arg{ arguments[idx] };

            if (arg.starts_with("--scene="))
            {
                const std::string_view val = arg.substr(8u);

                if (val == "two_circles")
                {
                    out_options.Scene = SceneKind::TwoCircles;
                }
                else if (val == "peninsula_plume")
                {
                    out_options.Scene = SceneKind::PeninsulaPlume;
                }
                else if (val == "cup")
                {
                    out_options.Scene = SceneKind::Cup;
                }
                else if (val == "spin")
                {
                    out_options.Scene = SceneKind::Spin;
                }
                else if (val == "g1_combined")
                {
                    out_options.Scene = SceneKind::G1Combined;
                }
                else
                {
                    std::cerr << std::format("Unknown scene '{}'\n", val);
                    return false;
                }
            }
            else if (arg.starts_with("--out-dir="))
            {
                out_options.OutDir = std::filesystem::path{ arg.substr(10u) };
            }
            else if (arg.starts_with("--pt-tol="))
            {
                const std::string_view val = arg.substr(9u);
                const auto res = std::from_chars(val.data(), val.data() + val.size(), out_options.PtTol);

                if (res.ec != std::errc{})
                {
                    std::cerr << std::format("Invalid --pt-tol '{}'\n", val);
                    return false;
                }
            }
            else if (arg.starts_with("--pt-damp="))
            {
                const std::string_view val = arg.substr(10u);
                const auto res = std::from_chars(val.data(), val.data() + val.size(), out_options.PtDamp);

                if (res.ec != std::errc{})
                {
                    std::cerr << std::format("Invalid --pt-damp '{}'\n", val);
                    return false;
                }
            }
            else if (arg.starts_with("--pt-cfl="))
            {
                const std::string_view val = arg.substr(9u);
                const auto res = std::from_chars(val.data(), val.data() + val.size(), out_options.PtCfl);

                if (res.ec != std::errc{})
                {
                    std::cerr << std::format("Invalid --pt-cfl '{}'\n", val);
                    return false;
                }
            }
            else if (arg.starts_with("--pt-max-iters="))
            {
                const std::string_view val = arg.substr(15u);
                const auto res = std::from_chars(val.data(), val.data() + val.size(), out_options.PtMaxIters);

                if (res.ec != std::errc{})
                {
                    std::cerr << std::format("Invalid --pt-max-iters '{}'\n", val);
                    return false;
                }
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
                    std::cerr << std::format("Invalid --validation '{}'\n", val);
                    return false;
                }
            }
            else if (arg.starts_with("--dx="))
            {
                const std::string_view val = arg.substr(5u);
                double parsed = 0.0;
                const auto res = std::from_chars(val.data(), val.data() + val.size(), parsed);

                if (res.ec != std::errc{} || parsed <= 0.0)
                {
                    std::cerr << std::format("Invalid --dx '{}'\n", val);
                    return false;
                }

                out_options.DxKmOverride = parsed;
            }
            else if (arg.starts_with("--dt="))
            {
                const std::string_view val = arg.substr(5u);
                double parsed = 0.0;
                const auto res = std::from_chars(val.data(), val.data() + val.size(), parsed);

                if (res.ec != std::errc{} || parsed <= 0.0)
                {
                    std::cerr << std::format("Invalid --dt '{}'\n", val);
                    return false;
                }

                out_options.DtMyOverride = parsed;
            }
            else if (arg == "--strang")
            {
                out_options.StrangSplit = true;
            }
            else if (arg == "--legacy-g0i")
            {
                out_options.StaggeredAdvect = false;
                out_options.PhysicalGpe = false;
                out_options.NoStall = false;
            }
            else if (arg == "--staggered-advect")
            {
                out_options.StaggeredAdvect = true;
            }
            else if (arg == "--phys-gpe")
            {
                out_options.PhysicalGpe = true;
            }
            else if (arg == "--no-stall")
            {
                out_options.NoStall = true;
            }
            else if (arg == "--traits")
            {
                out_options.TraitsEnabled = true;
            }
        }

        return true;
    }

    double DiscThickness(double x, double y, double cx, double cy, double radius_km) noexcept
    {
        const double signedDist = radius_km - std::hypot(x - cx, y - cy);
        return k_ContinentTKm * std::clamp(signedDist / k_EdgeRampKm, 0.0, 1.0);
    }

    double EllipseThickness(double x, double y, double cx, double cy, double rx_km, double ry_km) noexcept
    {
        const double nx = (x - cx) / rx_km;
        const double ny = (y - cy) / ry_km;
        const double normalized = std::sqrt(nx * nx + ny * ny);
        const double signedDist = (1.0 - normalized) * std::min(rx_km, ry_km);
        return k_ContinentTKm * std::clamp(signedDist / k_EdgeRampKm, 0.0, 1.0);
    }

    double PeninsulaBodyB(double x, double y) noexcept
    {
        const double body = EllipseThickness(x, y, 8500.0, 2750.0, 2000.0, 1700.0);
        double pen = 0.0;

        if (y >= 3250.0)
        {
            const double centreX = 7500.0 - 0.15 * (y - 3500.0);
            const double halfWidth = 900.0 - 750.0 * std::clamp((y - 3500.0) / 2500.0, 0.0, 1.0);
            const double across = std::clamp((halfWidth - std::abs(x - centreX)) / k_EdgeRampKm, 0.0, 1.0);
            const double tip = std::clamp((6100.0 - y) / k_EdgeRampKm, 0.0, 1.0);
            pen = k_ContinentTKm * across * tip;
        }

        return std::max(body, pen);
    }

    double PlumeOnTime(double t0, double t1, double period_my, double on_my) noexcept
    {
        const int32_t k0 = static_cast<int32_t>(std::floor(t0 / period_my));
        const int32_t k1 = static_cast<int32_t>(std::floor(t1 / period_my));
        double total = 0.0;

        for (int32_t k = k0; k <= k1; ++k)
        {
            const double lo = std::max(t0, static_cast<double>(k) * period_my);
            const double hi = std::min(t1, static_cast<double>(k) * period_my + on_my);

            if (hi > lo)
            {
                total += hi - lo;
            }
        }

        return total;
    }

    SceneData BuildScene(SceneKind kind,
                         std::optional<double> dx_override,
                         std::optional<double> dt_override,
                         bool traits_enabled)
    {
        SceneData s{};
        s.DxKm = dx_override.value_or(k_DxKm);

        double extentX = 12800.0;
        double extentY = 9600.0;
        double spanMy = 150.0;
        double frameMy = 5.0;

        switch (kind)
        {
        case SceneKind::TwoCircles:
            s.Name = "two_circles_sinkcontact";
            s.DtMy = 0.45;
            break;
        case SceneKind::PeninsulaPlume:
            s.Name = "peninsula_plume_sinkcontact";
            s.DtMy = 0.45;
            s.Plumes.push_back(PlumeSpec
            {
                .XKm = 4750.0,
                .YKm = 6250.0,
                .SigmaKm = 150.0,
                .PeakRateKmPerMy = 3.0,
                .PeriodMy = 6.0,
                .OnMy = 3.0,
            });
            break;
        case SceneKind::Cup:
            s.Name = "cup";
            extentX = 19200.0;
            extentY = 14400.0;
            spanMy = 300.0;
            frameMy = 10.0;
            s.DtMy = 0.45;
            break;
        case SceneKind::Spin:
            s.Name = "spin";
            spanMy = 300.0;
            frameMy = 10.0;
            s.DtMy = 0.30;
            break;
        case SceneKind::G1Combined:
            s.Name = "g1_combined";
            extentX = 19200.0;
            extentY = 14400.0;
            spanMy = 200.0;
            frameMy = 5.0;
            s.DtMy = 0.45;
            s.Plumes.push_back(PlumeSpec
            {
                .XKm = 2800.0,
                .YKm = 6000.0,
                .SigmaKm = 160.0,
                .PeakRateKmPerMy = 3.0,
                .PeriodMy = 8.0,
                .OnMy = 4.0,
            });
            break;
        case SceneKind::Invalid:
            break;
        }

        if (dt_override.has_value())
        {
            s.DtMy = *dt_override;
        }

        s.Width = static_cast<int32_t>(std::llround(extentX / s.DxKm));
        s.Height = static_cast<int32_t>(std::llround(extentY / s.DxKm));

        const int32_t nk = static_cast<int32_t>(std::llround(spanMy / frameMy));
        s.CaptureSteps.reserve(static_cast<size_t>(nk) + 1u);

        const double baseDt = (kind == SceneKind::Spin) ? 0.30 : 0.45;
        const double ratio = baseDt / s.DtMy;
        const int32_t mult = static_cast<int32_t>(std::llround(ratio));
        const bool exactSubstep = (std::abs(ratio - static_cast<double>(mult)) < 1e-6 && mult >= 1);

        for (int32_t k = 0; k <= nk; ++k)
        {
            if (kind == SceneKind::TwoCircles || kind == SceneKind::PeninsulaPlume)
            {
                if (exactSubstep)
                {
                    const int32_t nCoarse = static_cast<int32_t>(std::floor(frameMy * static_cast<double>(k) / baseDt + 1e-9));
                    s.CaptureSteps.push_back(nCoarse * mult);
                }
                else
                {
                    s.CaptureSteps.push_back(static_cast<int32_t>(std::floor(frameMy * static_cast<double>(k) / s.DtMy + 1e-9)));
                }
            }
            else
            {
                if (exactSubstep)
                {
                    const int32_t nCoarse = static_cast<int32_t>(std::llround(frameMy * static_cast<double>(k) / baseDt));
                    s.CaptureSteps.push_back(nCoarse * mult);
                }
                else
                {
                    s.CaptureSteps.push_back(static_cast<int32_t>(std::llround(frameMy * static_cast<double>(k) / s.DtMy)));
                }
            }
        }

        s.Steps = s.CaptureSteps.back();

        const size_t count = static_cast<size_t>(s.Width) * static_cast<size_t>(s.Height);
        s.T0.resize(count, 0.0f);
        s.Trait0.resize(count, 0.0f);
        s.DriveX.resize(count, 0.0f);
        s.DriveY.resize(count, 0.0f);

        // Compute spin centroid if needed (matches scenes_flat.spin_scene)
        double spinOffsetX = 0.0;
        double spinOffsetY = 0.0;

        if (kind == SceneKind::Spin)
        {
            double sumT = 0.0;
            double sumTx = 0.0;
            double sumTy = 0.0;

            for (double y = 500.0; y < 6500.0; y += 10.0)
            {
                for (double x = 6000.0; x < 11000.0; x += 10.0)
                {
                    const double tVal = PeninsulaBodyB(x, y);
                    sumT += tVal;
                    sumTx += tVal * x;
                    sumTy += tVal * y;
                }
            }

            const double gx = sumTx / sumT;
            const double gy = sumTy / sumT;
            spinOffsetX = 6400.0 - gx;
            spinOffsetY = 4800.0 - gy;
        }

        const double penLen = std::hypot(0.98, -0.196);
        const double penDx = 0.98 / penLen;
        const double penDy = -0.196 / penLen;
        const double cupRad = 30.0 * std::numbers::pi / 180.0;
        const double cupDx = std::cos(cupRad);
        const double cupDy = -std::sin(cupRad);
        const double spinOmega = 2.0 * std::numbers::pi / 300.0;

        for (int32_t j = 0; j < s.Height; ++j)
        {
            const double y = (static_cast<double>(j) + 0.5) * s.DxKm;

            for (int32_t i = 0; i < s.Width; ++i)
            {
                const double x = (static_cast<double>(i) + 0.5) * s.DxKm;
                const size_t idx = static_cast<size_t>(j) * static_cast<size_t>(s.Width) + static_cast<size_t>(i);
                double tVal = 0.0;
                double traitVal = 0.0;
                double ux = 0.0;
                double uy = 0.0;

                switch (kind)
                {
                case SceneKind::TwoCircles:
                {
                    const double tA = DiscThickness(x, y, 2400.0, 4800.0, 1700.0);
                    const double tB = DiscThickness(x, y, 8400.0, 4800.0, 2100.0);
                    tVal = tA + tB;

                    if (traits_enabled)
                    {
                        // Soft accreting terrane A (-1 => 0.25x visc) vs stiff craton B (+1 => 4x visc)
                        traitVal = -1.0 * tA + 1.0 * tB;
                    }

                    const double speed = k_DriveSpeed * 0.5 * (1.0 - std::tanh((x - 6300.0) / 400.0));
                    ux = speed;
                    uy = 0.0;
                    break;
                }
                case SceneKind::PeninsulaPlume:
                {
                    const double aVal = EllipseThickness(x, y, 3900.0, 5750.0, 1600.0, 2200.0);
                    const double bodyVal = EllipseThickness(x, y, 8500.0, 2750.0, 2000.0, 1700.0);
                    const double bVal = PeninsulaBodyB(x, y);
                    tVal = aVal + bVal;

                    if (traits_enabled)
                    {
                        // Continent B core is stiff craton (+1 => 4x), its peninsula is soft mobile belt (-1 => 0.25x), A is normal (0)
                        const double penOnly = std::max(bVal - bodyVal, 0.0);
                        traitVal = 1.0 * bodyVal - 1.0 * penOnly;
                    }

                    const double proj = penDx * x + penDy * y;
                    const double speed = k_DriveSpeed * 0.5 * (1.0 - std::tanh((proj - 5800.0) / 400.0));
                    ux = speed * penDx;
                    uy = speed * penDy;
                    break;
                }
                case SceneKind::Cup:
                {
                    tVal = PeninsulaBodyB(x + 5500.0, y - 8000.0);
                    ux = k_DriveSpeed * cupDx;
                    uy = k_DriveSpeed * cupDy;
                    break;
                }
                case SceneKind::Spin:
                {
                    tVal = PeninsulaBodyB(x - spinOffsetX, y - spinOffsetY);
                    const double rx = x - 6400.0;
                    const double ry = y - 4800.0;
                    const double r = std::hypot(rx, ry);
                    const double om = spinOmega * 0.5 * (1.0 - std::tanh((r - 4000.0) / 400.0));
                    ux = -om * ry;
                    uy = om * rx;
                    break;
                }
                case SceneKind::G1Combined:
                {
                    // 1. Western supercontinent sitting across the x=4200 km rift, with a soft central mobile belt
                    //    flanked by two stiff craton shields.
                    const double wCont = EllipseThickness(x, y, 4200.0, 5600.0, 2600.0, 2300.0);
                    const double riftSoft = std::exp(-((x - 4200.0) * (x - 4200.0)) / (2.0 * 650.0 * 650.0));
                    const double wTrait = 0.8 - 1.7 * riftSoft; // -0.9 in rift center, +0.8 on flanks

                    // 2. Eastern craton + pointy oblique southwest-jutting soft peninsula
                    const double eBody = EllipseThickness(x, y, 13900.0, 5200.0, 2400.0, 2500.0);
                    double ePen = 0.0;

                    if (y >= 5400.0 && y <= 9400.0)
                    {
                        const double penCenterX = 12300.0 - 0.38 * (y - 5400.0);
                        const double halfW = 850.0 - 650.0 * std::clamp((y - 5400.0) / 3600.0, 0.0, 1.0);
                        const double across = std::clamp((halfW - std::abs(x - penCenterX)) / k_EdgeRampKm, 0.0, 1.0);
                        const double tip = std::clamp((9100.0 - y) / k_EdgeRampKm, 0.0, 1.0);
                        ePen = k_ContinentTKm * across * tip;
                    }

                    const double eCont = std::max(eBody, ePen);
                    const double ePenOnly = std::max(eCont - eBody, 0.0);
                    const double eTraitMass = 1.0 * eBody - 0.85 * ePenOnly;

                    // 3. Southern soft accreting terrane/arc drifting NE into Continent E's southern flank
                    const double terrane = EllipseThickness(x, y, 10200.0, 11800.0, 1150.0, 700.0);

                    tVal = wCont + eCont + terrane;
                    traitVal = wTrait * wCont + eTraitMass - 1.0 * terrane;

                    // Smooth analytic mantle drive:
                    //   - Divergent upwelling along x = 4200 km (west side moves -28 km/My, east side +38 km/My)
                    //   - Oblique convergent trench along s = x + 0.25*(y - 6000) = 11400 km (east craton drifts -12 km/My)
                    //   - Northeastward ocean-floor push carrying the southern terrane into Continent E
                    const double riftPush = 0.5 * (1.0 + std::tanh((x - 4200.0) / 550.0));
                    const double trenchS = x + 0.22 * (y - 6000.0);
                    const double trenchDrop = 0.5 * (1.0 - std::tanh((trenchS - 11400.0) / 500.0));
                    const double uRiftToTrench = -28.0 + 66.0 * riftPush; // -28 west of rift, +38 east of rift
                    const double uBaseX = uRiftToTrench * trenchDrop - 12.0 * (1.0 - trenchDrop);
                    const double uBaseY = -6.0 * riftPush * trenchDrop;

                    // Smooth NE push localized in the southern ocean for the accreting terrane
                    const double southMask = 0.5 * (1.0 + std::tanh((y - 8600.0) / 900.0)) *
                                             0.5 * (1.0 + std::tanh((x - 7200.0) / 900.0)) *
                                             0.5 * (1.0 - std::tanh((x - 14800.0) / 900.0));
                    ux = uBaseX * (1.0 - 0.65 * southMask) + 32.0 * southMask;
                    uy = uBaseY * (1.0 - 0.65 * southMask) - 34.0 * southMask;
                    break;
                }
                case SceneKind::Invalid:
                    break;
                }

                s.T0[idx] = static_cast<float>(tVal);
                s.Trait0[idx] = static_cast<float>(traitVal);
                s.DriveX[idx] = static_cast<float>(ux);
                s.DriveY[idx] = static_cast<float>(uy);
            }
        }

        return s;
    }

    UniformsHost MakeUniforms(const SceneData& scene,
                              const RunOptions& options,
                              int32_t smooth_sweeps,
                              int32_t channel_substeps,
                              double t_my)
    {
        const double kgOverA0 = options.PhysicalGpe
            ? (k_GravityMPerS2 * k_RhoCrustKgPerM3 * (1.0 - k_RhoCrustKgPerM3 / k_RhoMantleKgPerM3) /
               (2.0 * k_EffectiveBasalDragPaSPerM) * k_SecondsPerMy)
            : k_KgOverA0;
        const double t0Km = options.PhysicalGpe ? k_ContinentTKm : k_T0Km;
        const double lcKm = std::sqrt(
            2.0 * kgOverA0 * (k_LithosphereKm * k_LithosphereKm * k_LithosphereKm) /
            (k_Argand * k_ArgandU0));
        const double tauEMy = 0.45 / std::log(2.0);
        const double edotDecayW = std::exp(-scene.DtMy / tauEMy);
        const double smoothK = (k_LwKm * k_LwKm) / (2.0 * static_cast<double>(smooth_sweeps) * scene.DxKm * scene.DxKm);

        const double hMeters = k_ChannelHMaxKm * 1000.0;
        const double kappaPerS = k_ChannelRhoG * (hMeters * hMeters * hMeters) / (12.0 * k_ChannelMuPaS);
        const double kFull = kappaPerS * 1e-6 * k_SecondsPerMy * k_ElevPerT;
        const double hSub = scene.DtMy / static_cast<double>(channel_substeps);
        const double channelKSub = kFull * hSub / (scene.DxKm * scene.DxKm);

        UniformsHost u{};
        u.Width = static_cast<uint32_t>(scene.Width);
        u.Height = static_cast<uint32_t>(scene.Height);
        u.DxKm = static_cast<float>(scene.DxKm);
        u.DtMy = static_cast<float>(scene.DtMy);

        u.T0Km = static_cast<float>(t0Km);
        u.EpsKm = static_cast<float>(k_EpsKm);
        u.SeaKm = static_cast<float>(k_SeaKm);
        u.ExWKm = static_cast<float>(k_ExWKm);

        u.StallKm = static_cast<float>(k_StallKm);
        u.LcKm = static_cast<float>(lcKm);
        u.LminKm = static_cast<float>(k_LminKm);
        u.KgOverA0 = static_cast<float>(kgOverA0);

        u.EdotYPerMy = static_cast<float>(k_EdotYPerMy);
        u.AFloor = static_cast<float>(k_AFloor);
        u.EdotDecayW = static_cast<float>(edotDecayW);
        u.SmoothK = static_cast<float>(smoothK);

        u.ThincBeta = static_cast<float>(k_ThincBeta);
        u.ThincSeaKm = static_cast<float>(k_SeaKm);
        u.ChannelKSub = static_cast<float>(channelKSub);
        u.ChannelOnsetKm = static_cast<float>(k_ChannelOnsetKm);

        u.ChannelHMaxKm = static_cast<float>(k_ChannelHMaxKm);
        u.ChannelRecvLoKm = static_cast<float>(k_ChannelRecvLoKm);
        u.ChannelRecvHiKm = static_cast<float>(k_ChannelRecvHiKm);
        u.PtCfl = options.PtCfl;

        u.PtDamp = options.PtDamp;
        u.PlumeRampLoKm = static_cast<float>(k_PlumeRampLoKm);
        u.PlumeRampWidthKm = static_cast<float>(k_PlumeRampWidthKm);
        u.PlumeCount = static_cast<uint32_t>(scene.Plumes.size());
        u.Flags = (options.StaggeredAdvect ? k_FlagStaggeredAdvect : 0u) |
                  (options.PhysicalGpe ? k_FlagPhysicalGpe : 0u) |
                  (options.NoStall ? k_FlagNoStall : 0u);
        u.TraitLog2Span = 2.0f;

        for (size_t p = 0u; p < scene.Plumes.size() && p < 4u; ++p)
        {
            const PlumeSpec& pl = scene.Plumes[p];
            const double ot = PlumeOnTime(t_my, t_my + scene.DtMy, pl.PeriodMy, pl.OnMy);
            const float invTwoSigmaSq = static_cast<float>(1.0 / (2.0 * pl.SigmaKm * pl.SigmaKm));
            const float weight = static_cast<float>(pl.PeakRateKmPerMy * ot);
            u.Plumes[p] = { static_cast<float>(pl.XKm), static_cast<float>(pl.YKm), invTwoSigmaSq, weight };
        }

        return u;
    }

    void BuildGraph(loom::GraphBuilder& graph, const GraphConfig& cfg)
    {
        const int64_t cellBytes = static_cast<int64_t>(cfg.Width) * static_cast<int64_t>(cfg.Height) * static_cast<int64_t>(sizeof(float));
        const int64_t cellVec2Bytes = cellBytes * 2;
        const int64_t cellVec4Bytes = cellBytes * 4;
        const int64_t uBytes = static_cast<int64_t>(cfg.Height) * static_cast<int64_t>(cfg.Width + 1) * static_cast<int64_t>(sizeof(float));
        const int64_t uVec4Bytes = uBytes * 4;
        const int64_t vBytes = static_cast<int64_t>(cfg.Height + 1) * static_cast<int64_t>(cfg.Width) * static_cast<int64_t>(sizeof(float));
        const int64_t vVec4Bytes = vBytes * 4;
        const int64_t cornerBytes = static_cast<int64_t>(cfg.Height + 1) * static_cast<int64_t>(cfg.Width + 1) * static_cast<int64_t>(sizeof(float));
        const int64_t intXBytes = static_cast<int64_t>(cfg.Height) * static_cast<int64_t>(cfg.Width - 1) * static_cast<int64_t>(sizeof(float));
        const int64_t intYBytes = static_cast<int64_t>(cfg.Height - 1) * static_cast<int64_t>(cfg.Width) * static_cast<int64_t>(sizeof(float));
        const int64_t maxFluxBytes = std::max(intXBytes, intYBytes);
        const int64_t partialBytes = static_cast<int64_t>(cfg.PartialCount) * static_cast<int64_t>(sizeof(float));

        graph.Import(loom::BufferImportDeclaration{ .Key = ParamsKey, .ByteSize = static_cast<int64_t>(sizeof(UniformsHost)) });
        graph.Import(loom::BufferImportDeclaration{ .Key = ThicknessKey, .ByteSize = cellBytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = VolcKey, .ByteSize = cellBytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = TraitKey, .ByteSize = cellBytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = EdotKey, .ByteSize = cellBytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = DriveXKey, .ByteSize = cellBytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = DriveYKey, .ByteSize = cellBytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = VelUKey, .ByteSize = uBytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = VelVKey, .ByteSize = vBytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = PtDuKey, .ByteSize = uBytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = PtDvKey, .ByteSize = vBytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = NormResultKey, .ByteSize = static_cast<int64_t>(sizeof(float)) });
        graph.Import(loom::BufferImportDeclaration{ .Key = CellVelKey, .ByteSize = cellVec2Bytes });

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

        declarePersistent(CellCoeffKey, cellVec4Bytes);
        declarePersistent(CellForceKey, cellVec2Bytes);
        declarePersistent(CornerCcKey, cornerBytes);
        declarePersistent(FaceDataUKey, uVec4Bytes);
        declarePersistent(FaceDataVKey, vVec4Bytes);
        declarePersistent(CourantXKey, intXBytes);
        declarePersistent(CourantYKey, intYBytes);

        declareFrame(TauNormalKey, cellVec2Bytes);
        declareFrame(TauShearKey, cornerBytes);
        declareFrame(PartialNormKey, partialBytes);
        declareFrame(SmoothAKey, cellBytes);
        declareFrame(SmoothBKey, cellBytes);
        declareFrame(FluxKey, maxFluxBytes);
        declareFrame(ScaleKey, cellBytes);
        declareFrame(ThicknessScratchKey, cellBytes);
        declareFrame(VolcScratchKey, cellBytes);
        declareFrame(TraitScratchKey, cellBytes);

        const auto makeKey = [&](std::string_view name) -> loom::PassKey
        {
            return *loom::PassKey::FromName(graph, name);
        };

        constexpr loom::RunPolicy k_Trigger = loom::RunPolicy::OnTrigger;
        constexpr loom::QueueAffinity k_Queue = loom::QueueAffinity::Graphics;
        const int32_t totalFaceSlots = (cfg.Width + 1) * (cfg.Height + 1);

        const auto buildMainSequence = [&](loom::SequenceBuilder& seq)
        {

        // 1. PrepGroup
        {
            loom::PassGroupScope scope = seq.OpenGroup(PrepGroup);

            const auto prepCells = [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumFlat", "PrepareSolveCellsCS");
                pass.Bind("Uniforms", ParamsKey);
                pass.BindFrameStart("ThicknessIn", ThicknessKey);
                pass.BindFrameStart("TraitIn", TraitKey);
                pass.BindFrameStart("EdotIn", EdotKey);
                pass.Bind("DriveXIn", DriveXKey);
                pass.Bind("DriveYIn", DriveYKey);
                pass.Bind("CellCoeffOut", CellCoeffKey, loom::AccessModifier::WriteOnly);
                pass.Bind("CellForceOut", CellForceKey, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(cfg.Width, cfg.Height, 1);
            };

            const auto prepCorners = [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumFlat", "PrepareSolveCornersCS");
                pass.Bind("Uniforms", ParamsKey);
                pass.Bind("CellCoeffIn", CellCoeffKey);
                pass.Bind("CornerCcOut", CornerCcKey, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(cfg.Width + 1, cfg.Height + 1, 1);
            };

            const auto prepFaces = [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumFlat", "PrepareSolveFacesCS");
                pass.Bind("Uniforms", ParamsKey);
                pass.Bind("CellCoeffIn", CellCoeffKey);
                pass.Bind("CellForceIn", CellForceKey);
                pass.Bind("CornerCcIn", CornerCcKey);
                pass.Bind("FaceDataUOut", FaceDataUKey, loom::AccessModifier::WriteOnly);
                pass.Bind("FaceDataVOut", FaceDataVKey, loom::AccessModifier::WriteOnly);
                pass.Bind("PtDuRW", PtDuKey);
                pass.Bind("PtDvRW", PtDvKey);
                pass.Bind("VelURW", VelUKey);
                pass.Bind("VelVRW", VelVKey);
                pass.DispatchThreads(cfg.Width + 1, cfg.Height + 1, 1);
            };

            const auto rhsNorm = [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumFlat", "RhsNormCS");
                pass.Bind("Uniforms", ParamsKey);
                pass.Bind("FaceDataUIn", FaceDataUKey);
                pass.Bind("FaceDataVIn", FaceDataVKey);
                pass.Bind("PartialNormOut", PartialNormKey, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(totalFaceSlots, 1, 1);
            };

            const auto rhsFinish = [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumFlat", "ReduceNormFinishCS");
                pass.Bind("PartialNormIn", PartialNormKey);
                pass.Bind("NormResultOut", NormResultKey, loom::AccessModifier::WriteOnly);
                pass.StaticParams(ReduceFinishParams{ .partialCount = static_cast<uint32_t>(cfg.PartialCount) });
                pass.DispatchThreads(k_ReduceThreads, 1, 1);
            };

            seq.AddDispatch(makeKey("Continuum.PrepCells"), k_Trigger, k_Queue, prepCells);
            seq.AddDispatch(makeKey("Continuum.PrepCorners"), k_Trigger, k_Queue, prepCorners);
            seq.AddDispatch(makeKey("Continuum.PrepFaces"), k_Trigger, k_Queue, prepFaces);
            seq.AddDispatch(makeKey("Continuum.RhsNorm"), k_Trigger, k_Queue, rhsNorm);
            seq.AddDispatch(makeKey("Continuum.RhsFinish"), k_Trigger, k_Queue, rhsFinish);
        }

        // 2. PtBatchGroup (k_PtBatchSize iterations + final residual norm)
        {
            loom::PassGroupScope scope = seq.OpenGroup(PtBatchGroup);

            const auto ptStress = [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumFlat", "PtStressCS");
                pass.Bind("Uniforms", ParamsKey);
                pass.Bind("CellCoeffIn", CellCoeffKey);
                pass.Bind("CornerCcIn", CornerCcKey);
                pass.Bind("VelUIn", VelUKey);
                pass.Bind("VelVIn", VelVKey);
                pass.Bind("TauNormalOut", TauNormalKey, loom::AccessModifier::WriteOnly);
                pass.Bind("TauShearOut", TauShearKey, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(cfg.Width + 1, cfg.Height + 1, 1);
            };

            const auto ptUpdate = [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumFlat", "PtUpdateCS");
                pass.Bind("Uniforms", ParamsKey);
                pass.Bind("FaceDataUIn", FaceDataUKey);
                pass.Bind("FaceDataVIn", FaceDataVKey);
                pass.Bind("TauNormalIn", TauNormalKey);
                pass.Bind("TauShearIn", TauShearKey);
                pass.Bind("VelURW", VelUKey);
                pass.Bind("VelVRW", VelVKey);
                pass.Bind("PtDuRW", PtDuKey);
                pass.Bind("PtDvRW", PtDvKey);
                pass.DispatchThreads(cfg.Width + 1, cfg.Height + 1, 1);
            };

            for (int32_t iter = 0; iter < k_PtBatchSize; ++iter)
            {
                seq.AddDispatch(makeKey(std::format("Continuum.PtStress.{}", iter)), k_Trigger, k_Queue, ptStress);
                seq.AddDispatch(makeKey(std::format("Continuum.PtUpdate.{}", iter)), k_Trigger, k_Queue, ptUpdate);
            }

            const auto ptResNorm = [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumFlat", "PtResidualNormCS");
                pass.Bind("Uniforms", ParamsKey);
                pass.Bind("FaceDataUIn", FaceDataUKey);
                pass.Bind("FaceDataVIn", FaceDataVKey);
                pass.Bind("TauNormalIn", TauNormalKey);
                pass.Bind("TauShearIn", TauShearKey);
                pass.Bind("VelUIn", VelUKey);
                pass.Bind("VelVIn", VelVKey);
                pass.Bind("PartialNormOut", PartialNormKey, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(totalFaceSlots, 1, 1);
            };

            const auto ptResFinish = [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumFlat", "ReduceNormFinishCS");
                pass.Bind("PartialNormIn", PartialNormKey);
                pass.Bind("NormResultOut", NormResultKey, loom::AccessModifier::WriteOnly);
                pass.StaticParams(ReduceFinishParams{ .partialCount = static_cast<uint32_t>(cfg.PartialCount) });
                pass.DispatchThreads(k_ReduceThreads, 1, 1);
            };

            seq.AddDispatch(makeKey("Continuum.PtStress.Final"), k_Trigger, k_Queue, ptStress);
            seq.AddDispatch(makeKey("Continuum.PtResNorm"), k_Trigger, k_Queue, ptResNorm);
            seq.AddDispatch(makeKey("Continuum.PtResFinish"), k_Trigger, k_Queue, ptResFinish);
        }

        // 3. VelAndEdotGroup
        {
            loom::PassGroupScope scope = seq.OpenGroup(VelAndEdotGroup);

            const auto cellVelStrain = [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumFlat", "CellVelStrainCS");
                pass.Bind("Uniforms", ParamsKey);
                pass.Bind("CellCoeffIn", CellCoeffKey);
                pass.Bind("CornerCcIn", CornerCcKey);
                pass.Bind("DriveXIn", DriveXKey);
                pass.Bind("DriveYIn", DriveYKey);
                pass.Bind("VelUIn", VelUKey);
                pass.Bind("VelVIn", VelVKey);
                pass.Bind("CellVelOut", CellVelKey, loom::AccessModifier::WriteOnly);
                pass.Bind("SmoothOut", SmoothAKey, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(cfg.Width, cfg.Height, 1);
            };

            seq.AddDispatch(makeKey("Continuum.CellVelStrain"), k_Trigger, k_Queue, cellVelStrain);

            loom::ResourceKey<loom::Buffer> smoothSrc = SmoothAKey;
            loom::ResourceKey<loom::Buffer> smoothDst = SmoothBKey;

            for (int32_t sweep = 0; sweep < cfg.SmoothSweeps; ++sweep)
            {
                const loom::ResourceKey<loom::Buffer> srcKey = smoothSrc;
                const loom::ResourceKey<loom::Buffer> dstKey = smoothDst;

                const auto smoothPass = [&, srcKey, dstKey](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumFlat", "SmoothEdotCS");
                    pass.Bind("Uniforms", ParamsKey);
                    pass.Bind("CellCoeffIn", CellCoeffKey);
                    pass.Bind("SmoothIn", srcKey);
                    pass.Bind("SmoothOut", dstKey, loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(cfg.Width, cfg.Height, 1);
                };

                seq.AddDispatch(makeKey(std::format("Continuum.SmoothEdot.{}", sweep)), k_Trigger, k_Queue, smoothPass);
                std::swap(smoothSrc, smoothDst);
            }

            const loom::ResourceKey<loom::Buffer> finalSmoothKey = smoothSrc;

            const auto updateEdot = [&, finalSmoothKey](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumFlat", "UpdateEdotCourantCS");
                pass.Bind("Uniforms", ParamsKey);
                pass.Bind("SmoothIn", finalSmoothKey);
                pass.Bind("CellVelIn", CellVelKey);
                pass.Bind("FaceDataUIn", FaceDataUKey);
                pass.Bind("FaceDataVIn", FaceDataVKey);
                pass.Bind("VelUIn", VelUKey);
                pass.Bind("VelVIn", VelVKey);
                pass.Bind("DriveXIn", DriveXKey);
                pass.Bind("DriveYIn", DriveYKey);
                pass.Bind("EdotRW", EdotKey);
                pass.Bind("CourantXOut", CourantXKey, loom::AccessModifier::WriteOnly);
                pass.Bind("CourantYOut", CourantYKey, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(cfg.Width, cfg.Height, 1);
            };

            seq.AddDispatch(makeKey("Continuum.UpdateEdotCourant"), k_Trigger, k_Queue, updateEdot);
        }

        const auto emitTransportGroup = [&](loom::PassGroupKey groupKey, bool yFirst, std::string_view prefix)
        {
            loom::PassGroupScope scope = seq.OpenGroup(groupKey);

            const auto emitX = [&](loom::ResourceKey<loom::Buffer> tIn,
                                   loom::ResourceKey<loom::Buffer> vIn,
                                   loom::ResourceKey<loom::Buffer> trIn,
                                   loom::ResourceKey<loom::Buffer> tOut,
                                   loom::ResourceKey<loom::Buffer> vOut,
                                   loom::ResourceKey<loom::Buffer> trOut)
            {
                const auto flux = [&, tIn](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumFlat", "AdvectXFluxCS");
                    pass.Bind("Uniforms", ParamsKey);
                    pass.Bind("ThicknessIn", tIn);
                    pass.Bind("CourantXIn", CourantXKey);
                    pass.Bind("FluxOut", FluxKey, loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(cfg.Width - 1, cfg.Height, 1);
                };

                const auto scale = [&, tIn](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumFlat", "AdvectXScaleCS");
                    pass.Bind("Uniforms", ParamsKey);
                    pass.Bind("ThicknessIn", tIn);
                    pass.Bind("FluxIn", FluxKey);
                    pass.Bind("ScaleOut", ScaleKey, loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(cfg.Width, cfg.Height, 1);
                };

                const auto apply = [&, tIn, vIn, trIn, tOut, vOut, trOut](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumFlat", "AdvectXApplyCS");
                    pass.Bind("Uniforms", ParamsKey);
                    pass.Bind("ThicknessIn", tIn);
                    pass.Bind("VolcIn", vIn);
                    pass.Bind("TraitIn", trIn);
                    pass.Bind("FluxIn", FluxKey);
                    pass.Bind("ScaleIn", ScaleKey);
                    pass.Bind("ThicknessOut", tOut, loom::AccessModifier::WriteOnly);
                    pass.Bind("VolcOut", vOut, loom::AccessModifier::WriteOnly);
                    pass.Bind("TraitOut", trOut, loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(cfg.Width, cfg.Height, 1);
                };

                seq.AddDispatch(makeKey(std::format("{}.AdvXFlux", prefix)), k_Trigger, k_Queue, flux);
                seq.AddDispatch(makeKey(std::format("{}.AdvXScale", prefix)), k_Trigger, k_Queue, scale);
                seq.AddDispatch(makeKey(std::format("{}.AdvXApply", prefix)), k_Trigger, k_Queue, apply);
            };

            const auto emitY = [&](loom::ResourceKey<loom::Buffer> tIn,
                                   loom::ResourceKey<loom::Buffer> vIn,
                                   loom::ResourceKey<loom::Buffer> trIn,
                                   loom::ResourceKey<loom::Buffer> tOut,
                                   loom::ResourceKey<loom::Buffer> vOut,
                                   loom::ResourceKey<loom::Buffer> trOut)
            {
                const auto flux = [&, tIn](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumFlat", "AdvectYFluxCS");
                    pass.Bind("Uniforms", ParamsKey);
                    pass.Bind("ThicknessIn", tIn);
                    pass.Bind("CourantYIn", CourantYKey);
                    pass.Bind("FluxOut", FluxKey, loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(cfg.Width, cfg.Height - 1, 1);
                };

                const auto scale = [&, tIn](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumFlat", "AdvectYScaleCS");
                    pass.Bind("Uniforms", ParamsKey);
                    pass.Bind("ThicknessIn", tIn);
                    pass.Bind("FluxIn", FluxKey);
                    pass.Bind("ScaleOut", ScaleKey, loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(cfg.Width, cfg.Height, 1);
                };

                const auto apply = [&, tIn, vIn, trIn, tOut, vOut, trOut](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumFlat", "AdvectYApplyCS");
                    pass.Bind("Uniforms", ParamsKey);
                    pass.Bind("ThicknessIn", tIn);
                    pass.Bind("VolcIn", vIn);
                    pass.Bind("TraitIn", trIn);
                    pass.Bind("FluxIn", FluxKey);
                    pass.Bind("ScaleIn", ScaleKey);
                    pass.Bind("ThicknessOut", tOut, loom::AccessModifier::WriteOnly);
                    pass.Bind("VolcOut", vOut, loom::AccessModifier::WriteOnly);
                    pass.Bind("TraitOut", trOut, loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(cfg.Width, cfg.Height, 1);
                };

                seq.AddDispatch(makeKey(std::format("{}.AdvYFlux", prefix)), k_Trigger, k_Queue, flux);
                seq.AddDispatch(makeKey(std::format("{}.AdvYScale", prefix)), k_Trigger, k_Queue, scale);
                seq.AddDispatch(makeKey(std::format("{}.AdvYApply", prefix)), k_Trigger, k_Queue, apply);
            };

            if (!yFirst)
            {
                emitX(ThicknessKey, VolcKey, TraitKey, ThicknessScratchKey, VolcScratchKey, TraitScratchKey);
                emitY(ThicknessScratchKey, VolcScratchKey, TraitScratchKey, ThicknessKey, VolcKey, TraitKey);
            }
            else
            {
                emitY(ThicknessKey, VolcKey, TraitKey, ThicknessScratchKey, VolcScratchKey, TraitScratchKey);
                emitX(ThicknessScratchKey, VolcScratchKey, TraitScratchKey, ThicknessKey, VolcKey, TraitKey);
            }

            loom::ResourceKey<loom::Buffer> tSrc = ThicknessKey;
            loom::ResourceKey<loom::Buffer> vSrc = VolcKey;
            loom::ResourceKey<loom::Buffer> trSrc = TraitKey;
            loom::ResourceKey<loom::Buffer> tDst = ThicknessScratchKey;
            loom::ResourceKey<loom::Buffer> vDst = VolcScratchKey;
            loom::ResourceKey<loom::Buffer> trDst = TraitScratchKey;

            for (int32_t sub = 0; sub < cfg.ChannelSubsteps; ++sub)
            {
                const loom::ResourceKey<loom::Buffer> curTSrc = tSrc;
                const loom::ResourceKey<loom::Buffer> curVSrc = vSrc;
                const loom::ResourceKey<loom::Buffer> curTrSrc = trSrc;
                const loom::ResourceKey<loom::Buffer> curTDst = tDst;
                const loom::ResourceKey<loom::Buffer> curVDst = vDst;
                const loom::ResourceKey<loom::Buffer> curTrDst = trDst;

                const auto chanPass = [&, curTSrc, curVSrc, curTrSrc, curTDst, curVDst, curTrDst](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumFlat", "ChannelFlowSubstepCS");
                    pass.Bind("Uniforms", ParamsKey);
                    pass.Bind("ThicknessIn", curTSrc);
                    pass.Bind("VolcIn", curVSrc);
                    pass.Bind("TraitIn", curTrSrc);
                    pass.Bind("ThicknessOut", curTDst, loom::AccessModifier::WriteOnly);
                    pass.Bind("VolcOut", curVDst, loom::AccessModifier::WriteOnly);
                    pass.Bind("TraitOut", curTrDst, loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(cfg.Width, cfg.Height, 1);
                };

                seq.AddDispatch(makeKey(std::format("{}.Channel.{}", prefix, sub)), k_Trigger, k_Queue, chanPass);
                std::swap(tSrc, tDst);
                std::swap(vSrc, vDst);
                std::swap(trSrc, trDst);
            }

            if (tSrc != ThicknessKey)
            {
                const auto copyBack = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumFlat", "CopyStateCS");
                    pass.Bind("Uniforms", ParamsKey);
                    pass.Bind("ThicknessIn", ThicknessScratchKey);
                    pass.Bind("VolcIn", VolcScratchKey);
                    pass.Bind("TraitIn", TraitScratchKey);
                    pass.Bind("ThicknessOut", ThicknessKey, loom::AccessModifier::WriteOnly);
                    pass.Bind("VolcOut", VolcKey, loom::AccessModifier::WriteOnly);
                    pass.Bind("TraitOut", TraitKey, loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(cfg.Width, cfg.Height, 1);
                };

                seq.AddDispatch(makeKey(std::format("{}.ChannelCopyBack", prefix)), k_Trigger, k_Queue, copyBack);
            }

            const auto plumePass = [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumFlat", "PlumeDepositCS");
                pass.Bind("Uniforms", ParamsKey);
                pass.Bind("ThicknessRW", ThicknessKey);
                pass.Bind("VolcRW", VolcKey);
                pass.Params(PlumePushKey);
                pass.DispatchThreads(cfg.Width, cfg.Height, 1);
            };

            seq.AddDispatch(makeKey(std::format("{}.PlumeDeposit", prefix)), k_Trigger, k_Queue, plumePass);
        };

        // 4. TransportGroup (X then Y) & TransportYXGroup (Y then X, for alternating Strang splitting)
        emitTransportGroup(TransportGroup, false, "Continuum.XY");
        emitTransportGroup(TransportYXGroup, true, "Continuum.YX");
        };

        graph.AddSequence(MainSequence, buildMainSequence);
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
        rhi::OperationFuture reply = resources.DestroyResource(handle);
        return resources.Wait(reply, k_TimeoutNs) == rhi::FutureState::Complete;
    }

    bool CreateAndSupplyDeviceBuffer(ResourceContext& resources,
                                     loom::Graph& graph,
                                     loom::ResourceKey<loom::Buffer> key,
                                     std::span<const float> initial_data,
                                     std::string_view name,
                                     GraphicsResource& out_handle)
    {
        const RhiBufferResourceData init{ std::as_bytes(initial_data), 0u };
        BufferCreateInfo info{};
        info.Domain = ResourceDomain::GPUOnly;
        info.Usage = BufferUsageBits::ComputeShaderUAV | BufferUsageBits::TransferSource;
        info.Size = initial_data.size_bytes();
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
        info.Name = "Continuum.Params";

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
            std::cerr << std::format("ContinuumFlat: Trigger('{}') failed\n", group.Name);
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
                    std::cerr << std::format("ContinuumFlat: '{}' ran {} of {} pass(es):\n{}",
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
                    std::cerr << "ContinuumFlat: frame slot timeout\n";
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
                std::cerr << std::format("ContinuumFlat: Tick('{}') failed\n", group.Name);
                return false;
            }
        }

        std::cerr << std::format("ContinuumFlat: Tick('{}') timed out\n", group.Name);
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
            std::cerr << "ContinuumFlat: readback copy or map failed\n";
            return false;
        }

        std::memcpy(dst.data(), mapReply.Get(), dst.size_bytes());
        rhi::OperationFuture unmapReply = resources.UnmapBuffer(staging, dst.size_bytes(), 0u);
        return resources.Wait(unmapReply, k_TimeoutNs) == rhi::FutureState::Complete;
    }

    bool WriteBinaryFloats(const std::filesystem::path& path, std::span<const float> values)
    {
        std::ofstream file(path, std::ios::binary);

        if (!file.is_open())
        {
            return false;
        }

        file.write(reinterpret_cast<const char*>(values.data()), static_cast<std::streamsize>(values.size_bytes()));
        return file.good();
    }
}
