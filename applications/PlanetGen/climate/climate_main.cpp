#include "BiomeCohesion.hpp"
#include "ClimateConstants.hpp"
#include "ClimateGpuContext.hpp"
#include "ClimateGpuRunner.hpp"
#include "ClimateIo.hpp"
#include "ClimateTypes.hpp"
#include "DescriptorFile.hpp"
#include "MoistureLfpm.hpp"
#include "SeasonalEbm.hpp"
#include "SphereMeshFV.hpp"
#include "TileDownscale.hpp"
#include "cli/CommandLine.hpp"
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>

namespace
{
    struct CliOptions
    {
        std::optional<std::filesystem::path> RunDir;
        std::optional<int32_t> FrameIndex;
        std::optional<std::filesystem::path> ElevBin;
        std::optional<std::filesystem::path> OceanBin;
        std::optional<std::filesystem::path> Descriptor;
        std::optional<std::string> Scene;
        std::filesystem::path OutDir;
        int32_t Order{ 6 };
        std::optional<double> S0;
        std::optional<double> YearDays;
        std::optional<double> ObliquityDeg;
        std::optional<double> Eccentricity;
        std::optional<double> RotMult;
        std::optional<double> MassEarths;
        std::optional<double> MolarMassGPerMol;
        std::optional<double> Co2Bar;
        std::optional<double> Ch4Bar;
        std::optional<double> AerosolTau;
        std::optional<double> MarineSulfateDelta;
        std::optional<double> ExtraGreenhouse;
        std::optional<double> WaterScale;
        std::optional<double> RainReach;
        std::optional<double> LandRecycling;
        double RecycleElevKm{ 4.5 };
        std::optional<double> StormTrackScale;
        std::optional<double> GreenhouseA;
        std::optional<double> LandAlbedo;
        std::optional<double> StarTemperatureK;
        std::optional<int32_t> BiomeK;
        std::optional<double> BiomeGamma;
        std::optional<std::string> TileMode;
        std::optional<std::string> TileCenter;
        double TileSizeKm{ 768.0 };
        int32_t TileGrid{ 256 };
        std::optional<std::string> Spin;
        std::string Fidelity{ "standard" };
        bool TidalLock{ false };
        bool IceCold{ false };
        bool DryD{ false };
        bool VerboseSolver{ false };
        bool VerifyCpu{ false };
        std::string Backend{ "gpu" };
        std::string Validation{ "none" };
        std::string GpuCycle{ "v" };
    };

    struct FieldParity
    {
        double Corr;
        double MaxDiff;
        double MeanDiff;
    };

    void PrintCliError(const foundation::cli::CliResult& result, const foundation::cli::CommandLine& cmd);
    [[nodiscard]] FieldParity ComputeFieldParity(std::span<const float> ref, std::span<const float> test) noexcept;
    [[nodiscard]] bool VerifyCpuVsGpuParity(const planet::climate::ClimateStateM3& cpu_state,
                                            const planet::climate::ClimateStateM3& gpu_state);
    [[nodiscard]] bool ExtractTopLevelJsonObject(std::string_view json_text,
                                                 std::string_view key,
                                                 std::string_view& out_object) noexcept;
    [[nodiscard]] bool TryLoadRecordedPlanetFromRunDir(const std::filesystem::path& run_dir,
                                                       planet::PlanetDescriptor& out_descriptor,
                                                       std::string& out_error);
}

int main(int argc, char** argv)
{
    CliOptions opts{};
    foundation::cli::CommandLine cmd(std::span<char* const>{ argv, static_cast<size_t>(argc) });
    foundation::cli::FlagSet flags("PlanetClimate");

    flags
        .Value("run", opts.RunDir, "dir", "Continuum sphere capture directory.")
        .Value("frame", opts.FrameIndex, foundation::cli::ValueRange<int32_t>{ 0, 1'000'000 }, "N",
               "Zero-based raw frame index.")
        .Value("elev-bin", opts.ElevBin, "file", "Raw float32 elev_km file.")
        .Value("ocean-bin", opts.OceanBin, "file", "Raw uint8 connected_ocean file.")
        .Value("descriptor", opts.Descriptor, "file", "Planet descriptor JSON file.")
        .Value("scene", opts.Scene, "name", "Synthetic scene: aquaplanet or two_island.")
        .Value("out", opts.OutDir, "dir", "Output climate directory.")
        .Require("out")
        .Value("order", opts.Order, foundation::cli::ValueRange<int32_t>{ 2, 8 }, "O",
               "HEALPix order (default 6).")
        .Value("s0", opts.S0, foundation::cli::ValueRange<double>{ 100.0, 10000.0 }, "W/m2",
               "Solar constant S0 (default 1360).")
        .Value("year-days", opts.YearDays, foundation::cli::ValueRange<double>{ 0.1, 100000.0 }, "d",
               "Orbital period in Earth days (default 365.25).")
        .Value("obliquity", opts.ObliquityDeg, foundation::cli::ValueRange<double>{ 0.0, 90.0 }, "deg",
               "Axial obliquity in degrees (default 23.45).")
        .Value("ecc", opts.Eccentricity, foundation::cli::ValueRange<double>{ 0.0, 0.9 }, "e",
               "Orbital eccentricity (default 0.0).")
        .Value("rot-mult", opts.RotMult, foundation::cli::ValueRange<double>{ 0.002, 16.0 }, "m",
               "Rotation rate multiplier relative to Earth (default 1.0).")
        .Value("mass-earths", opts.MassEarths, foundation::cli::ValueRange<double>{ 0.001, 20.0 }, "M_E",
               "Planet mass in Earth masses for derived gravity (default 1.0).")
        .Value("molar-mass", opts.MolarMassGPerMol, foundation::cli::ValueRange<double>{ 2.0, 150.0 }, "g/mol",
               "Mean atmospheric molar mass in g/mol (default 28.97).")
        .Value("co2-bar", opts.Co2Bar, foundation::cli::ValueRange<double>{ 0.0, 100.0 }, "bar",
               "CO2 partial pressure in bar (default 4e-4).")
        .Value("ch4-bar", opts.Ch4Bar, foundation::cli::ValueRange<double>{ 0.0, 10.0 }, "bar",
               "CH4 partial pressure in bar (default 0).")
        .Value("aerosol-tau", opts.AerosolTau, foundation::cli::ValueRange<double>{ 0.0, 20.0 }, "tau",
               "Stratospheric aerosol optical depth (default 0).")
        .Value("marine-sulfate-delta", opts.MarineSulfateDelta, foundation::cli::ValueRange<double>{ -0.35, 0.45 }, "da",
               "Ice-free ocean cloud albedo shift for marine cloud brightening (default 0).")
        .Value("extra-greenhouse", opts.ExtraGreenhouse, foundation::cli::ValueRange<double>{ -100.0, 200.0 }, "W/m2",
               "Additional longwave greenhouse forcing in W/m2 (default 0).")
        .Value("spin", opts.Spin, "free|locked-star|locked-planet",
               "Spin state (default free; locked-planet keeps sunrise).")
        .Value("fidelity", opts.Fidelity, "fast|standard",
               "Climate solver fidelity tier (default standard).")
        .Value("water-scale", opts.WaterScale, foundation::cli::ValueRange<double>{ 0.05, 5.0 }, "s",
               "Water inventory / evaporation scale (default 1.0).")
        .Value("rain-reach", opts.RainReach, foundation::cli::ValueRange<double>{ 0.05, 20.0 }, "s",
               "Linear multiplier on continental rain reach (default 1.0).")
        .Value("land-recycling", opts.LandRecycling, foundation::cli::ValueRange<double>{ 0.0, 0.95 }, "r",
               "Max land evapotranspiration recycling fraction (default 0.65).")
        .Value("recycle-elev-km", opts.RecycleElevKm, foundation::cli::ValueRange<double>{ 0.25, 50.0 }, "km",
               "Elevation e-folding scale height for land recycling in km (default 4.5).")
        .Value("storm-track", opts.StormTrackScale, foundation::cli::ValueRange<double>{ 0.0, 5.0 }, "s",
               "Baroclinic mid-latitude storm-track strength (1.0=physical, 0.0=off).")
        .Value("greenhouse-a", opts.GreenhouseA, foundation::cli::ValueRange<double>{ 40.0, 280.0 }, "W/m2",
               "OLR intercept A in W/m2 (default 203.3). Low values are a thick greenhouse.")
        .Value("land-albedo", opts.LandAlbedo, foundation::cli::ValueRange<double>{ 0.05, 0.6 }, "a",
               "Albedo of ice-free land, clouds included (default 0.30).")
        .Value("star-temp", opts.StarTemperatureK, foundation::cli::ValueRange<double>{ 2000.0, 50000.0 }, "K",
               "Star temperature (default 5770). Ice absorbs more of the light of a red star.")
        .Value("biome-k", opts.BiomeK, foundation::cli::ValueRange<int32_t>{ 0, 5 }, "K",
               "Biome cohesion cluster count (0=disabled, 1=ES2 single-identity, 2..5=hybrid).")
        .Value("biome-gamma", opts.BiomeGamma, foundation::cli::ValueRange<double>{ 0.0, 1.0 }, "g",
               "Biome cohesion compression factor (1.0=physical, 0.15..0.35=ES2).")
        .Value("tile-mode", opts.TileMode, "mode", "Fine-tile downscale mode: lfpm or geods.")
        .Value("tile-center", opts.TileCenter, "lat,lon", "Fine-tile center coordinates in degrees.")
        .Value("tile-size-km", opts.TileSizeKm, foundation::cli::ValueRange<double>{ 64.0, 4000.0 }, "km",
               "Fine-tile interior width/height in km (default 768).")
        .Value("tile-grid", opts.TileGrid, foundation::cli::ValueRange<int32_t>{ 16, 1024 }, "N",
               "Fine-tile interior resolution (default 256).")
        .Toggle("tidal-lock", opts.TidalLock, "Enable synchronous tidal-lock insolation.")
        .Toggle("ice-cold", opts.IceCold, "Start Picard iteration from cold snowball albedo.")
        .Toggle("dry-d", opts.DryD, "Use dry North diffusivity (0.649) instead of moist D.")
        .Toggle("verbose-solver", opts.VerboseSolver, "Log per-solve iteration count, residual, and wall time.")
        .Toggle("verify-cpu", opts.VerifyCpu, "Run CPU reference alongside GPU and fail if parity breaks.")
        .Value("backend", opts.Backend, "gpu|cpu", "Linear solver backend (default gpu).")
        .Value("validation", opts.Validation, "full|none", "Vulkan validation mode (default none).")
        .Value("gpu-cycle", opts.GpuCycle, "v|w", "GPU multigrid cycle kind (default v).");

    const foundation::cli::CliResult claimRes = cmd.Claim(flags);

    if (!claimRes.Succeeded())
    {
        PrintCliError(claimRes, cmd);
        return 1;
    }

    const foundation::cli::CliResult finishRes = cmd.Finish();

    if (finishRes.Code == foundation::cli::CliCode::HelpRequested)
    {
        std::cout << cmd.Usage();
        return 0;
    }

    if (!finishRes.Succeeded())
    {
        PrintCliError(finishRes, cmd);
        return 1;
    }

    planet::climate::GenotypeParams params{};
    int32_t biomeK = 0;
    double biomeGamma = 1.0;

    if (opts.Descriptor.has_value())
    {
        const planet::DescriptorResult descRes = planet::LoadPlanetDescriptor(*opts.Descriptor);

        if (!descRes.Succeeded())
        {
            for (const planet::DescriptorIssue& issue : descRes.Issues)
            {
                std::cerr << std::format("PlanetClimate: descriptor [{}] {}: {}\n",
                                         planet::ToString(issue.Kind),
                                         issue.Field,
                                         issue.Message);
            }

            return 1;
        }

        planet::climate::ApplyDescriptorToGenotypeParams(descRes.Descriptor, params);
        biomeK = descRes.Descriptor.Art.BiomeCount;
        biomeGamma = descRes.Descriptor.Art.BiomeSpread;
    }
    else if (opts.RunDir.has_value())
    {
        planet::PlanetDescriptor recordedDesc{};
        std::string recordedErr;

        if (TryLoadRecordedPlanetFromRunDir(*opts.RunDir, recordedDesc, recordedErr))
        {
            planet::climate::ApplyDescriptorToGenotypeParams(recordedDesc, params);
            biomeK = recordedDesc.Art.BiomeCount;
            biomeGamma = recordedDesc.Art.BiomeSpread;
        }
        else if (!recordedErr.empty())
        {
            std::cerr << std::format("PlanetClimate: recorded planet descriptor in '{}': {}\n",
                                     opts.RunDir->string(),
                                     recordedErr);
            return 1;
        }
    }

    if (opts.S0.has_value())
    {
        params.S0 = *opts.S0;
    }

    if (opts.YearDays.has_value())
    {
        params.YearDays = *opts.YearDays;
    }

    if (opts.ObliquityDeg.has_value())
    {
        params.ObliquityDeg = *opts.ObliquityDeg;
    }

    if (opts.Eccentricity.has_value())
    {
        params.Eccentricity = *opts.Eccentricity;
    }

    if (opts.RotMult.has_value())
    {
        params.RotationRateRadS *= *opts.RotMult;
    }

    if (opts.MassEarths.has_value())
    {
        params.MassEarths = *opts.MassEarths;
    }

    if (opts.MolarMassGPerMol.has_value())
    {
        params.MolarMassGPerMol = *opts.MolarMassGPerMol;
    }

    if (opts.Co2Bar.has_value())
    {
        params.CO2Bar = *opts.Co2Bar;
    }

    if (opts.Ch4Bar.has_value())
    {
        params.CH4Bar = *opts.Ch4Bar;
    }

    if (opts.AerosolTau.has_value())
    {
        params.StratosphericAerosolTau = *opts.AerosolTau;
    }

    if (opts.MarineSulfateDelta.has_value())
    {
        params.MarineSulfateAlbedoDelta = *opts.MarineSulfateDelta;
    }

    if (opts.ExtraGreenhouse.has_value())
    {
        params.GreenhouseA = 203.3 - *opts.ExtraGreenhouse;
    }

    if (opts.WaterScale.has_value())
    {
        params.WaterInventoryScale = *opts.WaterScale;
    }

    if (opts.RainReach.has_value())
    {
        params.RainReachScale = *opts.RainReach;
    }

    if (opts.LandRecycling.has_value())
    {
        params.LandRecyclingMax = *opts.LandRecycling;
    }

    if (opts.StormTrackScale.has_value())
    {
        params.StormTrackScale = *opts.StormTrackScale;
    }

    if (opts.GreenhouseA.has_value())
    {
        params.GreenhouseA = *opts.GreenhouseA;
    }

    if (opts.StarTemperatureK.has_value())
    {
        params.StarTemperatureK = *opts.StarTemperatureK;
    }

    if (opts.BiomeK.has_value())
    {
        biomeK = *opts.BiomeK;
    }

    if (opts.BiomeGamma.has_value())
    {
        biomeGamma = *opts.BiomeGamma;
    }

    params.RecycleScaleHeightKm = opts.RecycleElevKm;

    if (opts.LandAlbedo.has_value())
    {
        params.LandAlbedo = *opts.LandAlbedo;
        params.UseCustomLandAlbedo = true;
    }

    params.IceStartCold = opts.IceCold;
    params.UseMoistD = !opts.DryD;

    if (opts.Spin.has_value())
    {
        if (*opts.Spin == "free")
        {
            params.Spin = opts.TidalLock
                ? planet::climate::SpinMode::LockedToStar
                : planet::climate::SpinMode::Free;
            params.TidalLock = opts.TidalLock;
        }
        else if (*opts.Spin == "locked-star")
        {
            params.Spin = planet::climate::SpinMode::LockedToStar;
            params.TidalLock = true;
        }
        else if (*opts.Spin == "locked-planet")
        {
            params.Spin = planet::climate::SpinMode::LockedToPlanet;
            params.TidalLock = false;
        }
        else
        {
            std::cerr << std::format(
                "PlanetClimate: invalid --spin '{}' (expected free, locked-star, or locked-planet)\n",
                *opts.Spin);
            return 1;
        }
    }
    else if (opts.TidalLock)
    {
        params.Spin = planet::climate::SpinMode::LockedToStar;
        params.TidalLock = true;
    }

    if (opts.Fidelity == "fast")
    {
        params.Fidelity = planet::climate::FidelityTier::Fast;
    }
    else if (opts.Fidelity == "standard")
    {
        params.Fidelity = planet::climate::FidelityTier::Standard;
    }
    else if (opts.Fidelity == "deep")
    {
        std::cerr << "PlanetClimate: --fidelity=deep multi-year backend is not implemented yet\n";
        return 1;
    }
    else
    {
        std::cerr << std::format("PlanetClimate: invalid --fidelity '{}' (expected fast or standard)\n",
                                 opts.Fidelity);
        return 1;
    }

    const uint32_t order = static_cast<uint32_t>(opts.Order);
    const auto tStart = std::chrono::steady_clock::now();

    planet::climate::ClimateResult<planet::climate::SphereMeshFV> meshRes =
        planet::climate::BuildSphereMeshFV(order, params.RadiusKm);

    if (!meshRes.has_value())
    {
        std::cerr << std::format("PlanetClimate: mesh build failed ({})\n",
                                 planet::climate::ToString(meshRes.error()));
        return 1;
    }

    const planet::climate::SphereMeshFV& mesh = *meshRes;
    planet::climate::ClimateMask mask{};

    if (opts.RunDir.has_value())
    {
        const int32_t frameIdx = opts.FrameIndex.value_or(0);
        planet::climate::ClimateResult<planet::climate::ClimateMask> maskRes =
            planet::climate::LoadMaskFromContinuumFrame(*opts.RunDir, frameIdx, order);

        if (!maskRes.has_value())
        {
            std::cerr << std::format("PlanetClimate: failed to load continuum frame ({})\n",
                                     planet::climate::ToString(maskRes.error()));
            return 1;
        }

        mask = std::move(*maskRes);
    }
    else if (opts.ElevBin.has_value() && opts.OceanBin.has_value())
    {
        planet::climate::ClimateResult<planet::climate::ClimateMask> maskRes =
            planet::climate::LoadMaskFromRawFiles(*opts.ElevBin, *opts.OceanBin, order);

        if (!maskRes.has_value())
        {
            std::cerr << std::format("PlanetClimate: failed to load raw mask files ({})\n",
                                     planet::climate::ToString(maskRes.error()));
            return 1;
        }

        mask = std::move(*maskRes);
    }
    else if (opts.Scene.has_value() && *opts.Scene == "two_island")
    {
        mask = planet::climate::BuildTwoIslandMask(mesh);
    }
    else
    {
        mask = planet::climate::BuildAquaplanetMask(mesh);
    }

    planet::climate::SolverParams solverParams{};
    solverParams.RelativeTolerance = 1e-6;
    solverParams.MaxIterations = 120;
    solverParams.VerboseStats = opts.VerboseSolver;

    const bool useGpu = (opts.Backend == "gpu");
    const bool useCpu = (opts.Backend == "cpu");

    if (!useGpu && !useCpu)
    {
        std::cerr << std::format("PlanetClimate: invalid --backend '{}' (expected gpu or cpu)\n", opts.Backend);
        return 1;
    }

    const bool valFull = (opts.Validation == "full");
    const bool valNone = (opts.Validation == "none");

    if (!valFull && !valNone)
    {
        std::cerr << std::format("PlanetClimate: invalid --validation '{}' (expected full or none)\n",
                                 opts.Validation);
        return 1;
    }

    const bool cycleW = (opts.GpuCycle == "w");
    const bool cycleV = (opts.GpuCycle == "v");

    if (!cycleW && !cycleV)
    {
        std::cerr << std::format("PlanetClimate: invalid --gpu-cycle '{}' (expected v or w)\n", opts.GpuCycle);
        return 1;
    }

    planet::climate::ClimateResult<planet::climate::ClimateStateM3> stateRes =
        std::unexpected(planet::climate::ClimateError::Invalid);
    std::optional<planet::climate::ClimateStateM3> cpuRefState;

    if (useGpu && opts.VerifyCpu)
    {
        planet::climate::ClimateResult<planet::climate::ClimateStateM3> cpuRes =
            planet::climate::SolveGlobalClimateM3(mesh, mask, params, solverParams);

        if (!cpuRes.has_value())
        {
            std::cerr << std::format("PlanetClimate: CPU reference solve failed ({})\n",
                                     planet::climate::ToString(cpuRes.error()));
            return 1;
        }

        cpuRefState = std::move(*cpuRes);
    }

    if (useGpu)
    {
        planet::climate::gpu::ClimateGpuContext gpuCtx{};
        const planet::climate::gpu::ClimateGpuContextConfig gpuCfg
        {
            .Order = order,
            .PreSweeps = solverParams.PreSmoothSweeps,
            .PostSweeps = solverParams.PostSmoothSweeps,
            .CycleKind = cycleW ? planet::solver::GpuCycleKind::WCycle : planet::solver::GpuCycleKind::VCycle,
            .WCycleStartLevel = 1,
            .Validation = valFull ? planet::climate::gpu::ClimateGpuValidation::Full
                                  : planet::climate::gpu::ClimateGpuValidation::None,
            .CommandLineArgs = std::span<char* const>{ argv, static_cast<size_t>(argc) },
        };

        if (!gpuCtx.Initialize(gpuCfg))
        {
            std::cerr << "PlanetClimate: GPU context initialization failed\n";
            return 1;
        }

        planet::climate::gpu::ClimateGpuRunner gpuRunner(gpuCtx);
        stateRes = gpuRunner.SolveGlobalClimateM3OnGpu(mesh, mask, params, solverParams);

        if (!stateRes.has_value())
        {
            std::cerr << std::format("PlanetClimate: GPU climate solve failed ({})\n",
                                     planet::climate::ToString(stateRes.error()));
            return 1;
        }

        if (cpuRefState.has_value() && !VerifyCpuVsGpuParity(*cpuRefState, *stateRes))
        {
            return 1;
        }
    }
    else
    {
        stateRes = planet::climate::SolveGlobalClimateM3(mesh, mask, params, solverParams);

        if (!stateRes.has_value())
        {
            std::cerr << std::format("PlanetClimate: solve failed ({})\n",
                                     planet::climate::ToString(stateRes.error()));
            return 1;
        }
    }

    const planet::climate::ClimateError writeErr =
        planet::climate::WriteClimateStateM3(opts.OutDir, mesh, mask, params, *stateRes);

    if (writeErr != planet::climate::ClimateError::Success)
    {
        std::cerr << std::format("PlanetClimate: write failed ({})\n",
                                 planet::climate::ToString(writeErr));
        return 1;
    }

    planet::climate::BiomeCohesionParams bcParams{};
    bcParams.ClusterCount = biomeK;
    bcParams.CohesionGamma = biomeGamma;
    planet::climate::ClimateResult<planet::climate::BiomeCohesionState> bcRes =
        planet::climate::ComputeBiomeCohesion(mesh, mask, *stateRes, bcParams);

    if (!bcRes.has_value())
    {
        std::cerr << std::format("PlanetClimate: biome cohesion failed ({})\n",
                                 planet::climate::ToString(bcRes.error()));
        return 1;
    }

    const planet::climate::ClimateError bcWriteErr =
        planet::climate::WriteBiomeCohesionState(opts.OutDir, bcParams, *bcRes);

    if (bcWriteErr != planet::climate::ClimateError::Success)
    {
        std::cerr << std::format("PlanetClimate: biome write failed ({})\n",
                                 planet::climate::ToString(bcWriteErr));
        return 1;
    }

    if (opts.TileMode.has_value() && opts.TileCenter.has_value())
    {
        double centerLat = 0.0;
        double centerLon = 0.0;
        const std::string& centerStr = *opts.TileCenter;
        const size_t commaPos = centerStr.find(',');

        if (commaPos == std::string::npos)
        {
            std::cerr << "PlanetClimate: --tile-center must be lat,lon\n";
            return 1;
        }

        const char* p0 = centerStr.data();
        const char* pComma = centerStr.data() + commaPos;
        const char* pEnd = centerStr.data() + centerStr.size();
        const std::from_chars_result rLat = std::from_chars(p0, pComma, centerLat);
        const std::from_chars_result rLon = std::from_chars(pComma + 1, pEnd, centerLon);

        if (rLat.ec != std::errc{} || rLon.ec != std::errc{})
        {
            std::cerr << "PlanetClimate: failed to parse --tile-center\n";
            return 1;
        }

        const planet::climate::DownscaleMode tileMode = (*opts.TileMode == "geods")
            ? planet::climate::DownscaleMode::GeoDsHighPass
            : planet::climate::DownscaleMode::LfpmNative;
        const int32_t haloCells = std::max(16, opts.TileGrid / 8);

        planet::climate::ClimateResult<planet::climate::TileGridInput> gridRes =
            planet::climate::BuildGnomonicTileGrid(centerLat,
                                                   centerLon,
                                                   opts.TileSizeKm,
                                                   opts.TileGrid,
                                                   haloCells,
                                                   tileMode);

        if (!gridRes.has_value())
        {
            std::cerr << std::format("PlanetClimate: tile grid failed ({})\n",
                                     planet::climate::ToString(gridRes.error()));
            return 1;
        }

        if (opts.RunDir.has_value())
        {
            const int32_t frameIdx = opts.FrameIndex.value_or(0);
            const planet::climate::ClimateError elevErr =
                planet::climate::SampleElevFromContinuumFrame(*opts.RunDir, frameIdx, *gridRes);

            if (elevErr != planet::climate::ClimateError::Success)
            {
                std::cerr << std::format("PlanetClimate: tile elev sample failed ({})\n",
                                         planet::climate::ToString(elevErr));
                return 1;
            }
        }

        planet::climate::ClimateResult<planet::climate::TileClimateOutput> tileRes =
            planet::climate::DownscaleTileClimate(mesh, *stateRes, params, *gridRes);

        if (!tileRes.has_value())
        {
            std::cerr << std::format("PlanetClimate: tile downscale failed ({})\n",
                                     planet::climate::ToString(tileRes.error()));
            return 1;
        }

        const planet::climate::ClimateError tileWriteErr =
            planet::climate::WriteTileClimateOutput(opts.OutDir, *gridRes, *tileRes, centerLat, centerLon);

        if (tileWriteErr != planet::climate::ClimateError::Success)
        {
            std::cerr << std::format("PlanetClimate: tile write failed ({})\n",
                                     planet::climate::ToString(tileWriteErr));
            return 1;
        }

        std::cout << std::format("PlanetClimate tile ({}): {}x{} (+{} halo), {:.1f} ms\n",
                                 *opts.TileMode,
                                 tileRes->Width,
                                 tileRes->Height,
                                 haloCells,
                                 tileRes->SolveTimeMs);
    }

    const double totalMs = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - tStart).count();
    const planet::climate::ClimateStateM2& st = stateRes->Base;
    const planet::climate::MoistureState& ms = stateRes->Moisture;
    const planet::climate::NonDimNumbers& nd = st.Ledger.NonDim;
    std::cout << std::format(
        "PlanetClimate: o{} ({} cells), picard={}, D_eff={:.3f}, oht_peak={:.3f} PW, moc={:.3f} PW, "
        "Fo_mean={:.2e} W/m2, w_E_max={:.3f} m/day, P_mean={:.3f} m/yr, P_land={:.3f} m/yr, E_ocean={:.3f} m/yr, "
        "wb_err={:.4f}%, wet_land={:.3f}, m2={:.1f} ms, m3={:.1f} ms, total={:.1f} ms -> {}\n",
        st.Order,
        st.CellCount,
        st.PicardIterations,
        st.EffectiveDiffusivityD,
        st.Ocean.PeakMeridionalOhtPW,
        st.Ocean.MocOhtPW,
        st.Ocean.HeatFluxMeanWM2,
        st.Ocean.UpwellingMaxMDay,
        ms.PrecipMeanMYr,
        ms.PrecipLandMeanMYr,
        ms.EvapOceanMeanMYr,
        ms.WaterBalanceRelErr * 100.0,
        ms.WetShareLandMean,
        st.SolveTimeMs,
        ms.SolveTimeMs,
        totalMs,
        opts.OutDir.string());
    std::cout << std::format(
        "PlanetClimate ledger: fidelity={}, spin={}, torque={:.3e} N/m2, heat_imb={:.3f} W/m2, "
        "wb_err={:.4f}%, Rt={:.3e}, Sc={:.2f}, G={:.3e}, Lambda={:.3f}, k={:.3f}, "
        "twave/trad={:.3e}, trad/Porb={:.3e}\n",
        planet::climate::ToString(params.Fidelity),
        planet::climate::ToString(params.Spin),
        st.Ledger.NetTorque,
        st.Ledger.HeatImbalanceWM2,
        st.Ledger.WaterBalanceRelErr * 100.0,
        nd.ThermalRossbyRt,
        nd.SupercriticalitySc,
        nd.ShallowWaterG,
        nd.WtgLambda,
        nd.RossbyWavenumberK,
        nd.WaveToRadRatio,
        nd.RadToOrbRatio);
    return 0;
}

namespace
{
    void PrintCliError(const foundation::cli::CliResult& result, const foundation::cli::CommandLine& cmd)
    {
        if (result.Flag.empty())
        {
            std::cerr << std::format("PlanetClimate: {} ({})\n\n",
                                     result.Detail,
                                     foundation::cli::ToString(result.Code));
        }
        else
        {
            std::cerr << std::format("PlanetClimate: {}: {} ({})\n\n",
                                     result.Flag,
                                     result.Detail,
                                     foundation::cli::ToString(result.Code));
        }

        std::cerr << cmd.Usage();
    }

    FieldParity ComputeFieldParity(std::span<const float> ref, std::span<const float> test) noexcept
    {
        const size_t n = std::min(ref.size(), test.size());

        if (n == 0u)
        {
            return FieldParity{ 1.0, 0.0, 0.0 };
        }

        double sumRef = 0.0;
        double sumTest = 0.0;
        double sumAbsDiff = 0.0;
        double maxDiff = 0.0;

        for (size_t i = 0u; i < n; ++i)
        {
            const double r = static_cast<double>(ref[i]);
            const double t = static_cast<double>(test[i]);
            const double diff = std::abs(r - t);
            sumRef += r;
            sumTest += t;
            sumAbsDiff += diff;
            maxDiff = std::max(maxDiff, diff);
        }

        const double meanRef = sumRef / static_cast<double>(n);
        const double meanTest = sumTest / static_cast<double>(n);
        const double meanDiff = sumAbsDiff / static_cast<double>(n);
        double num = 0.0;
        double denRef = 0.0;
        double denTest = 0.0;

        for (size_t i = 0u; i < n; ++i)
        {
            const double dr = static_cast<double>(ref[i]) - meanRef;
            const double dt = static_cast<double>(test[i]) - meanTest;
            num += dr * dt;
            denRef += dr * dr;
            denTest += dt * dt;
        }

        const double denom = std::sqrt(denRef * denTest);
        const double corr = (maxDiff < 1.0e-4)
            ? 1.0
            : ((denom > 0.0) ? (num / denom) : 0.0);
        return FieldParity{ corr, maxDiff, meanDiff };
    }

    bool VerifyCpuVsGpuParity(const planet::climate::ClimateStateM3& cpu_state,
                              const planet::climate::ClimateStateM3& gpu_state)
    {
        const FieldParity tempParity = ComputeFieldParity(cpu_state.Base.TempMeanC, gpu_state.Base.TempMeanC);
        const FieldParity precipParity = ComputeFieldParity(cpu_state.Moisture.PrecipAnnualMYr,
                                                            gpu_state.Moisture.PrecipAnnualMYr);
        const FieldParity deepParity = ComputeFieldParity(cpu_state.Base.Ocean.DeepTempC,
                                                          gpu_state.Base.Ocean.DeepTempC);
        const FieldParity upwellParity = ComputeFieldParity(cpu_state.Base.Ocean.UpwellingMS,
                                                            gpu_state.Base.Ocean.UpwellingMS);
        const FieldParity heatFluxParity = ComputeFieldParity(cpu_state.Base.Ocean.OceanHeatFluxWM2,
                                                              gpu_state.Base.Ocean.OceanHeatFluxWM2);
        const FieldParity iceParity = ComputeFieldParity(cpu_state.Base.SeaIceFrac, gpu_state.Base.SeaIceFrac);
        const FieldParity cloudParity = ComputeFieldParity(cpu_state.Base.CloudFracMean,
                                                           gpu_state.Base.CloudFracMean);
        const FieldParity olrParity = ComputeFieldParity(cpu_state.Base.OlrMeanWM2,
                                                         gpu_state.Base.OlrMeanWM2);

        std::cout << std::format(
            "PlanetClimate --verify-cpu: "
            "T(corr={:.7f}, max={:.4e} K, mean={:.4e} K), "
            "P(corr={:.7f}, max={:.4e} m/yr, mean={:.4e} m/yr), "
            "Td(corr={:.7f}, max={:.4e} K), "
            "W(corr={:.7f}, max={:.4e} m/day), "
            "Fo(corr={:.7f}, max={:.4e} W/m2), "
            "ice(corr={:.7f}, max={:.4e}), "
            "cloud(corr={:.7f}, max={:.4e}), "
            "olr(corr={:.7f}, max={:.4e} W/m2), "
            "wb_err(cpu={:.4f}%, gpu={:.4f}%)\n",
            tempParity.Corr,
            tempParity.MaxDiff,
            tempParity.MeanDiff,
            precipParity.Corr,
            precipParity.MaxDiff,
            precipParity.MeanDiff,
            deepParity.Corr,
            deepParity.MaxDiff,
            upwellParity.Corr,
            upwellParity.MaxDiff * 86400.0,
            heatFluxParity.Corr,
            heatFluxParity.MaxDiff,
            iceParity.Corr,
            iceParity.MaxDiff,
            cloudParity.Corr,
            cloudParity.MaxDiff,
            olrParity.Corr,
            olrParity.MaxDiff,
            cpu_state.Moisture.WaterBalanceRelErr * 100.0,
            gpu_state.Moisture.WaterBalanceRelErr * 100.0);

        const bool ok = tempParity.Corr >= 0.9999
            && precipParity.Corr >= 0.9999
            && deepParity.Corr >= 0.9999
            && upwellParity.Corr >= 0.9999
            && heatFluxParity.Corr >= 0.9999
            && iceParity.Corr >= 0.9999
            && cloudParity.Corr >= 0.9999
            && olrParity.Corr >= 0.9999
            && tempParity.MeanDiff < 0.03
            && tempParity.MaxDiff < 0.1
            && precipParity.MeanDiff < 1e-3
            && gpu_state.Moisture.WaterBalanceRelErr < 0.001
            && std::abs(cpu_state.Moisture.WaterBalanceRelErr - gpu_state.Moisture.WaterBalanceRelErr) < 0.0002;

        if (!ok)
        {
            std::cerr << "PlanetClimate --verify-cpu: FAILED parity threshold\n";
        }

        return ok;
    }

    bool ExtractTopLevelJsonObject(std::string_view json_text,
                                   std::string_view key,
                                   std::string_view& out_object) noexcept
    {
        const size_t n = json_text.size();
        int32_t braceDepth = 0;
        bool inString = false;
        bool escaped = false;
        size_t i = 0u;

        while (i < n)
        {
            const char c = json_text[i];

            if (inString)
            {
                if (escaped)
                {
                    escaped = false;
                }
                else if (c == '\\')
                {
                    escaped = true;
                }
                else if (c == '"')
                {
                    inString = false;
                }

                ++i;
                continue;
            }

            if (c == '{')
            {
                ++braceDepth;
                ++i;
                continue;
            }

            if (c == '}')
            {
                --braceDepth;
                ++i;
                continue;
            }

            if (c == '"')
            {
                const size_t keyStart = i + 1u;
                size_t keyEnd = keyStart;
                bool keyEscaped = false;

                while (keyEnd < n)
                {
                    const char kc = json_text[keyEnd];

                    if (keyEscaped)
                    {
                        keyEscaped = false;
                    }
                    else if (kc == '\\')
                    {
                        keyEscaped = true;
                    }
                    else if (kc == '"')
                    {
                        break;
                    }

                    ++keyEnd;
                }

                if (keyEnd >= n)
                {
                    return false;
                }

                const std::string_view foundKey = json_text.substr(keyStart, keyEnd - keyStart);
                i = keyEnd + 1u;

                if (braceDepth == 1 && foundKey == key)
                {
                    while (i < n && (json_text[i] == ' ' || json_text[i] == '\t' || json_text[i] == '\r'
                                     || json_text[i] == '\n'))
                    {
                        ++i;
                    }

                    if (i >= n || json_text[i] != ':')
                    {
                        return false;
                    }

                    ++i;

                    while (i < n && (json_text[i] == ' ' || json_text[i] == '\t' || json_text[i] == '\r'
                                     || json_text[i] == '\n'))
                    {
                        ++i;
                    }

                    if (i >= n || json_text[i] != '{')
                    {
                        return false;
                    }

                    const size_t objStart = i;
                    int32_t objDepth = 0;
                    bool objStr = false;
                    bool objEsc = false;

                    while (i < n)
                    {
                        const char oc = json_text[i];

                        if (objStr)
                        {
                            if (objEsc)
                            {
                                objEsc = false;
                            }
                            else if (oc == '\\')
                            {
                                objEsc = true;
                            }
                            else if (oc == '"')
                            {
                                objStr = false;
                            }
                        }
                        else if (oc == '"')
                        {
                            objStr = true;
                        }
                        else if (oc == '{')
                        {
                            ++objDepth;
                        }
                        else if (oc == '}')
                        {
                            --objDepth;

                            if (objDepth == 0)
                            {
                                out_object = json_text.substr(objStart, (i - objStart) + 1u);
                                return true;
                            }
                        }

                        ++i;
                    }

                    return false;
                }

                continue;
            }

            ++i;
        }

        return false;
    }

    bool TryLoadRecordedPlanetFromRunDir(const std::filesystem::path& run_dir,
                                         planet::PlanetDescriptor& out_descriptor,
                                         std::string& out_error)
    {
        const std::filesystem::path rawFramesPath = run_dir / "raw_frames.json";

        if (!std::filesystem::exists(rawFramesPath))
        {
            return false;
        }

        std::ifstream file(rawFramesPath, std::ios::binary);

        if (!file.is_open())
        {
            return false;
        }

        std::ostringstream buffer;
        buffer << file.rdbuf();
        const std::string text = buffer.str();
        std::string_view planetObj;

        if (!ExtractTopLevelJsonObject(text, "planet", planetObj))
        {
            return false;
        }

        const planet::DescriptorResult res = planet::ParsePlanetDescriptor(planetObj);

        if (!res.Succeeded())
        {
            if (!res.Issues.empty())
            {
                const planet::DescriptorIssue& issue = res.Issues.front();
                out_error = std::format("[{}] {}: {}",
                                        planet::ToString(issue.Kind),
                                        issue.Field,
                                        issue.Message);
            }
            else
            {
                out_error = "failed to parse recorded planet descriptor";
            }

            return false;
        }

        out_descriptor = res.Descriptor;
        return true;
    }
}
