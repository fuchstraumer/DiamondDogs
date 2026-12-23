#include "BiomeCohesion.hpp"
#include "ClimateIo.hpp"
#include "ClimateTypes.hpp"
#include "MoistureLfpm.hpp"
#include "SphereMeshFV.hpp"
#include "TileDownscale.hpp"
#include "cli/CommandLine.hpp"
#include <charconv>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <iostream>
#include <optional>
#include <span>
#include <string>

namespace
{
struct CliOptions
{
    std::optional<std::filesystem::path> RunDir;
    std::optional<int32_t> FrameIndex;
    std::optional<std::filesystem::path> ElevBin;
    std::optional<std::filesystem::path> OceanBin;
    std::optional<std::string> Scene;
    std::filesystem::path OutDir;
    int32_t Order{ 6 };
    double S0{ 1360.0 };
    double ObliquityDeg{ 23.45 };
    double Eccentricity{ 0.0 };
    double RotMult{ 1.0 };
    double WaterScale{ 1.0 };
    double RainReach{ 1.0 };
    double LandRecycling{ 0.65 };
    double RecycleElevKm{ 4.5 };
    double StormTrackScale{ 1.0 };
    double GreenhouseA{ 203.3 };
    int32_t BiomeK{ 0 };
    double BiomeGamma{ 1.0 };
    std::optional<std::string> TileMode;
    std::optional<std::string> TileCenter;
    double TileSizeKm{ 768.0 };
    int32_t TileGrid{ 256 };
    bool TidalLock{ false };
    bool IceCold{ false };
    bool DryD{ false };
};

void PrintCliError(const foundation::cli::CliResult& result, const foundation::cli::CommandLine& cmd);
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
        .Value("scene", opts.Scene, "name", "Synthetic scene: aquaplanet or two_island.")
        .Value("out", opts.OutDir, "dir", "Output climate directory.")
        .Require("out")
        .Value("order", opts.Order, foundation::cli::ValueRange<int32_t>{ 2, 8 }, "O",
               "HEALPix order (default 6).")
        .Value("s0", opts.S0, foundation::cli::ValueRange<double>{ 100.0, 10000.0 }, "W/m2",
               "Solar constant S0 (default 1360).")
        .Value("obliquity", opts.ObliquityDeg, foundation::cli::ValueRange<double>{ 0.0, 90.0 }, "deg",
               "Axial obliquity in degrees (default 23.45).")
        .Value("ecc", opts.Eccentricity, foundation::cli::ValueRange<double>{ 0.0, 0.9 }, "e",
               "Orbital eccentricity (default 0.0).")
        .Value("rot-mult", opts.RotMult, foundation::cli::ValueRange<double>{ 0.05, 16.0 }, "m",
               "Rotation rate multiplier relative to Earth (default 1.0).")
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
        .Value("greenhouse-a", opts.GreenhouseA, foundation::cli::ValueRange<double>{ 120.0, 280.0 }, "W/m2",
               "OLR intercept A in W/m2 (default 203.3).")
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
        .Toggle("dry-d", opts.DryD, "Use dry North diffusivity (0.649) instead of moist D.");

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
    params.S0 = opts.S0;
    params.ObliquityDeg = opts.ObliquityDeg;
    params.Eccentricity = opts.Eccentricity;
    params.RotationRateRadS *= opts.RotMult;
    params.WaterInventoryScale = opts.WaterScale;
    params.RainReachScale = opts.RainReach;
    params.LandRecyclingMax = opts.LandRecycling;
    params.RecycleScaleHeightKm = opts.RecycleElevKm;
    params.StormTrackScale = opts.StormTrackScale;
    params.GreenhouseA = opts.GreenhouseA;
    params.TidalLock = opts.TidalLock;
    params.IceStartCold = opts.IceCold;
    params.UseMoistD = !opts.DryD;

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

    planet::climate::ClimateResult<planet::climate::ClimateStateM3> stateRes =
        planet::climate::SolveGlobalClimateM3(mesh, mask, params, solverParams);

    if (!stateRes.has_value())
    {
        std::cerr << std::format("PlanetClimate: solve failed ({})\n",
                                 planet::climate::ToString(stateRes.error()));
        return 1;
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
    bcParams.ClusterCount = opts.BiomeK;
    bcParams.CohesionGamma = opts.BiomeGamma;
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
    std::cout << std::format(
        "PlanetClimate: o{} ({} cells), picard={}, D_eff={:.3f}, psi_max={:.2f} Sv, "
        "w_E_max={:.3f} m/day, P_mean={:.3f} m/yr, P_land={:.3f} m/yr, E_ocean={:.3f} m/yr, "
        "wb_err={:.4f}%, wet_land={:.3f}, m2={:.1f} ms, m3={:.1f} ms, total={:.1f} ms -> {}\n",
        st.Order,
        st.CellCount,
        st.PicardIterations,
        st.EffectiveDiffusivityD,
        st.Ocean.PsiMaxAbsSv,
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
}
