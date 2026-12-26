#include "ClimateKinds.hpp"
#include "BiomeCohesion.hpp"
#include "ClimateGpuContext.hpp"
#include "ClimateGpuRunner.hpp"
#include "ClimateIo.hpp"
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "FieldKinds.hpp"
#include "KindRegistry.hpp"
#include "SphereMeshFV.hpp"
#include "TileDownscale.hpp"
#include "async/Task.hpp"
#include <cstdint>
#include <expected>
#include <format>
#include <string>
#include <utility>
#include <vector>

namespace
{
    [[nodiscard]] cc::KindResult FailRun(cc::Context& context, std::string message);
    [[nodiscard]] cc::KindResult SucceedRun() noexcept;
    [[nodiscard]] cc::Artifact PackField2D(int32_t width, int32_t height, const std::vector<float>& values);
    [[nodiscard]] planet::climate::ClimateResult<planet::climate::ClimateStateM3> RunGlobalClimateOnGpu(
        const planet::climate::SphereMeshFV& mesh,
        const planet::climate::ClimateMask& mask,
        const planet::climate::GenotypeParams& params,
        const planet::climate::SolverParams& solver_params);
}

static_assert(cc::Kind<planet::climate::ClimateSphereKind>);
static_assert(cc::Kind<planet::climate::ClimateTileKind>);

namespace planet::climate
{
foundation::Task<cc::KindResult> ClimateSphereKind::Run(const Params& params,
                                                        cc::Inputs,
                                                        cc::Context& context)
{
    ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(params.Order, 6371.0);

    if (!meshRes.has_value())
    {
        co_return FailRun(context,
                          std::format("planet.ClimateSphere: mesh failed ({})", ToString(meshRes.error())));
    }

    const ClimateMask mask = BuildTwoIslandMask(*meshRes);
    GenotypeParams gen{};
    gen.S0 = params.S0;
    gen.ObliquityDeg = params.ObliquityDeg;
    gen.WaterInventoryScale = params.WaterInventoryScale;
    gen.GreenhouseA = params.GreenhouseA;
    SolverParams sp{};
    sp.RelativeTolerance = 1e-5;
    sp.MaxIterations = 100;

    ClimateResult<ClimateStateM3> stateRes = RunGlobalClimateOnGpu(*meshRes, mask, gen, sp);

    if (!stateRes.has_value())
    {
        co_return FailRun(context,
                          std::format("planet.ClimateSphere: solve failed ({})", ToString(stateRes.error())));
    }

    BiomeCohesionParams bcParams{};
    bcParams.ClusterCount = params.BiomeClusters;
    bcParams.CohesionGamma = params.BiomeGamma;
    ClimateResult<BiomeCohesionState> bcRes = ComputeBiomeCohesion(*meshRes, mask, *stateRes, bcParams);

    if (!bcRes.has_value())
    {
        co_return FailRun(context,
                          std::format("planet.ClimateSphere: biome failed ({})", ToString(bcRes.error())));
    }

    const int32_t count = meshRes->CellCount;
    context.SetOutput(0, PackField2D(count, 1, bcRes->TempEffC));
    context.SetOutput(1, PackField2D(count, 1, bcRes->PrecipEffMYr));
    context.SetOutput(2, PackField2D(count, 1, bcRes->AridityEff));
    context.SetOutput(3, PackField2D(count, 1, stateRes->Moisture.FloodRainShare));
    co_return SucceedRun();
}

foundation::Task<cc::KindResult> ClimateTileKind::Run(const Params& params,
                                                      cc::Inputs,
                                                      cc::Context& context)
{
    ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(params.Order, 6371.0);

    if (!meshRes.has_value())
    {
        co_return FailRun(context,
                          std::format("planet.ClimateTile: mesh failed ({})", ToString(meshRes.error())));
    }

    const ClimateMask mask = BuildTwoIslandMask(*meshRes);
    GenotypeParams gen{};
    SolverParams sp{};
    sp.RelativeTolerance = 1e-5;
    sp.MaxIterations = 100;

    ClimateResult<ClimateStateM3> stateRes = RunGlobalClimateOnGpu(*meshRes, mask, gen, sp);

    if (!stateRes.has_value())
    {
        co_return FailRun(context,
                          std::format("planet.ClimateTile: solve failed ({})", ToString(stateRes.error())));
    }

    const DownscaleMode mode = (params.Mode == "geods")
        ? DownscaleMode::GeoDsHighPass
        : DownscaleMode::LfpmNative;
    ClimateResult<TileGridInput> gridRes = BuildGnomonicTileGrid(params.CenterLatDeg,
                                                                 params.CenterLonDeg,
                                                                 params.SizeKm,
                                                                 static_cast<int32_t>(params.InnerPx),
                                                                 static_cast<int32_t>(params.HaloPx),
                                                                 mode);

    if (!gridRes.has_value())
    {
        co_return FailRun(context,
                          std::format("planet.ClimateTile: grid failed ({})", ToString(gridRes.error())));
    }

    ClimateResult<TileClimateOutput> tileRes = DownscaleTileClimate(*meshRes, *stateRes, gen, *gridRes);

    if (!tileRes.has_value())
    {
        co_return FailRun(context,
                          std::format("planet.ClimateTile: downscale failed ({})",
                                      ToString(tileRes.error())));
    }

    context.SetOutput(0, PackField2D(tileRes->Width, tileRes->Height, tileRes->PrecipAnnualMYr));
    context.SetOutput(1, PackField2D(tileRes->Width, tileRes->Height, tileRes->TempMeanC));
    context.SetOutput(2, PackField2D(tileRes->Width, tileRes->Height, tileRes->FloodRainShare));
    context.SetOutput(3, PackField2D(tileRes->Width, tileRes->Height, tileRes->RainAnomalyLog));
    co_return SucceedRun();
}

std::vector<cc::Diagnostic> RegisterClimateKinds(cc::KindRegistry& registry)
{
    std::vector<cc::Diagnostic> diagnostics;
    std::expected<cc::KindId, cc::Diagnostic> results[]
    {
        registry.Register<ClimateSphereKind>(),
        registry.Register<ClimateTileKind>(),
    };

    for (std::expected<cc::KindId, cc::Diagnostic>& result : results)
    {
        if (!result.has_value())
        {
            diagnostics.push_back(std::move(result.error()));
        }
    }

    return diagnostics;
}
}

namespace
{
    cc::KindResult FailRun(cc::Context& context, std::string message)
    {
        context.Report(cc::Diagnostic
        {
            .Level = cc::Severity::Error,
            .Message = std::move(message),
        });
        return cc::KindResult{ .Status = cc::KindStatus::Failed };
    }

    cc::KindResult SucceedRun() noexcept
    {
        return cc::KindResult{ .Status = cc::KindStatus::Succeeded };
    }

    cc::Artifact PackField2D(int32_t width, int32_t height, const std::vector<float>& values)
    {
        cc::field::FieldSamples samples{};
        samples.Width = static_cast<uint32_t>(width);
        samples.Height = static_cast<uint32_t>(height);
        samples.Samples = values;
        return cc::field::MakeFieldArtifact(samples);
    }

    planet::climate::ClimateResult<planet::climate::ClimateStateM3> RunGlobalClimateOnGpu(
        const planet::climate::SphereMeshFV& mesh,
        const planet::climate::ClimateMask& mask,
        const planet::climate::GenotypeParams& params,
        const planet::climate::SolverParams& solver_params)
    {
        planet::climate::gpu::ClimateGpuContext gpuCtx{};
        const planet::climate::gpu::ClimateGpuContextConfig cfg
        {
            .Order = mesh.Order,
            .PreSweeps = solver_params.PreSmoothSweeps,
            .PostSweeps = solver_params.PostSmoothSweeps,
            .CycleKind = planet::solver::GpuCycleKind::VCycle,
            .WCycleStartLevel = 1,
            .Validation = planet::climate::gpu::ClimateGpuValidation::None,
            .Profile = planet::climate::gpu::ClimateGpuProfile::DeviceAddress,
        };

        if (!gpuCtx.Initialize(cfg))
        {
            return std::unexpected(planet::climate::ClimateError::DidNotConverge);
        }

        planet::climate::gpu::ClimateGpuRunner runner(gpuCtx);
        return runner.SolveGlobalClimateM3OnGpu(mesh, mask, params, solver_params);
    }
}
