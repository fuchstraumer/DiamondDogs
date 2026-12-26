#include "ClimateIo.hpp"
#include "ClimateArchive.hpp"
#include "ClimateConstants.hpp"
#include "PatchTransforms.hpp"
#include "geo/Healpix.hpp"
#include "math/MathWide.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <fstream>
#include <limits>
#include <numbers>
#include <vector>

namespace planet::climate
{
namespace
{
    struct ClimateSummaryStats
    {
        double TMean{ 0.0 };
        double TMin{ 0.0 };
        double TMax{ 0.0 };
        double IceMean{ 0.0 };
        double CloudMean{ 0.0 };
        double OlrMean{ 0.0 };
    };

    ClimateError WriteBinaryFloat32(const std::filesystem::path& path, std::span<const float> data);
    ClimateResult<std::vector<float>> ReadBinaryFloat32(const std::filesystem::path& path,
                                                        size_t expected_count);
    ClimateResult<std::vector<uint8_t>> ReadBinaryUint8(const std::filesystem::path& path,
                                                        size_t expected_count);
    double BareRockAlbedoForFamily(std::string_view family_name) noexcept;
    ClimateSummaryStats ComputeClimateSummaryStats(const ClimateStateM2& state, size_t cell_count) noexcept;
    void ComputeSeaLevelMonthlyTemp(std::span<const float> temp_monthly_c,
                                    std::span<const float> elev_km,
                                    float lapse_rate_k_per_km,
                                    size_t cell_count,
                                    std::span<float> out_temp_sl_monthly_c) noexcept;
    void ComputeAnnualRainSnowSplit(std::span<const float> temp_monthly_c,
                                    std::span<const float> precip_monthly_m_yr,
                                    size_t cell_count,
                                    std::span<float> out_rain_m_yr,
                                    std::span<float> out_snow_m_yr) noexcept;
    ClimateError WriteClimateArchivePclm(const std::filesystem::path& archive_path,
                                         const SphereMeshFV& mesh,
                                         const ClimateMask& mask,
                                         const GenotypeParams& params,
                                         const ClimateStateM2& base_state,
                                         const MoistureState* moisture_state);
}

ClimateResult<ClimateMask> LoadMaskFromContinuumFrame(const std::filesystem::path& run_dir,
                                                      int32_t frame_index,
                                                      uint32_t target_order)
{
    planet::patch::PatchResult<planet::patch::ContinuumFrameData> frameRes =
        planet::patch::LoadContinuumFrame(run_dir, frame_index, -1.0);

    if (!frameRes.has_value())
    {
        return std::unexpected(ClimateError::InvalidArguments);
    }

    planet::patch::ContinuumFrameData& frame = *frameRes;

    if (frame.ConnectedOcean.size() != static_cast<size_t>(frame.CellCount))
    {
        const planet::patch::ConnectedOceanStats floodStats =
            planet::patch::FloodConnectedOceanSphere(frame.Order,
                                                     frame.ThicknessKm,
                                                     frame.ElevationAboveSeaKm,
                                                     -1.0f,
                                                     frame.ConnectedOcean);
        (void)floodStats;
    }

    if (frame.Order < target_order)
    {
        return std::unexpected(ClimateError::InvalidDimensions);
    }

    const uint32_t orderDiff = frame.Order - target_order;
    const size_t groupSize = size_t{ 1 } << (2u * orderDiff);
    const size_t dstCount = static_cast<size_t>(geo::HealpixPixelCount(target_order));

    ClimateMask mask{};
    mask.ElevKm.resize(dstCount, 0.0f);
    mask.ConnectedOcean.resize(dstCount, 0u);
    mask.FloodedLake.assign(dstCount, 0u);

    const bool hasRockFamilies = (frame.RockFamilyCount > 0)
        && (frame.RockFamilyNames.size() == static_cast<size_t>(frame.RockFamilyCount))
        && (frame.RockFamilyWeights.size()
            == static_cast<size_t>(frame.CellCount) * static_cast<size_t>(frame.RockFamilyCount));
    std::vector<double> familyAlbedos;

    if (hasRockFamilies)
    {
        familyAlbedos.resize(static_cast<size_t>(frame.RockFamilyCount));

        for (int32_t r = 0; r < frame.RockFamilyCount; ++r)
        {
            familyAlbedos[static_cast<size_t>(r)] = BareRockAlbedoForFamily(frame.RockFamilyNames[static_cast<size_t>(r)]);
        }

        mask.BareLandAlbedo.resize(dstCount, 0.24f);
    }

    for (size_t c = 0; c < dstCount; ++c)
    {
        double elevSum = 0.0;
        double rockAlbSum = 0.0;
        double rockWeightSum = 0.0;
        size_t oceanSum = 0u;
        const size_t base = c * groupSize;

        for (size_t k = 0; k < groupSize; ++k)
        {
            const size_t srcCell = base + k;
            elevSum += static_cast<double>(frame.ElevationAboveSeaKm[srcCell]);
            oceanSum += (frame.ConnectedOcean[srcCell] != 0u) ? 1u : 0u;

            if (hasRockFamilies)
            {
                const size_t wBase = srcCell * static_cast<size_t>(frame.RockFamilyCount);

                for (int32_t r = 0; r < frame.RockFamilyCount; ++r)
                {
                    const double w = std::max(static_cast<double>(frame.RockFamilyWeights[wBase + static_cast<size_t>(r)]), 0.0);
                    rockAlbSum += w * familyAlbedos[static_cast<size_t>(r)];
                    rockWeightSum += w;
                }
            }
        }

        mask.ElevKm[c] = static_cast<float>(elevSum / static_cast<double>(groupSize));
        mask.ConnectedOcean[c] = (oceanSum * 2u >= groupSize) ? 1u : 0u;

        if (hasRockFamilies)
        {
            const double avgAlb = (rockWeightSum > 1.0e-6) ? (rockAlbSum / rockWeightSum) : 0.24;
            mask.BareLandAlbedo[c] = static_cast<float>(std::clamp(avgAlb, 0.08, 0.70));
        }
    }

    return mask;
}

ClimateResult<ClimateMask> LoadMaskFromRawFiles(const std::filesystem::path& elev_path,
                                                const std::filesystem::path& ocean_path,
                                                uint32_t target_order)
{
    const size_t count = static_cast<size_t>(geo::HealpixPixelCount(target_order));
    ClimateResult<std::vector<float>> elevRes = ReadBinaryFloat32(elev_path, count);

    if (!elevRes.has_value())
    {
        return std::unexpected(elevRes.error());
    }

    ClimateResult<std::vector<uint8_t>> oceanRes = ReadBinaryUint8(ocean_path, count);

    if (!oceanRes.has_value())
    {
        return std::unexpected(oceanRes.error());
    }

    ClimateMask mask{};
    mask.ElevKm = std::move(*elevRes);
    mask.ConnectedOcean = std::move(*oceanRes);
    mask.FloodedLake.assign(count, 0u);
    return mask;
}

ClimateMask BuildAquaplanetMask(const SphereMeshFV& mesh)
{
    const size_t n = static_cast<size_t>(mesh.CellCount);
    ClimateMask mask{};
    mask.ElevKm.assign(n, -2.0f);
    mask.ConnectedOcean.assign(n, 1u);
    mask.FloodedLake.assign(n, 0u);
    return mask;
}

ClimateMask BuildTwoIslandMask(const SphereMeshFV& mesh)
{
    const size_t n = static_cast<size_t>(mesh.CellCount);
    ClimateMask mask = BuildAquaplanetMask(mesh);
    constexpr double k_RadToDeg = 180.0 / std::numbers::pi;

    for (size_t i = 0; i < n; ++i)
    {
        const double lat = std::asin(std::clamp(static_cast<double>(mesh.SinLat[i]), -1.0, 1.0)) * k_RadToDeg;
        const double lon = std::atan2(static_cast<double>(mesh.DirY[i]),
                                      static_cast<double>(mesh.DirX[i])) * k_RadToDeg;

        // Large western continent + two smaller islands separated by a meridional channel.
        const bool mainContinent = (lat > -40.0 && lat < 45.0 && lon > -150.0 && lon < -110.0);
        const bool island1 = (lat > 10.0 && lat < 28.0 && lon > -10.0 && lon < 12.0);
        const bool island2 = (lat > 10.0 && lat < 28.0 && lon > 26.0 && lon < 48.0);

        if (mainContinent || island1 || island2)
        {
            mask.ElevKm[i] = 1.0f;
            mask.ConnectedOcean[i] = 0u;
        }
    }

    return mask;
}

ClimateError WriteClimateStateM2(const std::filesystem::path& out_dir,
                                 const SphereMeshFV& mesh,
                                 const ClimateMask& mask,
                                 const GenotypeParams& params,
                                 const ClimateStateM2& state)
{
    std::error_code ec;
    std::filesystem::create_directories(out_dir, ec);

    if (ec)
    {
        return ClimateError::InvalidArguments;
    }

    const ClimateError archErr = WriteClimateArchivePclm(out_dir / "climate.pclm",
                                                         mesh,
                                                         mask,
                                                         params,
                                                         state,
                                                         nullptr);

    if (archErr != ClimateError::Success)
    {
        return archErr;
    }

    const size_t n = static_cast<size_t>(mesh.CellCount);
    const ClimateConstants pc = MakeClimateConstants(params);
    const ClimateSummaryStats stats = ComputeClimateSummaryStats(state, n);

    const std::string json = std::format(
        "{{\n"
        "  \"archive\": \"climate.pclm\",\n"
        "  \"order\": {},\n"
        "  \"cell_count\": {},\n"
        "  \"dx_km\": {:.3f},\n"
        "  \"lapse_rate_k_per_km\": {:.4f},\n"
        "  \"solve_ms\": {:.2f},\n"
        "  \"picard_iters\": {},\n"
        "  \"effective_diffusivity_d\": {:.4f},\n"
        "  \"bond_albedo\": {:.5f},\n"
        "  \"cloud_frac_mean\": {:.5f},\n"
        "  \"olr_mean_w_m2\": {:.3f},\n"
        "  \"ice_frac_mean\": {:.5f},\n"
        "  \"t_mean_c\": {:.3f},\n"
        "  \"t_min_c\": {:.3f},\n"
        "  \"t_max_c\": {:.3f},\n"
        "  \"oht_peak_pw\": {:.4f},\n"
        "  \"oht_moc_pw\": {:.4f},\n"
        "  \"ocean_heat_mean_w_m2\": {:.6e},\n"
        "  \"w_e_max_m_day\": {:.4f},\n"
        "  \"hadley_width_deg\": {:.2f},\n"
        "  \"band_count\": {},\n"
        "  \"genotype\": {{\n"
        "    \"s0\": {:.2f},\n"
        "    \"obliquity_deg\": {:.2f},\n"
        "    \"eccentricity\": {:.4f},\n"
        "    \"rotation_rate_rad_s\": {:.6e},\n"
        "    \"tidal_lock\": {},\n"
        "    \"ice_start_cold\": {},\n"
        "    \"use_moist_d\": {},\n"
        "    \"storm_track_scale\": {:.3f},\n"
        "    \"hadley_wind_scale\": {:.3f}\n"
        "  }}\n"
        "}}\n",
        state.Order,
        state.CellCount,
        state.DxKm,
        pc.LapseRateKPerKm,
        state.SolveTimeMs,
        state.PicardIterations,
        state.EffectiveDiffusivityD,
        state.BondAlbedo,
        stats.CloudMean,
        stats.OlrMean,
        stats.IceMean,
        stats.TMean,
        stats.TMin,
        stats.TMax,
        state.Ocean.PeakMeridionalOhtPW,
        state.Ocean.MocOhtPW,
        state.Ocean.HeatFluxMeanWM2,
        state.Ocean.UpwellingMaxMDay,
        state.Winds.HadleyWidthDeg,
        state.Winds.BandCount,
        params.S0,
        params.ObliquityDeg,
        params.Eccentricity,
        params.RotationRateRadS,
        params.TidalLock ? "true" : "false",
        params.IceStartCold ? "true" : "false",
        params.UseMoistD ? "true" : "false",
        params.StormTrackScale,
        params.HadleyWindScale);

    std::ofstream ofs(out_dir / "climate_meta.json", std::ios::binary | std::ios::trunc);

    if (!ofs.is_open())
    {
        return ClimateError::InvalidArguments;
    }

    ofs.write(json.data(), static_cast<std::streamsize>(json.size()));
    return ofs.good() ? ClimateError::Success : ClimateError::InvalidArguments;
}

ClimateError WriteClimateStateM3(const std::filesystem::path& out_dir,
                                 const SphereMeshFV& mesh,
                                 const ClimateMask& mask,
                                 const GenotypeParams& params,
                                 const ClimateStateM3& state)
{
    std::error_code ec;
    std::filesystem::create_directories(out_dir, ec);

    if (ec)
    {
        return ClimateError::InvalidArguments;
    }

    const MoistureState& ms = state.Moisture;
    const ClimateError archErr = WriteClimateArchivePclm(out_dir / "climate.pclm",
                                                         mesh,
                                                         mask,
                                                         params,
                                                         state.Base,
                                                         &ms);

    if (archErr != ClimateError::Success)
    {
        return archErr;
    }

    const size_t n = static_cast<size_t>(mesh.CellCount);
    const ClimateConstants pc = MakeClimateConstants(params);
    const ClimateSummaryStats stats = ComputeClimateSummaryStats(state.Base, n);

    const std::string json = std::format(
        "{{\n"
        "  \"archive\": \"climate.pclm\",\n"
        "  \"order\": {},\n"
        "  \"cell_count\": {},\n"
        "  \"dx_km\": {:.3f},\n"
        "  \"lapse_rate_k_per_km\": {:.4f},\n"
        "  \"solve_ms\": {:.2f},\n"
        "  \"moisture_solve_ms\": {:.2f},\n"
        "  \"moisture_max_rel_res\": {:.3e},\n"
        "  \"picard_iters\": {},\n"
        "  \"effective_diffusivity_d\": {:.4f},\n"
        "  \"bond_albedo\": {:.5f},\n"
        "  \"cloud_frac_mean\": {:.5f},\n"
        "  \"olr_mean_w_m2\": {:.3f},\n"
        "  \"ice_frac_mean\": {:.5f},\n"
        "  \"t_mean_c\": {:.3f},\n"
        "  \"t_min_c\": {:.3f},\n"
        "  \"t_max_c\": {:.3f},\n"
        "  \"oht_peak_pw\": {:.4f},\n"
        "  \"oht_moc_pw\": {:.4f},\n"
        "  \"ocean_heat_mean_w_m2\": {:.6e},\n"
        "  \"w_e_max_m_day\": {:.4f},\n"
        "  \"hadley_width_deg\": {:.2f},\n"
        "  \"band_count\": {},\n"
        "  \"precip_mean_m_yr\": {:.4f},\n"
        "  \"precip_land_mean_m_yr\": {:.4f},\n"
        "  \"evap_ocean_mean_m_yr\": {:.4f},\n"
        "  \"water_balance_rel_err\": {:.6f},\n"
        "  \"wet_share_land_mean\": {:.4f},\n"
        "  \"genotype\": {{\n"
        "    \"s0\": {:.2f},\n"
        "    \"greenhouse_a\": {:.2f},\n"
        "    \"water_inventory_scale\": {:.3f},\n"
        "    \"obliquity_deg\": {:.2f},\n"
        "    \"eccentricity\": {:.4f},\n"
        "    \"rotation_rate_rad_s\": {:.6e},\n"
        "    \"tidal_lock\": {},\n"
        "    \"ice_start_cold\": {},\n"
        "    \"use_moist_d\": {},\n"
        "    \"storm_track_scale\": {:.3f},\n"
        "    \"hadley_wind_scale\": {:.3f}\n"
        "  }}\n"
        "}}\n",
        state.Base.Order,
        state.Base.CellCount,
        state.Base.DxKm,
        pc.LapseRateKPerKm,
        state.Base.SolveTimeMs,
        ms.SolveTimeMs,
        ms.MaxRelResidual,
        state.Base.PicardIterations,
        state.Base.EffectiveDiffusivityD,
        state.Base.BondAlbedo,
        stats.CloudMean,
        stats.OlrMean,
        stats.IceMean,
        stats.TMean,
        stats.TMin,
        stats.TMax,
        state.Base.Ocean.PeakMeridionalOhtPW,
        state.Base.Ocean.MocOhtPW,
        state.Base.Ocean.HeatFluxMeanWM2,
        state.Base.Ocean.UpwellingMaxMDay,
        state.Base.Winds.HadleyWidthDeg,
        state.Base.Winds.BandCount,
        ms.PrecipMeanMYr,
        ms.PrecipLandMeanMYr,
        ms.EvapOceanMeanMYr,
        ms.WaterBalanceRelErr,
        ms.WetShareLandMean,
        params.S0,
        params.GreenhouseA,
        params.WaterInventoryScale,
        params.ObliquityDeg,
        params.Eccentricity,
        params.RotationRateRadS,
        params.TidalLock ? "true" : "false",
        params.IceStartCold ? "true" : "false",
        params.UseMoistD ? "true" : "false",
        params.StormTrackScale,
        params.HadleyWindScale);

    std::ofstream ofs(out_dir / "climate_meta.json", std::ios::binary | std::ios::trunc);

    if (!ofs.is_open())
    {
        return ClimateError::InvalidArguments;
    }

    ofs.write(json.data(), static_cast<std::streamsize>(json.size()));
    return ofs.good() ? ClimateError::Success : ClimateError::InvalidArguments;
}

ClimateError WriteBiomeCohesionState(const std::filesystem::path& out_dir,
                                     const BiomeCohesionParams& params,
                                     const BiomeCohesionState& state)
{
    std::error_code ec;
    std::filesystem::create_directories(out_dir, ec);

    if (ec)
    {
        return ClimateError::InvalidArguments;
    }

    const size_t n = state.TempEffC.size();
    std::vector<float> clusterF32(n);
    std::vector<float> coldCoastF32(n);
    std::vector<float> playaF32(n);

    // a sphere has 12 cells or more: the last group overlaps the one before it
    for (size_t next = 0; next < n; next += 8u)
    {
        const size_t i = std::min(next, n - 8u);
        math::FloatVector8::FromInt(math::IntVector8::Load(&state.ClusterId[i])).Store(&clusterF32[i]);
        const math::IntVector8 coldCoast = math::IntVector8::LoadBytes(&state.ColdCoastFlag[i]);
        const math::IntVector8 playa = math::IntVector8::LoadBytes(&state.PlayaFlag[i]);
        math::FloatVector8::FromInt(coldCoast).Store(&coldCoastF32[i]);
        math::FloatVector8::FromInt(playa).Store(&playaF32[i]);
    }

    if (WriteBinaryFloat32(out_dir / "temp_eff_c.f32", state.TempEffC) != ClimateError::Success
        || WriteBinaryFloat32(out_dir / "precip_eff_m_yr.f32", state.PrecipEffMYr) != ClimateError::Success
        || WriteBinaryFloat32(out_dir / "aridity_eff.f32", state.AridityEff) != ClimateError::Success
        || WriteBinaryFloat32(out_dir / "biome_cluster_id.f32", clusterF32) != ClimateError::Success
        || WriteBinaryFloat32(out_dir / "cold_coast_flag.f32", coldCoastF32) != ClimateError::Success
        || WriteBinaryFloat32(out_dir / "playa_flag.f32", playaF32) != ClimateError::Success
        || WriteBinaryFloat32(out_dir / "rain_anomaly_log.f32",
                              state.RainAnomalyLog) != ClimateError::Success)
    {
        return ClimateError::InvalidArguments;
    }

    const std::string json = std::format(
        "{{\n"
        "  \"cluster_count\": {},\n"
        "  \"cohesion_gamma\": {:.4f},\n"
        "  \"softmax_sigma\": {:.4f},\n"
        "  \"water_budget_rel_err\": {:.8f}\n"
        "}}\n",
        params.ClusterCount,
        params.CohesionGamma,
        params.SoftmaxSigma,
        state.WaterBudgetRelErr);

    std::ofstream ofs(out_dir / "biome_meta.json", std::ios::binary | std::ios::trunc);

    if (!ofs.is_open())
    {
        return ClimateError::InvalidArguments;
    }

    ofs.write(json.data(), static_cast<std::streamsize>(json.size()));
    return ofs.good() ? ClimateError::Success : ClimateError::InvalidArguments;
}

ClimateError WriteTileClimateOutput(const std::filesystem::path& out_dir,
                                    const TileGridInput& input,
                                    const TileClimateOutput& output,
                                    double center_lat_deg,
                                    double center_lon_deg)
{
    std::error_code ec;
    std::filesystem::create_directories(out_dir, ec);

    if (ec)
    {
        return ClimateError::InvalidArguments;
    }

    const int32_t w = output.Width;
    const int32_t h = output.Height;
    const int32_t halo = input.HaloCells;
    const int32_t padW = w + 2 * halo;
    std::vector<float> interiorElevM(static_cast<size_t>(w) * static_cast<size_t>(h), 0.0f);

    for (int32_t iy = 0; iy < h; ++iy)
    {
        for (int32_t ix = 0; ix < w; ++ix)
        {
            const size_t pIdx = static_cast<size_t>(iy + halo) * static_cast<size_t>(padW)
                + static_cast<size_t>(ix + halo);
            const size_t iIdx = static_cast<size_t>(iy) * static_cast<size_t>(w)
                + static_cast<size_t>(ix);
            interiorElevM[iIdx] = input.ElevM[pIdx];
        }
    }

    if (WriteBinaryFloat32(out_dir / "tile_elev_m.f32", interiorElevM) != ClimateError::Success
        || WriteBinaryFloat32(out_dir / "tile_precip_m_yr.f32",
                              output.PrecipAnnualMYr) != ClimateError::Success
        || WriteBinaryFloat32(out_dir / "tile_precip_coarse_m_yr.f32", output.PrecipCoarseMYr)
            != ClimateError::Success
        || WriteBinaryFloat32(out_dir / "tile_temp_c.f32", output.TempMeanC) != ClimateError::Success
        || WriteBinaryFloat32(out_dir / "tile_temp_sl_c.f32", output.TempSeaLevelC) != ClimateError::Success
        || WriteBinaryFloat32(out_dir / "tile_flood_share.f32",
                              output.FloodRainShare) != ClimateError::Success
        || WriteBinaryFloat32(out_dir / "tile_rain_anomaly.f32",
                              output.RainAnomalyLog) != ClimateError::Success
        || WriteBinaryFloat32(out_dir / "tile_precip_seasonal_m_yr.f32", output.SeasonalPrecipMYr)
            != ClimateError::Success)
    {
        return ClimateError::InvalidArguments;
    }

    double floodShareSum = 0.0;

    for (float fs : output.FloodRainShare)
    {
        floodShareSum += static_cast<double>(fs);
    }

    const double floodShareMean = output.FloodRainShare.empty()
        ? 0.25
        : (floodShareSum / static_cast<double>(output.FloodRainShare.size()));

    const std::string modeStr = (input.Mode == DownscaleMode::GeoDsHighPass) ? "geods" : "lfpm";
    const std::string json = std::format(
        "{{\n"
        "  \"width\": {},\n"
        "  \"height\": {},\n"
        "  \"halo_cells\": {},\n"
        "  \"dx_m\": {:.2f},\n"
        "  \"center_lat_deg\": {:.3f},\n"
        "  \"center_lon_deg\": {:.3f},\n"
        "  \"mode\": \"{}\",\n"
        "  \"flood_share_mean\": {:.4f},\n"
        "  \"solve_ms\": {:.2f}\n"
        "}}\n",
        output.Width,
        output.Height,
        input.HaloCells,
        input.DxM,
        center_lat_deg,
        center_lon_deg,
        modeStr,
        floodShareMean,
        output.SolveTimeMs);

    std::ofstream ofs(out_dir / "tile_meta.json", std::ios::binary | std::ios::trunc);

    if (!ofs.is_open())
    {
        return ClimateError::InvalidArguments;
    }

    ofs.write(json.data(), static_cast<std::streamsize>(json.size()));
    return ofs.good() ? ClimateError::Success : ClimateError::InvalidArguments;
}

namespace
{
    ClimateError WriteBinaryFloat32(const std::filesystem::path& path, std::span<const float> data)
    {
        std::ofstream ofs(path, std::ios::binary | std::ios::trunc);

        if (!ofs.is_open())
        {
            return ClimateError::InvalidArguments;
        }

        const auto bytes = static_cast<std::streamsize>(data.size() * sizeof(float));
        ofs.write(reinterpret_cast<const char*>(data.data()), bytes);
        return ofs.good() ? ClimateError::Success : ClimateError::InvalidArguments;
    }

    ClimateResult<std::vector<float>> ReadBinaryFloat32(const std::filesystem::path& path,
                                                        size_t expected_count)
    {
        std::ifstream ifs(path, std::ios::binary);

        if (!ifs.is_open())
        {
            return std::unexpected(ClimateError::InvalidArguments);
        }

        std::vector<float> buf(expected_count);
        const auto bytes = static_cast<std::streamsize>(expected_count * sizeof(float));
        ifs.read(reinterpret_cast<char*>(buf.data()), bytes);

        if (ifs.gcount() != bytes)
        {
            return std::unexpected(ClimateError::InvalidDimensions);
        }

        return buf;
    }

    ClimateResult<std::vector<uint8_t>> ReadBinaryUint8(const std::filesystem::path& path,
                                                        size_t expected_count)
    {
        std::ifstream ifs(path, std::ios::binary);

        if (!ifs.is_open())
        {
            return std::unexpected(ClimateError::InvalidArguments);
        }

        std::vector<uint8_t> buf(expected_count);
        const auto bytes = static_cast<std::streamsize>(expected_count);
        ifs.read(reinterpret_cast<char*>(buf.data()), bytes);

        if (ifs.gcount() != bytes)
        {
            return std::unexpected(ClimateError::InvalidDimensions);
        }

        return buf;
    }

    double BareRockAlbedoForFamily(std::string_view family_name) noexcept
    {
        if (family_name == "mafic_volcanic")
        {
            return 0.12;
        }

        if (family_name == "felsic_volcanic")
        {
            return 0.24;
        }

        if (family_name == "granitic")
        {
            return 0.26;
        }

        if (family_name == "sandstone")
        {
            return 0.33;
        }

        if (family_name == "shale_slate")
        {
            return 0.18;
        }

        if (family_name == "limestone")
        {
            return 0.35;
        }

        if (family_name == "metamorphic")
        {
            return 0.22;
        }

        if (family_name == "impact_breccia")
        {
            return 0.25;
        }

        if (family_name == "regolith")
        {
            return 0.28;
        }

        if (family_name == "ice_rich")
        {
            return 0.55;
        }

        return 0.24;
    }

    ClimateSummaryStats ComputeClimateSummaryStats(const ClimateStateM2& state, size_t cell_count) noexcept
    {
        ClimateSummaryStats stats{};

        if (cell_count == 0u)
        {
            return stats;
        }

        double tSum = 0.0;
        double tMin = std::numeric_limits<double>::infinity();
        double tMax = -std::numeric_limits<double>::infinity();
        double iceSum = 0.0;
        double cloudSum = 0.0;
        double olrSum = 0.0;
        const bool hasCloud = (state.CloudFracMean.size() == cell_count);
        const bool hasOlr = (state.OlrMeanWM2.size() == cell_count);

        for (size_t i = 0u; i < cell_count; ++i)
        {
            const double tVal = static_cast<double>(state.TempMeanC[i]);
            tSum += tVal;
            tMin = std::min(tMin, tVal);
            tMax = std::max(tMax, tVal);
            iceSum += static_cast<double>(state.SeaIceFrac[i]);
        }

        if (hasCloud)
        {
            for (size_t i = 0u; i < cell_count; ++i)
            {
                cloudSum += static_cast<double>(state.CloudFracMean[i]);
            }
        }

        if (hasOlr)
        {
            for (size_t i = 0u; i < cell_count; ++i)
            {
                olrSum += static_cast<double>(state.OlrMeanWM2[i]);
            }
        }

        const double invN = 1.0 / static_cast<double>(cell_count);
        stats.TMean = tSum * invN;
        stats.TMin = tMin;
        stats.TMax = tMax;
        stats.IceMean = iceSum * invN;
        stats.CloudMean = cloudSum * invN;
        stats.OlrMean = olrSum * invN;
        return stats;
    }

    void ComputeSeaLevelMonthlyTemp(std::span<const float> temp_monthly_c,
                                    std::span<const float> elev_km,
                                    float lapse_rate_k_per_km,
                                    size_t cell_count,
                                    std::span<float> out_temp_sl_monthly_c) noexcept
    {
        const math::FloatVector8 vZero = math::FloatVector8::Zero();
        const math::FloatVector8 vLapse = math::FloatVector8::Replicate(lapse_rate_k_per_km);

        for (size_t next = 0u; next < cell_count; next += 8u)
        {
            const size_t i = std::min(next, cell_count - 8u);
            const math::FloatVector8 lapseOffset = math::FloatVector8::Load(elev_km.data() + i).Max(vZero) * vLapse;

            for (size_t m = 0u; m < 12u; ++m)
            {
                const size_t idx = m * cell_count + i;
                const math::FloatVector8 tSurf = math::FloatVector8::Load(temp_monthly_c.data() + idx);
                (tSurf + lapseOffset).Store(out_temp_sl_monthly_c.data() + idx);
            }
        }
    }

    void ComputeAnnualRainSnowSplit(std::span<const float> temp_monthly_c,
                                    std::span<const float> precip_monthly_m_yr,
                                    size_t cell_count,
                                    std::span<float> out_rain_m_yr,
                                    std::span<float> out_snow_m_yr) noexcept
    {
        const math::FloatVector8 vZero = math::FloatVector8::Zero();
        const math::FloatVector8 vOne = math::FloatVector8::Replicate(1.0f);
        const math::FloatVector8 vTwo = math::FloatVector8::Replicate(2.0f);
        const math::FloatVector8 vThree = math::FloatVector8::Replicate(3.0f);
        const math::FloatVector8 vQuarter = math::FloatVector8::Replicate(0.25f);
        const math::FloatVector8 vInv12 = math::FloatVector8::Replicate(1.0f / 12.0f);

        // Smooth rain/snow partition across [-2 C, +2 C] so rain + snow == precip_annual identically.
        for (size_t next = 0u; next < cell_count; next += 8u)
        {
            const size_t i = std::min(next, cell_count - 8u);
            math::FloatVector8 rainAcc = vZero;
            math::FloatVector8 snowAcc = vZero;

            for (size_t m = 0u; m < 12u; ++m)
            {
                const size_t idx = m * cell_count + i;
                const math::FloatVector8 tC = math::FloatVector8::Load(temp_monthly_c.data() + idx);
                const math::FloatVector8 u = ((tC + vTwo) * vQuarter).Max(vZero).Min(vOne);
                const math::FloatVector8 rainFrac = (u * u) * (vThree - vTwo * u);
                const math::FloatVector8 pMonth = math::FloatVector8::Load(precip_monthly_m_yr.data() + idx) * vInv12;

                rainAcc = rainFrac.MultiplyAdd(pMonth, rainAcc);
                snowAcc = (vOne - rainFrac).MultiplyAdd(pMonth, snowAcc);
            }

            rainAcc.Store(out_rain_m_yr.data() + i);
            snowAcc.Store(out_snow_m_yr.data() + i);
        }
    }

    ClimateError WriteClimateArchivePclm(const std::filesystem::path& archive_path,
                                         const SphereMeshFV& mesh,
                                         const ClimateMask& mask,
                                         const GenotypeParams& params,
                                         const ClimateStateM2& base_state,
                                         const MoistureState* moisture_state)
    {
        constexpr int32_t k_BaseChannelCount = 23;
        constexpr int32_t k_TotalChannelCount = 39;
        static constexpr std::array<PclmChannelSpec, static_cast<size_t>(k_TotalChannelCount)> k_AllSpecs
        {
            PclmChannelSpec{ "elev_km", 1u, PclmElementType::Float32 },
            PclmChannelSpec{ "connected_ocean", 1u, PclmElementType::Uint8 },
            PclmChannelSpec{ "temp_mean_c", 1u, PclmElementType::Float32 },
            PclmChannelSpec{ "temp_sea_level_c", 1u, PclmElementType::Float32 },
            PclmChannelSpec{ "temp_amp_c", 1u, PclmElementType::Float32 },
            PclmChannelSpec{ "temp_monthly_c", 12u, PclmElementType::Float32 },
            PclmChannelSpec{ "temp_sea_level_monthly_c", 12u, PclmElementType::Float32 },
            PclmChannelSpec{ "sea_ice_frac", 1u, PclmElementType::Float32 },
            PclmChannelSpec{ "cloud_frac_mean", 1u, PclmElementType::Float32 },
            PclmChannelSpec{ "olr_mean_w_m2", 1u, PclmElementType::Float32 },
            PclmChannelSpec{ "deep_temp_c", 1u, PclmElementType::Float32 },
            PclmChannelSpec{ "ocean_heat_flux_w_m2", 1u, PclmElementType::Float32 },
            PclmChannelSpec{ "upwelling_m_day", 1u, PclmElementType::Float32 },
            PclmChannelSpec{ "wind_jan_east_ms", 1u, PclmElementType::Float32 },
            PclmChannelSpec{ "wind_jan_north_ms", 1u, PclmElementType::Float32 },
            PclmChannelSpec{ "wind_jul_east_ms", 1u, PclmElementType::Float32 },
            PclmChannelSpec{ "wind_jul_north_ms", 1u, PclmElementType::Float32 },
            PclmChannelSpec{ "wind_annual_east_ms", 1u, PclmElementType::Float32 },
            PclmChannelSpec{ "wind_annual_north_ms", 1u, PclmElementType::Float32 },
            PclmChannelSpec{ "itcz_jan_deg", 1u, PclmElementType::Float32 },
            PclmChannelSpec{ "itcz_jul_deg", 1u, PclmElementType::Float32 },
            PclmChannelSpec{ "wind_monthly_east_ms", 12u, PclmElementType::Float32 },
            PclmChannelSpec{ "wind_monthly_north_ms", 12u, PclmElementType::Float32 },
            PclmChannelSpec{ "precip_annual_m_yr", 1u, PclmElementType::Float32 },
            PclmChannelSpec{ "precip_monthly_m_yr", 12u, PclmElementType::Float32 },
            PclmChannelSpec{ "rain_annual_m_yr", 1u, PclmElementType::Float32 },
            PclmChannelSpec{ "snow_annual_m_yr", 1u, PclmElementType::Float32 },
            PclmChannelSpec{ "evap_annual_m_yr", 1u, PclmElementType::Float32 },
            PclmChannelSpec{ "pet_annual_m_yr", 1u, PclmElementType::Float32 },
            PclmChannelSpec{ "flood_rain_share", 1u, PclmElementType::Float32 },
            PclmChannelSpec{ "seasonality_index", 1u, PclmElementType::Float32 },
            PclmChannelSpec{ "aridity_index", 1u, PclmElementType::Float32 },
            PclmChannelSpec{ "flux_vapour_monthly_m2s", 12u, PclmElementType::Float32 },
            PclmChannelSpec{ "flux_cloud_monthly_m2s", 12u, PclmElementType::Float32 },
            PclmChannelSpec{ "storm_track_monthly", 12u, PclmElementType::Float32 },
            PclmChannelSpec{ "convective_index_monthly", 12u, PclmElementType::Float32 },
            PclmChannelSpec{ "cloud_low_monthly", 12u, PclmElementType::Float32 },
            PclmChannelSpec{ "cloud_mid_monthly", 12u, PclmElementType::Float32 },
            PclmChannelSpec{ "cloud_high_monthly", 12u, PclmElementType::Float32 },
        };

        const size_t n = static_cast<size_t>(mesh.CellCount);
        const ClimateConstants pc = MakeClimateConstants(params);
        const size_t specCount = (moisture_state != nullptr)
            ? static_cast<size_t>(k_TotalChannelCount)
            : static_cast<size_t>(k_BaseChannelCount);

        std::expected<ClimateArchiveWriter, PclmError> writerRes = ClimateArchiveWriter::Create(
            archive_path,
            mesh.Order,
            static_cast<uint32_t>(mesh.CellCount),
            12u,
            std::span<const PclmChannelSpec>{ k_AllSpecs.data(), specCount });

        if (!writerRes.has_value())
        {
            return ClimateError::InvalidArguments;
        }

        ClimateArchiveWriter& writer = *writerRes;
        const auto ok = [](PclmError err) -> bool
        {
            return err == PclmError::Success;
        };

        const bool baseOk = ok(writer.WriteFloatChannel(0, mask.ElevKm))
            && ok(writer.WriteUint8Channel(1, mask.ConnectedOcean))
            && ok(writer.WriteFloatChannel(2, base_state.TempMeanC))
            && ok(writer.WriteFloatChannel(3, base_state.TempSeaLevelC))
            && ok(writer.WriteFloatChannel(4, base_state.TempAmpC))
            && ok(writer.WriteFloatChannel(5, base_state.TempMonthlyC))
            && ok(writer.WriteFloatChannel(7, base_state.SeaIceFrac))
            && ok(writer.WriteFloatChannel(8, base_state.CloudFracMean))
            && ok(writer.WriteFloatChannel(9, base_state.OlrMeanWM2))
            && ok(writer.WriteFloatChannel(10, base_state.Ocean.DeepTempC))
            && ok(writer.WriteFloatChannel(11, base_state.Ocean.OceanHeatFluxWM2))
            && ok(writer.WriteFloatChannel(13, std::span<const float>(base_state.Winds.WindEast.data(), n)))
            && ok(writer.WriteFloatChannel(14, std::span<const float>(base_state.Winds.WindNorth.data(), n)))
            && ok(writer.WriteFloatChannel(15, std::span<const float>(base_state.Winds.WindEast.data() + 6u * n, n)))
            && ok(writer.WriteFloatChannel(16, std::span<const float>(base_state.Winds.WindNorth.data() + 6u * n, n)))
            && ok(writer.WriteFloatChannel(17, base_state.Winds.AnnualWindEast))
            && ok(writer.WriteFloatChannel(18, base_state.Winds.AnnualWindNorth))
            && ok(writer.WriteFloatChannel(19, std::span<const float>(base_state.Winds.ItczLatDeg.data(), n)))
            && ok(writer.WriteFloatChannel(20, std::span<const float>(base_state.Winds.ItczLatDeg.data() + 6u * n, n)))
            && ok(writer.WriteFloatChannel(21, base_state.Winds.WindEast))
            && ok(writer.WriteFloatChannel(22, base_state.Winds.WindNorth));

        if (!baseOk)
        {
            return ClimateError::InvalidArguments;
        }

        const std::span<float> tempSlMonthlyMapped = writer.MapFloatChannel(6);
        const std::span<float> upwellingMapped = writer.MapFloatChannel(12);

        if (tempSlMonthlyMapped.size() != 12u * n || upwellingMapped.size() != n)
        {
            return ClimateError::InvalidArguments;
        }

        ComputeSeaLevelMonthlyTemp(base_state.TempMonthlyC,
                                   mask.ElevKm,
                                   static_cast<float>(pc.LapseRateKPerKm),
                                   n,
                                   tempSlMonthlyMapped);

        const math::FloatVector8 secondsPerDay = math::FloatVector8::Replicate(86400.0f);

        for (size_t next = 0u; next < n; next += 8u)
        {
            const size_t i = std::min(next, n - 8u);
            (math::FloatVector8::Load(&base_state.Ocean.UpwellingMS[i]) * secondsPerDay)
                .Store(upwellingMapped.data() + i);
        }

        if (moisture_state != nullptr)
        {
            const bool moistOk = ok(writer.WriteFloatChannel(23, moisture_state->PrecipAnnualMYr))
                && ok(writer.WriteFloatChannel(24, moisture_state->PrecipMonthlyMYr))
                && ok(writer.WriteFloatChannel(27, moisture_state->EvapAnnualMYr))
                && ok(writer.WriteFloatChannel(28, moisture_state->PetAnnualMYr))
                && ok(writer.WriteFloatChannel(29, moisture_state->FloodRainShare))
                && ok(writer.WriteFloatChannel(30, moisture_state->SeasonalityIndex))
                && ok(writer.WriteFloatChannel(31, moisture_state->AridityIndex))
                && ok(writer.WriteFloatChannel(32, moisture_state->VapourFluxMonthlyM2S))
                && ok(writer.WriteFloatChannel(33, moisture_state->CloudFluxMonthlyM2S))
                && ok(writer.WriteFloatChannel(34, moisture_state->StormTrackMonthly))
                && ok(writer.WriteFloatChannel(35, moisture_state->ConvectiveIndexMonthly))
                && ok(writer.WriteFloatChannel(36, moisture_state->CloudLowMonthly))
                && ok(writer.WriteFloatChannel(37, moisture_state->CloudMidMonthly))
                && ok(writer.WriteFloatChannel(38, moisture_state->CloudHighMonthly));

            if (!moistOk)
            {
                return ClimateError::InvalidArguments;
            }

            const std::span<float> rainMapped = writer.MapFloatChannel(25);
            const std::span<float> snowMapped = writer.MapFloatChannel(26);

            if (rainMapped.size() != n || snowMapped.size() != n)
            {
                return ClimateError::InvalidArguments;
            }

            ComputeAnnualRainSnowSplit(base_state.TempMonthlyC,
                                       moisture_state->PrecipMonthlyMYr,
                                       n,
                                       rainMapped,
                                       snowMapped);
        }

        return ok(writer.Finalize()) ? ClimateError::Success : ClimateError::InvalidArguments;
    }
}
}
