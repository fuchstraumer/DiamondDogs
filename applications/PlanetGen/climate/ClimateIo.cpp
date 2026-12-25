#include "ClimateIo.hpp"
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

    const size_t n = static_cast<size_t>(mesh.CellCount);
    std::vector<float> oceanF32(n);
    std::vector<float> wEMDay(n);

    const math::FloatVector8 secondsPerDay = math::FloatVector8::Replicate(86400.0f);

    // a sphere has 12 cells or more: the last group overlaps the one before it
    for (size_t next = 0; next < n; next += 8u)
    {
        const size_t i = std::min(next, n - 8u);
        const math::IntVector8 ocean = math::IntVector8::LoadBytes(&mask.ConnectedOcean[i]);
        math::FloatVector8::FromInt(ocean).Store(&oceanF32[i]);
        (math::FloatVector8::Load(&state.Ocean.UpwellingMS[i]) * secondsPerDay).Store(&wEMDay[i]);
    }

    const auto checkWrite = [](ClimateError err) -> bool
    {
        return err == ClimateError::Success;
    };

    if (!checkWrite(WriteBinaryFloat32(out_dir / "elev_km.f32", mask.ElevKm))
        || !checkWrite(WriteBinaryFloat32(out_dir / "connected_ocean.f32", oceanF32))
        || !checkWrite(WriteBinaryFloat32(out_dir / "temp_mean_c.f32", state.TempMeanC))
        || !checkWrite(WriteBinaryFloat32(out_dir / "temp_sea_level_c.f32", state.TempSeaLevelC))
        || !checkWrite(WriteBinaryFloat32(out_dir / "temp_amp_c.f32", state.TempAmpC))
        || !checkWrite(WriteBinaryFloat32(out_dir / "temp_jan_c.f32",
                                          std::span<const float>(state.TempMonthlyC.data(), n)))
        || !checkWrite(WriteBinaryFloat32(out_dir / "temp_jul_c.f32",
                                          std::span<const float>(state.TempMonthlyC.data() + 6u * n, n)))
        || !checkWrite(WriteBinaryFloat32(out_dir / "temp_monthly_c.f32", state.TempMonthlyC))
        || !checkWrite(WriteBinaryFloat32(out_dir / "sea_ice_frac.f32", state.SeaIceFrac))
        || !checkWrite(WriteBinaryFloat32(out_dir / "cloud_frac_mean.f32", state.CloudFracMean))
        || !checkWrite(WriteBinaryFloat32(out_dir / "olr_mean_w_m2.f32", state.OlrMeanWM2))
        || !checkWrite(WriteBinaryFloat32(out_dir / "deep_temp_c.f32", state.Ocean.DeepTempC))
        || !checkWrite(WriteBinaryFloat32(out_dir / "ocean_heat_flux_w_m2.f32", state.Ocean.OceanHeatFluxWM2))
        || !checkWrite(WriteBinaryFloat32(out_dir / "upwelling_m_day.f32", wEMDay))
        || !checkWrite(WriteBinaryFloat32(out_dir / "wind_jan_east_ms.f32",
                                          std::span<const float>(state.Winds.WindEast.data(), n)))
        || !checkWrite(WriteBinaryFloat32(out_dir / "wind_jan_north_ms.f32",
                                          std::span<const float>(state.Winds.WindNorth.data(), n)))
        || !checkWrite(WriteBinaryFloat32(out_dir / "wind_jul_east_ms.f32",
                                          std::span<const float>(state.Winds.WindEast.data() + 6u * n, n)))
        || !checkWrite(WriteBinaryFloat32(out_dir / "wind_jul_north_ms.f32",
                                          std::span<const float>(state.Winds.WindNorth.data() + 6u * n, n)))
        || !checkWrite(WriteBinaryFloat32(out_dir / "wind_annual_east_ms.f32", state.Winds.AnnualWindEast))
        || !checkWrite(WriteBinaryFloat32(out_dir / "wind_annual_north_ms.f32", state.Winds.AnnualWindNorth))
        || !checkWrite(WriteBinaryFloat32(out_dir / "itcz_jan_deg.f32",
                                          std::span<const float>(state.Winds.ItczLatDeg.data(), n)))
        || !checkWrite(WriteBinaryFloat32(out_dir / "itcz_jul_deg.f32",
                                          std::span<const float>(state.Winds.ItczLatDeg.data() + 6u * n, n))))
    {
        return ClimateError::InvalidArguments;
    }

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
        "  \"order\": {},\n"
        "  \"cell_count\": {},\n"
        "  \"dx_km\": {:.3f},\n"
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
        "    \"storm_track_scale\": {:.3f}\n"
        "  }}\n"
        "}}\n",
        state.Order,
        state.CellCount,
        state.DxKm,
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
        params.StormTrackScale);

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
    const ClimateError baseErr = WriteClimateStateM2(out_dir, mesh, mask, params, state.Base);

    if (baseErr != ClimateError::Success)
    {
        return baseErr;
    }

    const MoistureState& ms = state.Moisture;

    if (WriteBinaryFloat32(out_dir / "precip_annual_m_yr.f32", ms.PrecipAnnualMYr) != ClimateError::Success
        || WriteBinaryFloat32(out_dir / "precip_monthly_m_yr.f32",
                              ms.PrecipMonthlyMYr) != ClimateError::Success
        || WriteBinaryFloat32(out_dir / "evap_annual_m_yr.f32", ms.EvapAnnualMYr) != ClimateError::Success
        || WriteBinaryFloat32(out_dir / "pet_annual_m_yr.f32", ms.PetAnnualMYr) != ClimateError::Success
        || WriteBinaryFloat32(out_dir / "flood_rain_share.f32", ms.FloodRainShare) != ClimateError::Success
        || WriteBinaryFloat32(out_dir / "seasonality_index.f32", ms.SeasonalityIndex) != ClimateError::Success
        || WriteBinaryFloat32(out_dir / "aridity_index.f32", ms.AridityIndex) != ClimateError::Success
        || WriteBinaryFloat32(out_dir / "flux_vapour_monthly_m2s.f32", ms.VapourFluxMonthlyM2S)
            != ClimateError::Success
        || WriteBinaryFloat32(out_dir / "flux_cloud_monthly_m2s.f32", ms.CloudFluxMonthlyM2S)
            != ClimateError::Success)
    {
        return ClimateError::InvalidArguments;
    }

    const size_t n = static_cast<size_t>(mesh.CellCount);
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
        "  \"order\": {},\n"
        "  \"cell_count\": {},\n"
        "  \"dx_km\": {:.3f},\n"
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
        "    \"storm_track_scale\": {:.3f}\n"
        "  }}\n"
        "}}\n",
        state.Base.Order,
        state.Base.CellCount,
        state.Base.DxKm,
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
        params.StormTrackScale);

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
}
}
