#include "ClimateIo.hpp"
#include "ClimateArchive.hpp"
#include "ClimateConstants.hpp"
#include "PatchTransforms.hpp"
#include "geo/Healpix.hpp"
#include "math/MathWide.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <fstream>
#include <numbers>
#include <vector>

namespace planet::climate
{
namespace
{
    ClimateError WriteBinaryFloat32(const std::filesystem::path& path, std::span<const float> data);
    ClimateResult<std::vector<float>> ReadBinaryFloat32(const std::filesystem::path& path,
                                                        size_t expected_count);
    ClimateResult<std::vector<uint8_t>> ReadBinaryUint8(const std::filesystem::path& path,
                                                        size_t expected_count);
    double BareRockAlbedoForFamily(std::string_view family_name) noexcept;
    void ComputeSeaLevelMonthlyTemp(std::span<const float> temp_monthly_c,
                                    std::span<const float> elev_km,
                                    float lapse_rate_k_per_km,
                                    size_t cell_count,
                                    std::vector<float>& out_temp_sl_monthly_c);
    void ComputeAnnualRainSnowSplit(std::span<const float> temp_monthly_c,
                                    std::span<const float> precip_monthly_m_yr,
                                    size_t cell_count,
                                    std::vector<float>& out_rain_m_yr,
                                    std::vector<float>& out_snow_m_yr);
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
    double tSum = 0.0;
    double iceSum = 0.0;
    double cloudSum = 0.0;
    double olrSum = 0.0;
    const auto [minT, maxT] = std::ranges::minmax_element(state.TempMeanC);

    for (size_t i = 0; i < n; ++i)
    {
        tSum += static_cast<double>(state.TempMeanC[i]);
        iceSum += static_cast<double>(state.SeaIceFrac[i]);

        if (i < state.CloudFracMean.size())
        {
            cloudSum += static_cast<double>(state.CloudFracMean[i]);
        }

        if (i < state.OlrMeanWM2.size())
        {
            olrSum += static_cast<double>(state.OlrMeanWM2[i]);
        }
    }

    const double tMean = tSum / static_cast<double>(n);
    const double iceMean = iceSum / static_cast<double>(n);
    const double cloudMean = cloudSum / static_cast<double>(n);
    const double olrMean = olrSum / static_cast<double>(n);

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
        cloudMean,
        olrMean,
        iceMean,
        tMean,
        static_cast<double>(*minT),
        static_cast<double>(*maxT),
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
    double tSum = 0.0;
    double iceSum = 0.0;
    double cloudSum = 0.0;
    double olrSum = 0.0;
    const auto [minT, maxT] = std::ranges::minmax_element(state.Base.TempMeanC);

    for (size_t i = 0; i < n; ++i)
    {
        tSum += static_cast<double>(state.Base.TempMeanC[i]);
        iceSum += static_cast<double>(state.Base.SeaIceFrac[i]);

        if (i < state.Base.CloudFracMean.size())
        {
            cloudSum += static_cast<double>(state.Base.CloudFracMean[i]);
        }

        if (i < state.Base.OlrMeanWM2.size())
        {
            olrSum += static_cast<double>(state.Base.OlrMeanWM2[i]);
        }
    }

    const double tMean = tSum / static_cast<double>(n);
    const double iceMean = iceSum / static_cast<double>(n);
    const double cloudMean = cloudSum / static_cast<double>(n);
    const double olrMean = olrSum / static_cast<double>(n);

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
        cloudMean,
        olrMean,
        iceMean,
        tMean,
        static_cast<double>(*minT),
        static_cast<double>(*maxT),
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

    void ComputeSeaLevelMonthlyTemp(std::span<const float> temp_monthly_c,
                                    std::span<const float> elev_km,
                                    float lapse_rate_k_per_km,
                                    size_t cell_count,
                                    std::vector<float>& out_temp_sl_monthly_c)
    {
        out_temp_sl_monthly_c.resize(12u * cell_count);
        const math::FloatVector8 vZero = math::FloatVector8::Zero();
        const math::FloatVector8 vLapse = math::FloatVector8::Replicate(lapse_rate_k_per_km);

        for (size_t m = 0u; m < 12u; ++m)
        {
            const size_t base = m * cell_count;

            for (size_t next = 0u; next < cell_count; next += 8u)
            {
                const size_t i = std::min(next, cell_count - 8u);
                const math::FloatVector8 tSurf = math::FloatVector8::Load(temp_monthly_c.data() + base + i);
                const math::FloatVector8 zPos = math::FloatVector8::Load(elev_km.data() + i).Max(vZero);
                zPos.MultiplyAdd(vLapse, tSurf).Store(out_temp_sl_monthly_c.data() + base + i);
            }
        }
    }

    void ComputeAnnualRainSnowSplit(std::span<const float> temp_monthly_c,
                                    std::span<const float> precip_monthly_m_yr,
                                    size_t cell_count,
                                    std::vector<float>& out_rain_m_yr,
                                    std::vector<float>& out_snow_m_yr)
    {
        out_rain_m_yr.assign(cell_count, 0.0f);
        out_snow_m_yr.assign(cell_count, 0.0f);

        const math::FloatVector8 vZero = math::FloatVector8::Zero();
        const math::FloatVector8 vOne = math::FloatVector8::Replicate(1.0f);
        const math::FloatVector8 vTwo = math::FloatVector8::Replicate(2.0f);
        const math::FloatVector8 vThree = math::FloatVector8::Replicate(3.0f);
        const math::FloatVector8 vQuarter = math::FloatVector8::Replicate(0.25f);
        const math::FloatVector8 vInv12 = math::FloatVector8::Replicate(1.0f / 12.0f);

        // Smooth rain/snow partition across [-2 C, +2 C] so rain + snow == precip_annual identically.
        for (size_t m = 0u; m < 12u; ++m)
        {
            const size_t base = m * cell_count;

            for (size_t next = 0u; next < cell_count; next += 8u)
            {
                const size_t i = std::min(next, cell_count - 8u);
                const math::FloatVector8 tC = math::FloatVector8::Load(temp_monthly_c.data() + base + i);
                const math::FloatVector8 u = ((tC + vTwo) * vQuarter).Max(vZero).Min(vOne);
                const math::FloatVector8 rainFrac = (u * u) * (vThree - vTwo * u);
                const math::FloatVector8 pMonth = math::FloatVector8::Load(precip_monthly_m_yr.data() + base + i) * vInv12;
                const math::FloatVector8 rainCur = math::FloatVector8::Load(out_rain_m_yr.data() + i);
                const math::FloatVector8 snowCur = math::FloatVector8::Load(out_snow_m_yr.data() + i);

                rainFrac.MultiplyAdd(pMonth, rainCur).Store(out_rain_m_yr.data() + i);
                (vOne - rainFrac).MultiplyAdd(pMonth, snowCur).Store(out_snow_m_yr.data() + i);
            }
        }
    }

    ClimateError WriteClimateArchivePclm(const std::filesystem::path& archive_path,
                                         const SphereMeshFV& mesh,
                                         const ClimateMask& mask,
                                         const GenotypeParams& params,
                                         const ClimateStateM2& base_state,
                                         const MoistureState* moisture_state)
    {
        const size_t n = static_cast<size_t>(mesh.CellCount);
        const ClimateConstants pc = MakeClimateConstants(params);

        std::vector<float> oceanF32(n);
        std::vector<float> wEMDay(n);
        const math::FloatVector8 secondsPerDay = math::FloatVector8::Replicate(86400.0f);

        for (size_t next = 0u; next < n; next += 8u)
        {
            const size_t i = std::min(next, n - 8u);
            const math::IntVector8 ocean = math::IntVector8::LoadBytes(&mask.ConnectedOcean[i]);
            math::FloatVector8::FromInt(ocean).Store(&oceanF32[i]);
            (math::FloatVector8::Load(&base_state.Ocean.UpwellingMS[i]) * secondsPerDay).Store(&wEMDay[i]);
        }

        std::vector<float> tempSlMonthlyC;
        ComputeSeaLevelMonthlyTemp(base_state.TempMonthlyC,
                                   mask.ElevKm,
                                   static_cast<float>(pc.LapseRateKPerKm),
                                   n,
                                   tempSlMonthlyC);

        std::vector<float> rainAnnualMYr;
        std::vector<float> snowAnnualMYr;

        if (moisture_state != nullptr)
        {
            ComputeAnnualRainSnowSplit(base_state.TempMonthlyC,
                                       moisture_state->PrecipMonthlyMYr,
                                       n,
                                       rainAnnualMYr,
                                       snowAnnualMYr);
        }

        std::vector<PclmChannelSpec> specs
        {
            { "elev_km", 1u, PclmElementType::Float32 },
            { "connected_ocean", 1u, PclmElementType::Float32 },
            { "temp_mean_c", 1u, PclmElementType::Float32 },
            { "temp_sea_level_c", 1u, PclmElementType::Float32 },
            { "temp_amp_c", 1u, PclmElementType::Float32 },
            { "temp_jan_c", 1u, PclmElementType::Float32 },
            { "temp_jul_c", 1u, PclmElementType::Float32 },
            { "temp_monthly_c", 12u, PclmElementType::Float32 },
            { "temp_sea_level_monthly_c", 12u, PclmElementType::Float32 },
            { "sea_ice_frac", 1u, PclmElementType::Float32 },
            { "cloud_frac_mean", 1u, PclmElementType::Float32 },
            { "olr_mean_w_m2", 1u, PclmElementType::Float32 },
            { "deep_temp_c", 1u, PclmElementType::Float32 },
            { "ocean_heat_flux_w_m2", 1u, PclmElementType::Float32 },
            { "upwelling_m_day", 1u, PclmElementType::Float32 },
            { "wind_jan_east_ms", 1u, PclmElementType::Float32 },
            { "wind_jan_north_ms", 1u, PclmElementType::Float32 },
            { "wind_jul_east_ms", 1u, PclmElementType::Float32 },
            { "wind_jul_north_ms", 1u, PclmElementType::Float32 },
            { "wind_annual_east_ms", 1u, PclmElementType::Float32 },
            { "wind_annual_north_ms", 1u, PclmElementType::Float32 },
            { "itcz_jan_deg", 1u, PclmElementType::Float32 },
            { "itcz_jul_deg", 1u, PclmElementType::Float32 },
        };

        if (moisture_state != nullptr)
        {
            specs.push_back({ "precip_annual_m_yr", 1u, PclmElementType::Float32 });
            specs.push_back({ "precip_monthly_m_yr", 12u, PclmElementType::Float32 });
            specs.push_back({ "rain_annual_m_yr", 1u, PclmElementType::Float32 });
            specs.push_back({ "snow_annual_m_yr", 1u, PclmElementType::Float32 });
            specs.push_back({ "evap_annual_m_yr", 1u, PclmElementType::Float32 });
            specs.push_back({ "pet_annual_m_yr", 1u, PclmElementType::Float32 });
            specs.push_back({ "flood_rain_share", 1u, PclmElementType::Float32 });
            specs.push_back({ "seasonality_index", 1u, PclmElementType::Float32 });
            specs.push_back({ "aridity_index", 1u, PclmElementType::Float32 });
            specs.push_back({ "flux_vapour_monthly_m2s", 12u, PclmElementType::Float32 });
            specs.push_back({ "flux_cloud_monthly_m2s", 12u, PclmElementType::Float32 });
        }

        std::expected<ClimateArchiveWriter, PclmError> writerRes = ClimateArchiveWriter::Create(
            archive_path,
            mesh.Order,
            static_cast<uint32_t>(mesh.CellCount),
            12u,
            specs);

        if (!writerRes.has_value())
        {
            return ClimateError::InvalidArguments;
        }

        ClimateArchiveWriter& writer = *writerRes;
        const auto ok = [](PclmError err) -> bool
        {
            return err == PclmError::Success;
        };

        const bool baseOk = ok(writer.WriteFloatChannel("elev_km", mask.ElevKm))
            && ok(writer.WriteFloatChannel("connected_ocean", oceanF32))
            && ok(writer.WriteFloatChannel("temp_mean_c", base_state.TempMeanC))
            && ok(writer.WriteFloatChannel("temp_sea_level_c", base_state.TempSeaLevelC))
            && ok(writer.WriteFloatChannel("temp_amp_c", base_state.TempAmpC))
            && ok(writer.WriteFloatChannel("temp_jan_c",
                                           std::span<const float>(base_state.TempMonthlyC.data(), n)))
            && ok(writer.WriteFloatChannel("temp_jul_c",
                                           std::span<const float>(base_state.TempMonthlyC.data() + 6u * n, n)))
            && ok(writer.WriteFloatChannel("temp_monthly_c", base_state.TempMonthlyC))
            && ok(writer.WriteFloatChannel("temp_sea_level_monthly_c", tempSlMonthlyC))
            && ok(writer.WriteFloatChannel("sea_ice_frac", base_state.SeaIceFrac))
            && ok(writer.WriteFloatChannel("cloud_frac_mean", base_state.CloudFracMean))
            && ok(writer.WriteFloatChannel("olr_mean_w_m2", base_state.OlrMeanWM2))
            && ok(writer.WriteFloatChannel("deep_temp_c", base_state.Ocean.DeepTempC))
            && ok(writer.WriteFloatChannel("ocean_heat_flux_w_m2", base_state.Ocean.OceanHeatFluxWM2))
            && ok(writer.WriteFloatChannel("upwelling_m_day", wEMDay))
            && ok(writer.WriteFloatChannel("wind_jan_east_ms",
                                           std::span<const float>(base_state.Winds.WindEast.data(), n)))
            && ok(writer.WriteFloatChannel("wind_jan_north_ms",
                                           std::span<const float>(base_state.Winds.WindNorth.data(), n)))
            && ok(writer.WriteFloatChannel("wind_jul_east_ms",
                                           std::span<const float>(base_state.Winds.WindEast.data() + 6u * n, n)))
            && ok(writer.WriteFloatChannel("wind_jul_north_ms",
                                           std::span<const float>(base_state.Winds.WindNorth.data() + 6u * n, n)))
            && ok(writer.WriteFloatChannel("wind_annual_east_ms", base_state.Winds.AnnualWindEast))
            && ok(writer.WriteFloatChannel("wind_annual_north_ms", base_state.Winds.AnnualWindNorth))
            && ok(writer.WriteFloatChannel("itcz_jan_deg",
                                           std::span<const float>(base_state.Winds.ItczLatDeg.data(), n)))
            && ok(writer.WriteFloatChannel("itcz_jul_deg",
                                           std::span<const float>(base_state.Winds.ItczLatDeg.data() + 6u * n, n)));

        if (!baseOk)
        {
            return ClimateError::InvalidArguments;
        }

        if (moisture_state != nullptr)
        {
            const bool moistOk = ok(writer.WriteFloatChannel("precip_annual_m_yr", moisture_state->PrecipAnnualMYr))
                && ok(writer.WriteFloatChannel("precip_monthly_m_yr", moisture_state->PrecipMonthlyMYr))
                && ok(writer.WriteFloatChannel("rain_annual_m_yr", rainAnnualMYr))
                && ok(writer.WriteFloatChannel("snow_annual_m_yr", snowAnnualMYr))
                && ok(writer.WriteFloatChannel("evap_annual_m_yr", moisture_state->EvapAnnualMYr))
                && ok(writer.WriteFloatChannel("pet_annual_m_yr", moisture_state->PetAnnualMYr))
                && ok(writer.WriteFloatChannel("flood_rain_share", moisture_state->FloodRainShare))
                && ok(writer.WriteFloatChannel("seasonality_index", moisture_state->SeasonalityIndex))
                && ok(writer.WriteFloatChannel("aridity_index", moisture_state->AridityIndex))
                && ok(writer.WriteFloatChannel("flux_vapour_monthly_m2s", moisture_state->VapourFluxMonthlyM2S))
                && ok(writer.WriteFloatChannel("flux_cloud_monthly_m2s", moisture_state->CloudFluxMonthlyM2S));

            if (!moistOk)
            {
                return ClimateError::InvalidArguments;
            }
        }

        return ok(writer.Finalize()) ? ClimateError::Success : ClimateError::InvalidArguments;
    }
}
}
