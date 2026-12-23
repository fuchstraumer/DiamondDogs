#include "ErosionIo.hpp"
#include "ErosionTypes.hpp"
#include "geo/Strata.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace
{
    struct NpyArray
    {
        int32_t Height;
        int32_t Width;
        std::vector<float> Values;
    };

    // The layered cover of a plain where nothing was worn off yet. Real platforms carry 1 to 5 km.
    constexpr float k_FullCoverM = 3000.0f;

    [[nodiscard]] bool ReadFileBytes(const std::filesystem::path& path, std::vector<char>& out_bytes);
    [[nodiscard]] bool ReadNpyAsFloat(const std::filesystem::path& path, NpyArray& out_array);
    [[nodiscard]] bool ParseNumberField(std::string_view json, std::string_view key, double& out_val);
    [[nodiscard]] bool ParseUintField(std::string_view json, std::string_view key, uint32_t& out_val);
    [[nodiscard]] bool ParseBoolField(std::string_view json, std::string_view key, bool& out_val);
    [[nodiscard]] bool ParseVec2Field(std::string_view json, std::string_view key, std::array<double, 2>& out_val);
    [[nodiscard]] bool ParseStringField(std::string_view json, std::string_view key, std::string& out_val);
    [[nodiscard]] geo::RockFamily ParseRockFamily(std::string_view name) noexcept;
    [[nodiscard]] bool LoadStrataJson(const std::filesystem::path& path, geo::StrataGpuModel& out_model);
    [[nodiscard]] bool WriteNpyRaw(const std::filesystem::path& file_path,
                                   std::string_view descr,
                                   int32_t height,
                                   int32_t width,
                                   std::span<const std::byte> payload);
}

namespace planet::erosion
{
    bool LoadPatchDirectory(const std::filesystem::path& patch_dir,
                            const std::optional<std::filesystem::path>& strata_path,
                            PatchData& out_patch)
    {
        out_patch = PatchData{};
        out_patch.DxM = 1000.0;
        out_patch.OriginXM = 0.0;
        out_patch.OriginYM = 0.0;
        out_patch.SeaLevelTempC = 15.0;

        NpyArray startArr{};

        if (!ReadNpyAsFloat(patch_dir / "start_m.npy", startArr))
        {
            std::cerr << std::format("PlanetErosionPatch: failed to read {}\n", (patch_dir / "start_m.npy").string());
            return false;
        }

        out_patch.Width = startArr.Width;
        out_patch.Height = startArr.Height;
        out_patch.StartH = std::move(startArr.Values);
        const size_t cellCount = static_cast<size_t>(out_patch.Width) * static_cast<size_t>(out_patch.Height);

        // Optional metadata json (dx_m, origin_x_m, origin_y_m)
        const std::filesystem::path metaPath = patch_dir / "patch_meta.json";

        if (std::filesystem::exists(metaPath))
        {
            std::vector<char> metaBytes;

            if (ReadFileBytes(metaPath, metaBytes))
            {
                const std::string_view metaView{ metaBytes.data(), metaBytes.size() };
                double parsed = 0.0;

                if (ParseNumberField(metaView, "dx_m", parsed) && parsed > 0.0)
                {
                    out_patch.DxM = parsed;
                }

                if (ParseNumberField(metaView, "origin_x_m", parsed))
                {
                    out_patch.OriginXM = parsed;
                }

                if (ParseNumberField(metaView, "origin_y_m", parsed))
                {
                    out_patch.OriginYM = parsed;
                }

                if (ParseNumberField(metaView, "wind_x", parsed))
                {
                    out_patch.WindX = parsed;
                }

                if (ParseNumberField(metaView, "wind_y", parsed))
                {
                    out_patch.WindY = parsed;
                }

                if (ParseNumberField(metaView, "sea_level_temp_c", parsed))
                {
                    out_patch.SeaLevelTempC = parsed;
                }
            }
        }
        else if (std::filesystem::exists(patch_dir / "dx_m.npy"))
        {
            NpyArray dxArr{};

            if (ReadNpyAsFloat(patch_dir / "dx_m.npy", dxArr) && !dxArr.Values.empty())
            {
                out_patch.DxM = static_cast<double>(dxArr.Values[0]);
            }
        }

        auto loadOptionalField = [&](const char* filename, float default_val, std::vector<float>& out_vec) -> bool
        {
            const std::filesystem::path p = patch_dir / filename;

            if (!std::filesystem::exists(p))
            {
                out_vec.assign(cellCount, default_val);
                return true;
            }

            NpyArray arr{};

            if (!ReadNpyAsFloat(p, arr) || arr.Values.size() != cellCount)
            {
                std::cerr << std::format("PlanetErosionPatch: bad shape in {}\n", p.string());
                return false;
            }

            out_vec = std::move(arr.Values);
            return true;
        };

        std::vector<float> oceanFlag;

        if (!loadOptionalField("U_m_per_yr.npy", 0.0f, out_patch.UpliftRate) ||
            !loadOptionalField("K_mult.npy", 1.0f, out_patch.KMult) ||
            !loadOptionalField("precip.npy", 1.0f, out_patch.Precip) ||
            !loadOptionalField("edge_inflow_m2.npy", 0.0f, out_patch.EdgeInflow) ||
            !loadOptionalField("ocean.npy", 0.0f, oceanFlag) ||
            !loadOptionalField("fold_strike_east.npy", 1.0f, out_patch.FoldStrikeEast) ||
            !loadOptionalField("fold_strike_north.npy", 0.0f, out_patch.FoldStrikeNorth) ||
            !loadOptionalField("band_strength.npy", 0.0f, out_patch.BandStrength) ||
            !loadOptionalField("fold_wavelength_km.npy", 18.0f, out_patch.FoldWavelengthKm) ||
            !loadOptionalField("edot_per_my.npy", 0.0f, out_patch.EdotPerMy) ||
            !loadOptionalField("exhumation_km.npy", 0.0f, out_patch.ExhumationKm) ||
            !loadOptionalField("basin_fill_km.npy", 0.0f, out_patch.BasinFillKm) ||
            !loadOptionalField("volc_km.npy", 0.0f, out_patch.VolcKm) ||
            !loadOptionalField("volc_growth_km_my.npy", 0.0f, out_patch.VolcGrowthKmMy))
        {
            return false;
        }

        // Basin fill supply: where the planet filled a sinking basin (basin_fill_km), sediment arrives as fast as the
        // basement sinks, so the surface holds as on the planet. U stays the basement rate.
        out_patch.SedSupply.resize(cellCount, 0.0f);

        for (size_t i = 0u; i < cellCount; ++i)
        {
            const float fill = std::clamp((out_patch.BasinFillKm[i] - 0.2f) / 0.8f, 0.0f, 1.0f);
            const float weight = fill * fill * (3.0f - (2.0f * fill));
            out_patch.SedSupply[i] = std::max(-out_patch.UpliftRate[i], 0.0f) * weight;
        }

        out_patch.OceanBase.resize(cellCount);
        out_patch.SeafloorH.resize(cellCount, 0.0f);
        out_patch.InitialSediment.assign(cellCount, 0.0f);
        out_patch.InitialWear.assign(cellCount, 0.0f);
        out_patch.InitialIce.assign(cellCount, 0.0f);
        out_patch.InitialRise.assign(cellCount, 0.0f);
        out_patch.CoverM.resize(cellCount, 0.0f);

        // The planet's own wear took the cover first.
        for (size_t i = 0u; i < cellCount; ++i)
        {
            out_patch.CoverM[i] = std::max(k_FullCoverM - (1000.0f * out_patch.ExhumationKm[i]), 0.0f);
        }

        out_patch.CoarseRefH.resize(cellCount, 0.0f);

        for (size_t i = 0u; i < cellCount; ++i)
        {
            if (oceanFlag[i] > 0.5f)
            {
                out_patch.SeafloorH[i] = out_patch.StartH[i];
                out_patch.OceanBase[i] = 0.0f;
                out_patch.StartH[i] = 0.0f;
                out_patch.CoarseRefH[i] = 0.0f;
            }
            else
            {
                out_patch.OceanBase[i] = k_LandSentinel;
                out_patch.StartH[i] = std::max(out_patch.StartH[i], 0.5f);
                out_patch.CoarseRefH[i] = out_patch.StartH[i];
            }
        }

        if (strata_path.has_value())
        {
            if (!LoadStrataJson(*strata_path, out_patch.StrataGpu))
            {
                std::cerr << std::format("PlanetErosionPatch: failed to load strata model {}\n", strata_path->string());
                return false;
            }

            out_patch.HasStrata = true;
        }
        else
        {
            out_patch.HasStrata = false;
            out_patch.StrataGpu = geo::StrataGpuModel{};
        }

        return true;
    }

    bool WriteNpyFloat2D(const std::filesystem::path& file_path,
                         int32_t height,
                         int32_t width,
                         std::span<const float> data)
    {
        return WriteNpyRaw(file_path, "<f4", height, width, std::as_bytes(data));
    }

    bool WriteNpyUint2D(const std::filesystem::path& file_path,
                        int32_t height,
                        int32_t width,
                        std::span<const uint32_t> data)
    {
        return WriteNpyRaw(file_path, "<u4", height, width, std::as_bytes(data));
    }

    bool WriteRunJson(const std::filesystem::path& file_path,
                      const RunOptions& options,
                      const PatchData& patch,
                      int32_t diffuse_substeps,
                      double wall_seconds)
    {
        // The exact solver was removed (2026-12-20); readers of run.json still see the field.
        const std::string_view areaModeName = "jacobi";
        const std::string strataName = options.StrataModelPath.has_value()
            ? options.StrataModelPath->generic_string()
            : std::string{};
        const std::string content = std::format(
            "{{\n"
            "  \"backend\": \"PlanetErosionPatch\",\n"
            "  \"width\": {},\n"
            "  \"height\": {},\n"
            "  \"dx_m\": {:.6f},\n"
            "  \"origin_x_m\": {:.6f},\n"
            "  \"origin_y_m\": {:.6f},\n"
            "  \"steps\": {},\n"
            "  \"dt_yr\": {:.6f},\n"
            "  \"total_my\": {:.6f},\n"
            "  \"area_mode\": \"{}\",\n"
            "  \"fill_passes\": {},\n"
            "  \"fill_lds_iters\": {},\n"
            "  \"area_passes\": {},\n"
            "  \"area_lds_iters\": {},\n"
            "  \"stream_passes\": {},\n"
            "  \"stream_lds_iters\": {},\n"
            "  \"diffuse_substeps\": {},\n"
            "  \"mfd_p\": {:.4f},\n"
            "  \"perturb_m\": {:.4f},\n"
            "  \"base_k\": {:.6e},\n"
            "  \"stream_m\": {:.4f},\n"
            "  \"stream_n\": {:.4f},\n"
            "  \"diffusivity\": {:.6e},\n"
            "  \"talus_deg\": {:.4f},\n"
            "  \"scree_deg\": {:.4f},\n"
            "  \"talus_relax\": {:.4f},\n"
            "  \"talus_passes\": {},\n"
            "  \"deposition_g\": {:.4f},\n"
            "  \"sediment_k_factor\": {:.4f},\n"
            "  \"fill_eps_m\": {:.6e},\n"
            "  \"sea_level_offset_m\": {:.4f},\n"
            "  \"sea_swing_m\": {:.4f},\n"
            "  \"sea_period_yr\": {:.1f},\n"
            "  \"coastal_strength\": {:.4f},\n"
            "  \"wind_x\": {:.4f},\n"
            "  \"wind_y\": {:.4f},\n"
            "  \"uplift_scale\": {:.4f},\n"
            "  \"rebound\": {},\n"
            "  \"plate_km\": {},\n"
            "  \"lake_min_depth_m\": {},\n"
            "  \"lake_mud\": {},\n"
            "  \"precip_scale\": {:.4f},\n"
            "  \"max_dev_m\": {:.4f},\n"
            "  \"glacial_strength\": {:.4f},\n"
            "  \"ice\": {{ \"balance_gradient\": {}, \"max_gain_m_yr\": {}, \"max_melt_m_yr\": {}, \"sliding\": {}, \"climb_fade\": {}, \"climb_max\": {} }},\n"
            "  \"frost\": {{ \"k\": {}, \"creep\": {}, \"talus\": {} }},\n"
            "  \"anchor_max_mm_yr\": {},\n"
            "  \"channel_head_km2\": {:.4f},\n"
            "  \"channel_head_c_m2\": {:.1f},\n"
            "  \"sea_level_temp_c\": {:.4f},\n"
            "  \"lateral_strength\": {:.4f},\n"
            "  \"orographic_strength\": {:.4f},\n"
            "  \"orographic_period\": {},\n"
            "  \"orographic_wind_ms\": {:.2f},\n"
            "  \"orographic_tau_s\": {:.1f},\n"
            "  \"orographic_nm\": {:.5f},\n"
            "  \"orographic_hw_m\": {:.1f},\n"
            "  \"orographic_min_precip\": {:.3f},\n"
            "  \"shelf_width_km\": {:.2f},\n"
            "  \"cascade_levels\": {},\n"
            "  \"layer_mask\": {},\n"
            "  \"gpu_amplify\": {},\n"
            "  \"has_strata\": {},\n"
            "  \"strata_model\": \"{}\",\n"
            "  \"wall_s\": {:.6f},\n"
            "  \"ms_per_step\": {:.4f}\n"
            "}}\n",
            patch.Width,
            patch.Height,
            patch.DxM,
            patch.OriginXM,
            patch.OriginYM,
            options.Steps,
            options.DtYr,
            (static_cast<double>(options.Steps) * options.DtYr) * 1.0e-6,
            areaModeName,
            options.FillPasses,
            options.FillLdsIters,
            options.AreaPasses,
            options.AreaLdsIters,
            options.StreamPasses,
            options.StreamLdsIters,
            diffuse_substeps,
            options.MfdExponent,
            options.PerturbM,
            options.BaseK,
            options.StreamM,
            options.StreamN,
            options.BaseDiffusivity,
            options.DefaultTalusDeg,
            options.DefaultScreeDeg,
            options.TalusRelax,
            options.TalusPasses,
            options.DepositionG,
            options.SedimentKFactor,
            options.FillEpsM,
            options.SeaLevelOffsetM,
            options.SeaSwingM,
            options.SeaPeriodYr,
            options.CoastalStrength,
            options.HasWindOverride ? options.WindX : patch.WindX,
            options.HasWindOverride ? options.WindY : patch.WindY,
            options.UpliftScale,
            options.ReboundStrength,
            options.PlateKm,
            options.LakeMinDepthM,
            options.LakeMud,
            options.PrecipScale,
            options.MaxDevM,
            options.GlacialStrength,
            options.IceBalanceGradient,
            options.IceMaxAccumulationMYr,
            options.IceMaxAblationMYr,
            options.IceSlidingFraction,
            options.IceClimbFadeStart,
            options.IceClimbMax,
            options.FrostKBoost,
            options.FrostDiffBoost,
            options.FrostTalusCut,
            options.AnchorMaxMmYr,
            options.ChannelHeadKm2,
            options.ChannelHeadCM2,
            options.HasTempOverride ? options.SeaLevelTempC : patch.SeaLevelTempC,
            options.LateralStrength,
            options.OrographicStrength,
            options.OrographicPeriod,
            options.OrographicWindMs,
            options.OrographicTauS,
            options.OrographicNm,
            options.OrographicHwM,
            options.OrographicMinPrecip,
            options.ShelfWidthKm,
            options.CascadeLevels,
            options.LayerMask,
            options.GpuAmplify ? "true" : "false",
            patch.HasStrata ? "true" : "false",
            strataName,
            wall_seconds,
            (wall_seconds * 1000.0) / static_cast<double>(std::max(options.Steps, 1)));

        std::ofstream out{ file_path, std::ios::binary | std::ios::trunc };

        if (!out.is_open())
        {
            return false;
        }

        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        return out.good();
    }

    bool WriteInputCard(const std::filesystem::path& file_path,
                        const RunOptions& options,
                        const PatchData& patch,
                        std::span<const float> uplift_eff,
                        std::span<const float> k_mult_eff,
                        std::span<const float> precip_eff,
                        std::span<const uint32_t> rock_layer,
                        int32_t diffuse_substeps)
    {
        const float seaStart = static_cast<float>(options.SeaLevelOffsetM);
        const double seaTempC = options.HasTempOverride ? options.SeaLevelTempC : patch.SeaLevelTempC;
        const double elaM = (seaTempC / 0.0065) + options.SeaLevelOffsetM;
        const uint32_t coverLayers = patch.HasStrata ? std::min(patch.StrataGpu.Counts[1], geo::k_StrataMaxLayers) : 0u;
        const bool hasBasement = patch.HasStrata && (patch.StrataGpu.Counts[2] != 0u);
        const uint32_t totalLayers = coverLayers + (hasBasement ? 1u : 0u);

        std::vector<double> startH;
        std::vector<double> uMmYr;
        std::vector<double> kEff;
        std::vector<double> dEff;
        std::vector<double> precipVals;
        std::vector<int64_t> layerCounts(static_cast<size_t>(std::max(totalLayers, 1u)), 0);

        const size_t approxLand = static_cast<size_t>(patch.Width) * static_cast<size_t>(patch.Height);
        startH.reserve(approxLand);
        uMmYr.reserve(approxLand);
        kEff.reserve(approxLand);
        dEff.reserve(approxLand);
        precipVals.reserve(approxLand);

        double sumUPre = 0.0;
        double sumUEff = 0.0;
        double sumUPreSq = 0.0;
        double sumUFabSq = 0.0;
        double sumLogK = 0.0;
        double sumK = 0.0;
        double sumD = 0.0;
        double sumPrecipBase = 0.0;
        double sumPrecipEff = 0.0;
        int64_t aboveEla = 0;

        for (int32_t y = 0; y < patch.Height; ++y)
        {
            for (int32_t x = 0; x < patch.Width; ++x)
            {
                const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(patch.Width)) + static_cast<size_t>(x);
                const bool border = (x == 0) || (y == 0) || (x + 1 == patch.Width) || (y + 1 == patch.Height);

                if (border || (patch.MarineSpillH[i] < seaStart))
                {
                    continue;
                }

                const double hM = static_cast<double>(patch.StartH[i] + patch.InitialSediment[i]);
                startH.push_back(hM);

                if (hM > elaM)
                {
                    ++aboveEla;
                }

                const double uPre = static_cast<double>(patch.UpliftRate[i]) * 1000.0;
                const double uCur = static_cast<double>(uplift_eff[i]) * 1000.0;
                const double uFab = uCur - uPre;
                uMmYr.push_back(uCur);
                sumUPre += uPre;
                sumUEff += uCur;
                sumUPreSq += uPre * uPre;
                sumUFabSq += uFab * uFab;

                const uint32_t lyr = rock_layer[i];
                double kLayer = 1.0;
                double dLayer = 1.0;

                if (patch.HasStrata && lyr < totalLayers)
                {
                    // Rock = (Thickness_m, Erodibility, TalusAngle_deg, Diffusivity).
                    kLayer = static_cast<double>(patch.StrataGpu.Layers[lyr].Rock[1]);
                    dLayer = static_cast<double>(patch.StrataGpu.Layers[lyr].Rock[3]);
                    ++layerCounts[static_cast<size_t>(lyr)];
                }
                else
                {
                    ++layerCounts[0];
                }

                const double kVal = std::max(options.BaseK * static_cast<double>(k_mult_eff[i]) * kLayer, 1.0e-12);
                const double dVal = std::max(options.BaseDiffusivity * dLayer, 0.0);
                kEff.push_back(kVal);
                dEff.push_back(dVal);
                sumLogK += std::log(kVal);
                sumK += kVal;
                sumD += dVal;

                const double pBase = static_cast<double>(patch.Precip[i]) * options.PrecipScale;
                const double pEff = static_cast<double>(precip_eff[i]) * options.PrecipScale;
                precipVals.push_back(pEff);
                sumPrecipBase += pBase;
                sumPrecipEff += pEff;
            }
        }

        const int64_t landCells = static_cast<int64_t>(startH.size());
        const double invLand = (landCells > 0) ? (1.0 / static_cast<double>(landCells)) : 0.0;
        const double landFrac = static_cast<double>(landCells) / static_cast<double>(std::max(patch.Width * patch.Height, 1));

        const auto percentile = [](std::vector<double>& v, double q) -> double
        {
            if (v.empty())
            {
                return 0.0;
            }

            const size_t idx = std::min(static_cast<size_t>(std::floor(q * static_cast<double>(v.size() - 1u))), v.size() - 1u);
            std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(idx), v.end());
            return v[idx];
        };

        const double hMin = startH.empty() ? 0.0 : *std::min_element(startH.begin(), startH.end());
        const double hMax = startH.empty() ? 0.0 : *std::max_element(startH.begin(), startH.end());
        const double hP50 = percentile(startH, 0.50);
        const double uP05 = percentile(uMmYr, 0.05);
        const double uP50 = percentile(uMmYr, 0.50);
        const double uP95 = percentile(uMmYr, 0.95);
        const double uMax = uMmYr.empty() ? 0.0 : *std::max_element(uMmYr.begin(), uMmYr.end());
        const double uRmsPre = std::sqrt(sumUPreSq * invLand);
        const double uRmsFab = std::sqrt(sumUFabSq * invLand);
        const double fabToTectRatio = (uRmsPre > 1.0e-6) ? (uRmsFab / uRmsPre) : 0.0;

        const double kP05 = percentile(kEff, 0.05);
        const double kP50 = percentile(kEff, 0.50);
        const double kP95 = percentile(kEff, 0.95);
        const double kGeoMean = (landCells > 0) ? std::exp(sumLogK * invLand) : 0.0;
        const double kArithMean = sumK * invLand;

        const double dP05 = percentile(dEff, 0.05);
        const double dP50 = percentile(dEff, 0.50);
        const double dP95 = percentile(dEff, 0.95);
        const double dMean = sumD * invLand;

        const double pMin = precipVals.empty() ? 0.0 : *std::min_element(precipVals.begin(), precipVals.end());
        const double pP50 = percentile(precipVals, 0.50);
        const double pMax = precipVals.empty() ? 0.0 : *std::max_element(precipVals.begin(), precipVals.end());
        const double pBaseMean = sumPrecipBase * invLand;
        const double pEffMean = sumPrecipEff * invLand;
        const double pMeanRatio = (pBaseMean > 1.0e-6) ? (pEffMean / pBaseMean) : 1.0;
        const double aboveElaFrac = static_cast<double>(aboveEla) * invLand;

        std::vector<std::string> warnings;

        if (hasBasement && landCells > 0)
        {
            const double baseFrac = static_cast<double>(layerCounts[static_cast<size_t>(coverLayers)]) * invLand;

            if (baseFrac > 0.60)
            {
                warnings.push_back(std::format("basement exposure {:.1f}% > 60%", baseFrac * 100.0));
            }
        }

        if (options.BaseK > 0.0 && landCells > 0)
        {
            const double kRelGeo = kGeoMean / options.BaseK;

            if (kRelGeo < 0.30 || kRelGeo > 3.0)
            {
                warnings.push_back(std::format("K_eff geo-mean {:.3g} is {:.2f}x BaseK (outside [0.3, 3.0])", kGeoMean, kRelGeo));
            }
        }

        if (uMax > 10.0)
        {
            warnings.push_back(std::format("U_max {:.2f} mm/yr > 10 mm/yr", uMax));
        }

        if (options.GpuAmplify && fabToTectRatio > 3.0)
        {
            warnings.push_back(std::format("fabricated/tectonic U RMS ratio {:.2f} > 3.0", fabToTectRatio));
        }

        if (std::abs(pMeanRatio - 1.0) > 0.05)
        {
            warnings.push_back(std::format("precip mean ratio {:.3f} (eff {:.3f} vs base {:.3f}) drifted > 5%", pMeanRatio, pEffMean, pBaseMean));
        }

        if (pEffMean < 0.2 || pEffMean > 2.5)
        {
            warnings.push_back(std::format("precip mean {:.3f} outside [0.2, 2.5]", pEffMean));
        }

        std::cout << std::format(
            "PlanetErosionPatch: input card ({}x{} @ {:.0f} m, land {:.1f}%, {} cells, diffuse {}x)\n"
            "  height_m:   min {:.1f}  p50 {:.1f}  max {:.1f}  relief {:.1f}\n"
            "  uplift:     p05 {:.3f}  p50 {:.3f}  p95 {:.3f}  max {:.3f} mm/yr  (mean {:.3f} vs pre {:.3f}, fab/tect RMS {:.2f})\n"
            "  K_eff:      p05 {:.3g}  p50 {:.3g}  p95 {:.3g}  geo {:.3g}  arith {:.3g}\n"
            "  D_eff:      p05 {:.3g}  p50 {:.3g}  p95 {:.3g}  mean {:.3g} m^2/yr\n"
            "  precip:     min {:.3f}  p50 {:.3f}  max {:.3f}  mean {:.3f} (base {:.3f}, ratio {:.4f})\n"
            "  climate:    sea_temp {:.1f} C  ELA {:.0f} m  above_ELA {:.1f}%\n",
            patch.Width,
            patch.Height,
            patch.DxM,
            landFrac * 100.0,
            landCells,
            diffuse_substeps,
            hMin,
            hP50,
            hMax,
            hMax - hMin,
            uP05,
            uP50,
            uP95,
            uMax,
            sumUEff * invLand,
            sumUPre * invLand,
            fabToTectRatio,
            kP05,
            kP50,
            kP95,
            kGeoMean,
            kArithMean,
            dP05,
            dP50,
            dP95,
            dMean,
            pMin,
            pP50,
            pMax,
            pEffMean,
            pBaseMean,
            pMeanRatio,
            seaTempC,
            elaM,
            aboveElaFrac * 100.0);

        if (patch.HasStrata && totalLayers > 0u)
        {
            std::cout << "  strata:    ";

            for (uint32_t lyr = 0u; lyr < totalLayers; ++lyr)
            {
                const double frac = static_cast<double>(layerCounts[static_cast<size_t>(lyr)]) * invLand * 100.0;
                const char* const label = (hasBasement && lyr == coverLayers) ? "base" : "L";
                std::cout << std::format(" {}{}={:.1f}%", label, (hasBasement && lyr == coverLayers) ? "" : std::to_string(lyr), frac);
            }

            std::cout << "\n";
        }

        for (const std::string& warn : warnings)
        {
            std::cout << std::format("  WARNING: {}\n", warn);
        }

        std::string layersJson = "[";

        for (uint32_t lyr = 0u; lyr < totalLayers; ++lyr)
        {
            if (lyr > 0u)
            {
                layersJson += ", ";
            }

            layersJson += std::format("{:.5f}", static_cast<double>(layerCounts[static_cast<size_t>(lyr)]) * invLand);
        }

        layersJson += "]";

        std::string warnsJson = "[";

        for (size_t i = 0u; i < warnings.size(); ++i)
        {
            if (i > 0u)
            {
                warnsJson += ", ";
            }

            warnsJson += "\"" + warnings[i] + "\"";
        }

        warnsJson += "]";

        const std::string json = std::format(
            "{{\n"
            "  \"width\": {},\n"
            "  \"height\": {},\n"
            "  \"dx_m\": {:.2f},\n"
            "  \"land_cells\": {},\n"
            "  \"land_frac\": {:.5f},\n"
            "  \"diffuse_substeps\": {},\n"
            "  \"height_m\": {{ \"min\": {:.2f}, \"p50\": {:.2f}, \"max\": {:.2f}, \"relief\": {:.2f} }},\n"
            "  \"uplift_mm_yr\": {{ \"p05\": {:.4f}, \"p50\": {:.4f}, \"p95\": {:.4f}, \"max\": {:.4f}, \"mean\": {:.4f}, \"pre_mean\": {:.4f}, \"fab_to_tect_rms\": {:.4f} }},\n"
            "  \"k_eff\": {{ \"p05\": {:.6g}, \"p50\": {:.6g}, \"p95\": {:.6g}, \"geo_mean\": {:.6g}, \"arith_mean\": {:.6g} }},\n"
            "  \"d_eff\": {{ \"p05\": {:.6g}, \"p50\": {:.6g}, \"p95\": {:.6g}, \"mean\": {:.6g} }},\n"
            "  \"precip\": {{ \"min\": {:.4f}, \"p50\": {:.4f}, \"max\": {:.4f}, \"mean\": {:.4f}, \"base_mean\": {:.4f}, \"mean_ratio\": {:.5f} }},\n"
            "  \"climate\": {{ \"sea_level_temp_c\": {:.2f}, \"ela_m\": {:.1f}, \"above_ela_frac\": {:.5f} }},\n"
            "  \"strata_layer_fracs\": {},\n"
            "  \"warnings\": {}\n"
            "}}\n",
            patch.Width,
            patch.Height,
            patch.DxM,
            landCells,
            landFrac,
            diffuse_substeps,
            hMin,
            hP50,
            hMax,
            hMax - hMin,
            uP05,
            uP50,
            uP95,
            uMax,
            sumUEff * invLand,
            sumUPre * invLand,
            fabToTectRatio,
            kP05,
            kP50,
            kP95,
            kGeoMean,
            kArithMean,
            dP05,
            dP50,
            dP95,
            dMean,
            pMin,
            pP50,
            pMax,
            pEffMean,
            pBaseMean,
            pMeanRatio,
            seaTempC,
            elaM,
            aboveElaFrac,
            layersJson,
            warnsJson);

        std::ofstream out{ file_path, std::ios::binary | std::ios::trunc };

        if (!out.is_open())
        {
            return false;
        }

        out.write(json.data(), static_cast<std::streamsize>(json.size()));
        return out.good();
    }
}

namespace
{
    bool ReadFileBytes(const std::filesystem::path& path, std::vector<char>& out_bytes)
    {
        std::ifstream in{ path, std::ios::binary | std::ios::ate };

        if (!in.is_open())
        {
            return false;
        }

        const std::streamsize size = in.tellg();

        if (size < 0)
        {
            return false;
        }

        out_bytes.resize(static_cast<size_t>(size));
        in.seekg(0, std::ios::beg);
        in.read(out_bytes.data(), size);
        return in.good();
    }

    bool ReadNpyAsFloat(const std::filesystem::path& path, NpyArray& out_array)
    {
        std::vector<char> bytes;

        if (!ReadFileBytes(path, bytes) || bytes.size() < 16u)
        {
            return false;
        }

        if (std::memcmp(bytes.data(), "\x93NUMPY", 6u) != 0)
        {
            return false;
        }

        const uint8_t major = static_cast<uint8_t>(bytes[6]);
        size_t headerOffset = 0u;
        size_t headerLen = 0u;

        if (major == 1u)
        {
            uint16_t len16 = 0u;
            std::memcpy(&len16, bytes.data() + 8u, sizeof(uint16_t));
            headerLen = static_cast<size_t>(len16);
            headerOffset = 10u;
        }
        else if (major == 2u)
        {
            uint32_t len32 = 0u;
            std::memcpy(&len32, bytes.data() + 8u, sizeof(uint32_t));
            headerLen = static_cast<size_t>(len32);
            headerOffset = 12u;
        }
        else
        {
            return false;
        }

        if (headerOffset + headerLen > bytes.size())
        {
            return false;
        }

        const std::string_view header{ bytes.data() + headerOffset, headerLen };
        const size_t dataOffset = headerOffset + headerLen;
        const char* const payload = bytes.data() + dataOffset;
        const size_t payloadBytes = bytes.size() - dataOffset;

        // Parse shape: (H, W) or (N,) or ()
        const size_t shapePos = header.find("'shape'");

        if (shapePos == std::string_view::npos)
        {
            return false;
        }

        const size_t openParen = header.find('(', shapePos);
        const size_t closeParen = header.find(')', openParen);

        if (openParen == std::string_view::npos || closeParen == std::string_view::npos)
        {
            return false;
        }

        const std::string_view shapeStr = header.substr(openParen + 1u, closeParen - openParen - 1u);
        std::vector<int32_t> dims;
        size_t cursor = 0u;

        while (cursor < shapeStr.size())
        {
            while (cursor < shapeStr.size() && (shapeStr[cursor] == ' ' || shapeStr[cursor] == ','))
            {
                ++cursor;
            }

            if (cursor >= shapeStr.size())
            {
                break;
            }

            int32_t dimVal = 0;
            const std::from_chars_result r = std::from_chars(shapeStr.data() + cursor, shapeStr.data() + shapeStr.size(), dimVal);

            if (r.ec != std::errc{})
            {
                break;
            }

            dims.push_back(dimVal);
            cursor = static_cast<size_t>(r.ptr - shapeStr.data());
        }

        if (dims.empty())
        {
            out_array.Height = 1;
            out_array.Width = 1;
        }
        else if (dims.size() == 1u)
        {
            out_array.Height = 1;
            out_array.Width = dims[0];
        }
        else
        {
            out_array.Height = dims[0];
            out_array.Width = dims[1];
        }

        const size_t count = static_cast<size_t>(out_array.Height) * static_cast<size_t>(out_array.Width);
        out_array.Values.resize(count);

        if (header.find("<f4") != std::string_view::npos)
        {
            if (payloadBytes < count * sizeof(float))
            {
                return false;
            }

            std::memcpy(out_array.Values.data(), payload, count * sizeof(float));
        }
        else if (header.find("<f8") != std::string_view::npos)
        {
            if (payloadBytes < count * sizeof(double))
            {
                return false;
            }

            for (size_t i = 0u; i < count; ++i)
            {
                double v = 0.0;
                std::memcpy(&v, payload + (i * sizeof(double)), sizeof(double));
                out_array.Values[i] = static_cast<float>(v);
            }
        }
        else if (header.find("|b1") != std::string_view::npos || header.find("|u1") != std::string_view::npos)
        {
            if (payloadBytes < count)
            {
                return false;
            }

            for (size_t i = 0u; i < count; ++i)
            {
                out_array.Values[i] = (static_cast<uint8_t>(payload[i]) != 0u) ? 1.0f : 0.0f;
            }
        }
        else
        {
            return false;
        }

        return true;
    }

    bool ParseNumberField(std::string_view json, std::string_view key, double& out_val)
    {
        const std::string needle = std::format("\"{}\"", key);
        const size_t pos = json.find(needle);

        if (pos == std::string_view::npos)
        {
            return false;
        }

        const size_t colon = json.find(':', pos + needle.size());

        if (colon == std::string_view::npos)
        {
            return false;
        }

        size_t start = colon + 1u;

        while (start < json.size() && (json[start] == ' ' || json[start] == '\t' || json[start] == '\r' || json[start] == '\n'))
        {
            ++start;
        }

        const std::from_chars_result r = std::from_chars(json.data() + start, json.data() + json.size(), out_val);
        return r.ec == std::errc{};
    }

    bool ParseUintField(std::string_view json, std::string_view key, uint32_t& out_val)
    {
        double v = 0.0;

        if (!ParseNumberField(json, key, v) || v < 0.0)
        {
            return false;
        }

        out_val = static_cast<uint32_t>(v);
        return true;
    }

    bool ParseBoolField(std::string_view json, std::string_view key, bool& out_val)
    {
        const std::string needle = std::format("\"{}\"", key);
        const size_t pos = json.find(needle);

        if (pos == std::string_view::npos)
        {
            return false;
        }

        const size_t colon = json.find(':', pos + needle.size());

        if (colon == std::string_view::npos)
        {
            return false;
        }

        size_t start = colon + 1u;

        while (start < json.size() && (json[start] == ' ' || json[start] == '\t' || json[start] == '\r' || json[start] == '\n'))
        {
            ++start;
        }

        if (json.substr(start).starts_with("true"))
        {
            out_val = true;
            return true;
        }

        if (json.substr(start).starts_with("false"))
        {
            out_val = false;
            return true;
        }

        return false;
    }

    bool ParseVec2Field(std::string_view json, std::string_view key, std::array<double, 2>& out_val)
    {
        const std::string needle = std::format("\"{}\"", key);
        const size_t pos = json.find(needle);

        if (pos == std::string_view::npos)
        {
            return false;
        }

        const size_t openBr = json.find('[', pos + needle.size());
        const size_t closeBr = json.find(']', openBr);

        if (openBr == std::string_view::npos || closeBr == std::string_view::npos)
        {
            return false;
        }

        const std::string_view inside = json.substr(openBr + 1u, closeBr - openBr - 1u);
        size_t cur = 0u;

        for (size_t idx = 0u; idx < 2u; ++idx)
        {
            while (cur < inside.size() && (inside[cur] == ' ' || inside[cur] == ',' || inside[cur] == '\r' || inside[cur] == '\n'))
            {
                ++cur;
            }

            const std::from_chars_result r = std::from_chars(inside.data() + cur, inside.data() + inside.size(), out_val[idx]);

            if (r.ec != std::errc{})
            {
                return false;
            }

            cur = static_cast<size_t>(r.ptr - inside.data());
        }

        return true;
    }

    bool ParseStringField(std::string_view json, std::string_view key, std::string& out_val)
    {
        const std::string needle = std::format("\"{}\"", key);
        const size_t pos = json.find(needle);

        if (pos == std::string_view::npos)
        {
            return false;
        }

        const size_t colon = json.find(':', pos + needle.size());
        const size_t q1 = json.find('"', colon + 1u);
        const size_t q2 = json.find('"', q1 + 1u);

        if (colon == std::string_view::npos || q1 == std::string_view::npos || q2 == std::string_view::npos)
        {
            return false;
        }

        out_val = std::string{ json.substr(q1 + 1u, q2 - q1 - 1u) };
        return true;
    }

    geo::RockFamily ParseRockFamily(std::string_view name) noexcept
    {
        if (name == "mafic_volcanic")
        {
            return geo::RockFamily::MaficVolcanic;
        }

        if (name == "felsic_volcanic")
        {
            return geo::RockFamily::FelsicVolcanic;
        }

        if (name == "granitic")
        {
            return geo::RockFamily::Granitic;
        }

        if (name == "sandstone")
        {
            return geo::RockFamily::Sandstone;
        }

        if (name == "shale_slate")
        {
            return geo::RockFamily::ShaleSlate;
        }

        if (name == "limestone")
        {
            return geo::RockFamily::Limestone;
        }

        if (name == "metamorphic")
        {
            return geo::RockFamily::Metamorphic;
        }

        if (name == "impact_breccia")
        {
            return geo::RockFamily::ImpactBreccia;
        }

        if (name == "regolith")
        {
            return geo::RockFamily::Regolith;
        }

        if (name == "ice_rich")
        {
            return geo::RockFamily::IceRich;
        }

        return geo::RockFamily::Sandstone;
    }

    bool LoadStrataJson(const std::filesystem::path& path, geo::StrataGpuModel& out_model)
    {
        std::vector<char> bytes;

        if (!ReadFileBytes(path, bytes))
        {
            return false;
        }

        const std::string_view json{ bytes.data(), bytes.size() };
        geo::StrataParams params
        {
            .FoldAxis = { 1.0, 0.0 },
            .Dip = { 0.0, 0.0 },
            .Datum_m = 0.0,
            .Shortening = 1.0,
            .Wavelength_m = 10000.0,
            .Sharpness = 0.0,
            .Phase_rad = 0.0,
            .WarpAmplitude_m = 0.0,
            .WarpWavelength_m = 10000.0,
            .PlungeVariation = 0.0,
            .PlungeWavelength_m = 20000.0,
            .FaultNormal = { 1.0, 0.0 },
            .FaultSpacing_m = 0.0,
            .FaultThrow_m = 0.0,
            .Seed = 41u,
        };

        (void)ParseVec2Field(json, "fold_axis", params.FoldAxis);
        (void)ParseVec2Field(json, "dip", params.Dip);
        (void)ParseNumberField(json, "datum_m", params.Datum_m);
        (void)ParseNumberField(json, "shortening", params.Shortening);
        (void)ParseNumberField(json, "wavelength_m", params.Wavelength_m);
        (void)ParseNumberField(json, "sharpness", params.Sharpness);
        (void)ParseNumberField(json, "phase_rad", params.Phase_rad);
        (void)ParseNumberField(json, "warp_amplitude_m", params.WarpAmplitude_m);
        (void)ParseNumberField(json, "warp_wavelength_m", params.WarpWavelength_m);
        (void)ParseNumberField(json, "plunge_variation", params.PlungeVariation);
        (void)ParseNumberField(json, "plunge_wavelength_m", params.PlungeWavelength_m);
        (void)ParseVec2Field(json, "fault_normal", params.FaultNormal);
        (void)ParseNumberField(json, "fault_spacing_m", params.FaultSpacing_m);
        (void)ParseNumberField(json, "fault_throw_m", params.FaultThrow_m);
        (void)ParseUintField(json, "seed", params.Seed);

        geo::StrataStack stack{};
        stack.LayerCount = 0u;
        stack.HasBasement = false;
        stack.BasementDepth_m = 3000.0;
        (void)ParseBoolField(json, "has_basement", stack.HasBasement);
        (void)ParseNumberField(json, "basement_depth_m", stack.BasementDepth_m);

        auto parseLayerObject = [](std::string_view obj) -> geo::StrataLayer
        {
            geo::StrataLayer layer
            {
                .Thickness_m = 50.0,
                .Erodibility = 1.0,
                .TalusAngle_deg = 38.0,
                .Family = geo::RockFamily::Sandstone,
                .Color = { 0.5f, 0.5f, 0.5f },
                .Diffusivity = 1.0,
                .ScreeAngle_deg = 35.0,
            };
            (void)ParseNumberField(obj, "thickness_m", layer.Thickness_m);
            (void)ParseNumberField(obj, "erodibility", layer.Erodibility);
            (void)ParseNumberField(obj, "talus_deg", layer.TalusAngle_deg);
            (void)ParseNumberField(obj, "diffusivity", layer.Diffusivity);
            (void)ParseNumberField(obj, "scree_deg", layer.ScreeAngle_deg);
            std::string fam;

            if (ParseStringField(obj, "family", fam))
            {
                layer.Family = ParseRockFamily(fam);
            }

            return layer;
        };

        const size_t layersKey = json.find("\"layers\"");

        if (layersKey != std::string_view::npos)
        {
            const size_t arrStart = json.find('[', layersKey);
            size_t cur = (arrStart != std::string_view::npos) ? (arrStart + 1u) : json.size();

            while (cur < json.size() && stack.LayerCount < geo::k_StrataMaxLayers)
            {
                const size_t objStart = json.find('{', cur);
                const size_t arrEnd = json.find(']', cur);

                if (objStart == std::string_view::npos || (arrEnd != std::string_view::npos && arrEnd < objStart))
                {
                    break;
                }

                const size_t objEnd = json.find('}', objStart);

                if (objEnd == std::string_view::npos)
                {
                    break;
                }

                stack.Layers[stack.LayerCount++] = parseLayerObject(json.substr(objStart, objEnd - objStart + 1u));
                cur = objEnd + 1u;
            }
        }

        const size_t baseKey = json.find("\"basement\"");

        if (baseKey != std::string_view::npos)
        {
            const size_t objStart = json.find('{', baseKey);
            const size_t objEnd = (objStart != std::string_view::npos) ? json.find('}', objStart) : std::string_view::npos;

            if (objStart != std::string_view::npos && objEnd != std::string_view::npos)
            {
                stack.Basement = parseLayerObject(json.substr(objStart, objEnd - objStart + 1u));
            }
        }

        if (stack.LayerCount == 0u)
        {
            return false;
        }

        out_model = geo::PackStrataGpu(params, stack);
        return true;
    }

    bool WriteNpyRaw(const std::filesystem::path& file_path,
                     std::string_view descr,
                     int32_t height,
                     int32_t width,
                     std::span<const std::byte> payload)
    {
        std::string dict = std::format(
            "{{'descr': '{}', 'fortran_order': False, 'shape': ({}, {}), }}",
            descr,
            height,
            width);

        // Pad header so (10 + headerLen) is a multiple of 64 bytes (NumPy alignment convention).
        while (((10u + dict.size() + 1u) % 64u) != 0u)
        {
            dict.push_back(' ');
        }

        dict.push_back('\n');

        const uint16_t headerLen = static_cast<uint16_t>(dict.size());
        std::vector<std::byte> outBytes;
        outBytes.reserve(10u + dict.size() + payload.size());

        const char prefix[8] = { '\x93', 'N', 'U', 'M', 'P', 'Y', 1, 0 };
        const auto appendRaw = [&](const void* ptr, size_t n)
        {
            const auto* const b = reinterpret_cast<const std::byte*>(ptr);
            outBytes.insert(outBytes.end(), b, b + n);
        };

        appendRaw(prefix, 8u);
        appendRaw(&headerLen, sizeof(uint16_t));
        appendRaw(dict.data(), dict.size());
        outBytes.insert(outBytes.end(), payload.begin(), payload.end());

        std::ofstream out{ file_path, std::ios::binary | std::ios::trunc };

        if (!out.is_open())
        {
            return false;
        }

        out.write(reinterpret_cast<const char*>(outBytes.data()), static_cast<std::streamsize>(outBytes.size()));
        return out.good();
    }
}
