#include "ErosionIo.hpp"
#include "ErosionPlanet.hpp"
#include "ErosionTypes.hpp"
#include "containers/DenseHashMap.hpp"
#include "geo/Strata.hpp"
#include "math/MathDouble.hpp"
#include "math/MathWide.hpp"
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
#include <nlohmann/json.hpp>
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
    constexpr float k_NoFaultM = 1.0e6f;
    // in the order of geo::RockFamily
    constexpr std::array<std::string_view, 10> k_RockFamilyNames
    {
        "mafic_volcanic", "felsic_volcanic", "granitic", "sandstone", "shale_slate",
        "limestone", "metamorphic", "impact_breccia", "regolith", "ice_rich",
    };

    [[nodiscard]] bool ReadFileBytes(const std::filesystem::path& path, std::vector<char>& out_bytes);
    [[nodiscard]] bool ReadNpyAsFloat(const std::filesystem::path& path, NpyArray& out_array);
    [[nodiscard]] bool ParseNumberField(std::string_view json, std::string_view key, double& out_val);
    [[nodiscard]] geo::RockFamily ParseRockFamily(std::string_view name) noexcept;
    [[nodiscard]] geo::StrataLayer ReadLayer(const nlohmann::json& layer);
    // A patch without the file has no volcanoes.
    [[nodiscard]] bool LoadEruptions(const std::filesystem::path& path, std::vector<planet::erosion::Eruption>& out_eruptions);
    // False when the model has no layers, or more than the shader takes.
    [[nodiscard]] bool ReadStrataModel(const nlohmann::json& model, geo::StrataGpuModel& out_model);
    // Reads one model, or a list of them under "stacks" with the stack id of each.
    [[nodiscard]] bool LoadStrataJson(const std::filesystem::path& path,
                                      std::vector<geo::StrataGpuModel>& out_models,
                                      std::vector<int32_t>& out_stacks);
    // The model of each cell. False when a cell's terrane has no model.
    // 0 where fill_stack_id is 0, else 1 + the index of that stack.
    [[nodiscard]] bool IndexFillModels(std::span<const float> fill_stack_id,
                                       std::span<const int32_t> stacks,
                                       std::vector<uint32_t>& out_index);
    [[nodiscard]] bool IndexStrataModels(std::span<const float> stack_id, std::span<const int32_t> stacks, std::vector<uint32_t>& out_index);
    [[nodiscard]] bool WriteNpyRaw(const std::filesystem::path& file_path,
                                   std::string_view descr,
                                   int32_t height,
                                   int32_t width,
                                   std::span<const std::byte> payload);
}

namespace planet::erosion
{
    bool LoadPatchDirectory(const std::filesystem::path& patch_dir,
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

        // the lake solver and the lanes of the level need this many cells in a row
        constexpr int32_t k_MinPatchCells = 10;

        if (startArr.Width < k_MinPatchCells || startArr.Height < k_MinPatchCells)
        {
            std::cerr << std::format("PlanetErosionPatch: {} is {} x {} cells, and a patch needs at least {} x {}\n",
                                     (patch_dir / "start_m.npy").string(),
                                     startArr.Width,
                                     startArr.Height,
                                     k_MinPatchCells,
                                     k_MinPatchCells);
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
            !loadOptionalField("fold_growth_m_per_yr.npy", 0.0f, out_patch.FoldGrowthMPerYr) ||
            !loadOptionalField("basin_fill_km.npy", 0.0f, out_patch.BasinFillKm))
        {
            return false;
        }

        // Basin fill supply: where the planet filled a sinking basin (basin_fill_km), sediment arrives as fast as the
        // basement sinks, so the surface holds as on the planet. U stays the basement rate.
        out_patch.SedSupply.resize(cellCount, 0.0f);

        const math::FloatVector8 zero = math::FloatVector8::Zero();
        const math::FloatVector8 one = math::FloatVector8::Replicate(1.0f);
        const math::FloatVector8 two = math::FloatVector8::Replicate(2.0f);
        const math::FloatVector8 three = math::FloatVector8::Replicate(3.0f);
        const math::FloatVector8 fillStartKm = math::FloatVector8::Replicate(0.2f);
        const math::FloatVector8 fillRangeKm = math::FloatVector8::Replicate(0.8f);

        // the last group overlaps the one before it; a patch has more than 8 cells
        for (size_t next = 0u; next < cellCount; next += 8u)
        {
            const size_t i = std::min(next, cellCount - 8u);
            const math::FloatVector8 basinKm = math::FloatVector8::Load(out_patch.BasinFillKm.data() + i);
            const math::FloatVector8 fill = ((basinKm - fillStartKm) / fillRangeKm).Max(zero).Min(one);
            const math::FloatVector8 weight = fill * fill * (three - (two * fill));
            const math::FloatVector8 uplift = math::FloatVector8::Load(out_patch.UpliftRate.data() + i);
            const math::FloatVector8 sinking = (-uplift).Max(zero);
            (sinking * weight).Store(out_patch.SedSupply.data() + i);
        }

        out_patch.OceanBase.resize(cellCount);
        out_patch.SeafloorH.resize(cellCount, 0.0f);
        out_patch.InitialSediment.assign(cellCount, 0.0f);
        out_patch.InitialWear.assign(cellCount, 0.0f);
        out_patch.InitialIce.assign(cellCount, 0.0f);
        out_patch.InitialRise.assign(cellCount, 0.0f);
        out_patch.InitialLava.assign(cellCount, LavaCell{ 0.0f, 0.0f, 0.0f, 0.0f });

        if (!LoadEruptions(patch_dir / "eruptions.json", out_patch.Eruptions))
        {
            std::cerr << std::format("PlanetErosionPatch: failed to load {}\n", (patch_dir / "eruptions.json").string());
            return false;
        }

        if (!loadOptionalField("cover_m.npy", k_FullCoverM, out_patch.CoverM) ||
            !loadOptionalField("band_noise.npy", 0.0f, out_patch.BandNoise) ||
            !loadOptionalField("fault_m.npy", k_NoFaultM, out_patch.FaultM) ||
            !loadOptionalField("layer_lift_m.npy", 0.0f, out_patch.LayerLiftM))
        {
            return false;
        }

        if (std::filesystem::exists(patch_dir / "fault_fresh.npy") && !loadOptionalField("fault_fresh.npy", 1.0f, out_patch.FaultFresh))
        {
            return false;
        }

        const bool hasGrade = std::filesystem::exists(patch_dir / "bottom_grade.npy");

        if (hasGrade && (!loadOptionalField("bottom_grade.npy", 0.0f, out_patch.BottomGrade) ||
                         !loadOptionalField("exhumation_km.npy", 0.0f, out_patch.WornKm)))
        {
            return false;
        }

        if (std::filesystem::exists(patch_dir / "log_joints_per_m.npy") && !loadOptionalField("log_joints_per_m.npy", 0.0f, out_patch.CracksLog10))
        {
            return false;
        }

        const bool hasParts = std::filesystem::exists(patch_dir / "cover_fill_m.npy") && std::filesystem::exists(patch_dir / "cover_lava_m.npy");

        if (hasParts && (!loadOptionalField("cover_fill_m.npy", 0.0f, out_patch.CoverFillM) ||
                         !loadOptionalField("cover_lava_m.npy", 0.0f, out_patch.CoverLavaM)))
        {
            return false;
        }

        const math::FloatVector8 half = math::FloatVector8::Replicate(0.5f);
        const math::FloatVector8 landBase = math::FloatVector8::Replicate(k_LandSentinel);
        const size_t wideCount = cellCount & ~size_t{ 7u };

        for (size_t i = 0u; i < wideCount; i += 8u)
        {
            const math::FloatVector8 flag = math::FloatVector8::Load(oceanFlag.data() + i);
            const math::VectorMask8 isOcean = flag.CompareGreater(half);
            const math::FloatVector8 start = math::FloatVector8::Load(out_patch.StartH.data() + i);
            const math::FloatVector8 seafloor = math::FloatVector8::Load(out_patch.SeafloorH.data() + i);
            const math::FloatVector8 landStart = math::Select(isOcean, start.Max(half), zero);
            math::Select(isOcean, seafloor, start).Store(out_patch.SeafloorH.data() + i);
            math::Select(isOcean, landBase, zero).Store(out_patch.OceanBase.data() + i);
            landStart.Store(out_patch.StartH.data() + i);
        }

        for (size_t i = wideCount; i < cellCount; ++i)
        {
            if (oceanFlag[i] > 0.5f)
            {
                out_patch.SeafloorH[i] = out_patch.StartH[i];
                out_patch.OceanBase[i] = 0.0f;
                out_patch.StartH[i] = 0.0f;
            }
            else
            {
                out_patch.OceanBase[i] = k_LandSentinel;
                out_patch.StartH[i] = std::max(out_patch.StartH[i], 0.5f);
            }
        }

        const std::filesystem::path strataPath = patch_dir / "strata_model.json";

        if (std::filesystem::exists(strataPath))
        {
            std::vector<int32_t> stacks;
            std::vector<float> stackId;
            std::vector<float> fillStackId;

            if (!LoadStrataJson(strataPath, out_patch.StrataModels, stacks) ||
                !loadOptionalField("stack_id.npy", 0.0f, stackId) ||
                !IndexStrataModels(stackId, stacks, out_patch.StrataIndex) ||
                !loadOptionalField("fill_stack_id.npy", 0.0f, fillStackId) ||
                !IndexFillModels(fillStackId, stacks, out_patch.FillIndex))
            {
                std::cerr << std::format("PlanetErosionPatch: failed to load strata model {}\n", strataPath.string());
                return false;
            }

            out_patch.HasStrata = true;
        }
        else
        {
            out_patch.HasStrata = false;
            out_patch.StrataModels.assign(1u, geo::StrataGpuModel{});
            out_patch.StrataIndex.assign(cellCount, 0u);
            out_patch.FillIndex.assign(cellCount, 0u);
        }

        return true;
    }

    void ApplyRockDials(const RunOptions& options, PatchData& io_patch)
    {
        for (geo::StrataGpuModel& model : io_patch.StrataModels)
        {
            model.Bands[3] *= static_cast<float>(options.FaultSoftness);

            for (geo::StrataGpuLayer& layer : model.Layers)
            {
                layer.Rock[1] = static_cast<float>(ContrastedStrength(static_cast<double>(layer.Rock[1]), options.RockContrast));
                layer.Beds[1] *= static_cast<float>(options.RockContrast);

                if (options.CliffAngles > 0.0)
                {
                    const geo::RockFamily family = static_cast<geo::RockFamily>(layer.Info[0]);
                    layer.Rock[2] = static_cast<float>(CliffAngleDeg(family, static_cast<double>(layer.Rock[2]), options.CliffAngles));
                }
            }
        }
    }

    std::vector<uint32_t> RockFamilies(const PatchData& patch, std::span<const uint32_t> rock_layer)
    {
        std::vector<uint32_t> families(rock_layer.size());

        for (size_t i = 0u; i < rock_layer.size(); ++i)
        {
            const uint32_t model = SurfaceModel(patch.StrataIndex[i], patch.FillIndex[i], rock_layer[i]);
            families[i] = SurfaceFamily(patch.StrataModels[model], rock_layer[i]);
        }

        return families;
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
            "  \"river_k\": {:.6e},\n"
            "  \"stream_m\": {:.4f},\n"
            "  \"stream_n\": {:.4f},\n"
            "  \"diffusivity\": {:.6e},\n"
            "  \"talus_deg\": {:.4f},\n"
            "  \"scree_deg\": {:.4f},\n"
            "  \"talus_relax\": {:.4f},\n"
            "  \"talus_passes\": {},\n"
            "  \"deposition_g\": {:.4f},\n"
            "  \"river_deposition_g\": {:.4f},\n"
            "  \"sediment_k_factor\": {:.4f},\n"
            "  \"fill_eps_m\": {:.6e},\n"
            "  \"sea_level_offset_m\": {:.4f},\n"
            "  \"sea_swing_m\": {:.4f},\n"
            "  \"sea_period_yr\": {:.1f},\n"
            "  \"coastal_strength\": {:.4f},\n"
            "  \"wind_x\": {:.4f},\n"
            "  \"wind_y\": {:.4f},\n"
            "  \"rebound\": {},\n"
            "  \"plate_km\": {},\n"
            "  \"lake_min_depth_m\": {},\n"
            "  \"lake_mud\": {},\n"
            "  \"rock_contrast\": {},\n"
            "  \"basement_grade\": {},\n"
            "  \"cracks\": {},\n"
            "  \"ice_inflow\": {},\n"
            "  \"soil_rate_mm_yr\": {},\n"
            "  \"cliff_angles\": {},\n"
            "  \"volcano_strength\": {},\n"
            "  \"level_bend\": {},\n"
            "  \"start_relief_m\": {},\n"
            "  \"start_my\": {:.6f},\n"
            "  \"glacial_strength\": {:.4f},\n"
            "  \"ice\": {{ \"balance_gradient\": {}, \"max_gain_m_yr\": {}, \"max_melt_m_yr\": {}, \"sliding\": {}, \"climb_fade\": {}, \"climb_max\": {} }},\n"
            "  \"frost\": {{ \"k\": {}, \"creep\": {}, \"talus\": {} }},\n"
            "  \"anchor_max_mm_yr\": {},\n"
            "  \"anchor_rock\": {},\n"
            "  \"channel_head_km2\": {:.4f},\n"
            "  \"channel_head_c_m2\": {:.1f},\n"
            "  \"sea_level_temp_c\": {:.4f},\n"
            "  \"world\": {{ \"lapse_k_per_km\": {}, \"crust_kg_per_m3\": {}, \"mantle_kg_per_m3\": {} }},\n"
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
            RiverK(options.BaseK, options.StreamN, options.World),
            options.StreamM,
            options.StreamN,
            options.BaseDiffusivity,
            options.DefaultTalusDeg,
            options.DefaultScreeDeg,
            options.TalusRelax,
            options.TalusPasses,
            options.DepositionG,
            RiverDepositionG(options.DepositionG, options.StreamN, options.World),
            options.SedimentKFactor,
            options.FillEpsM,
            options.SeaLevelOffsetM,
            options.SeaSwingM,
            options.SeaPeriodYr,
            options.CoastalStrength,
            patch.WindX,
            patch.WindY,
            options.ReboundStrength,
            options.PlateKm,
            options.LakeMinDepthM,
            options.LakeMud,
            options.RockContrast,
            options.BasementGrade,
            options.Cracks,
            options.IceInflow,
            options.SoilRateMmYr,
            options.CliffAngles,
            options.VolcanoStrength,
            options.LevelBend,
            options.StartReliefM,
            patch.StartYr * 1.0e-6,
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
            options.AnchorRock,
            options.ChannelHeadKm2,
            options.ChannelHeadCM2,
            patch.SeaLevelTempC,
            options.World.LapseRateKPerKm,
            options.World.CrustDensityKgPerM3,
            options.World.MantleDensityKgPerM3,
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
            ((options.LayerMask & k_LayerAmplify) != 0u) ? "true" : "false",
            patch.HasStrata ? "true" : "false",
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
        const std::array<std::array<float, 4>, k_LavaKindCount> lavaRock = LavaRockProps(options.RockContrast);
        const std::array<float, 4> fillRock = FillRockProps(options.RockContrast);
        const float seaStart = static_cast<float>(options.SeaLevelOffsetM);
        const double seaTempC = patch.SeaLevelTempC;
        const double elaM = (seaTempC / (options.World.LapseRateKPerKm / 1000.0)) + options.SeaLevelOffsetM;
        std::vector<double> startH;
        std::vector<double> uMmYr;
        std::vector<double> kEff;
        std::vector<double> dEff;
        std::vector<double> precipVals;
        std::vector<int64_t> familyCounts(k_RockFamilyNames.size(), 0);

        const size_t approxLand = static_cast<size_t>(patch.Width) * static_cast<size_t>(patch.Height);
        startH.reserve(approxLand);
        uMmYr.reserve(approxLand);
        kEff.reserve(approxLand);
        dEff.reserve(approxLand);
        precipVals.reserve(approxLand);

        const double riverK = RiverK(options.BaseK, options.StreamN, options.World);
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

                double kLayer = 1.0;
                double dLayer = 1.0;

                if (patch.HasStrata)
                {
                    const uint32_t modelIndex = SurfaceModel(patch.StrataIndex[i], patch.FillIndex[i], rock_layer[i]);
                    const geo::StrataGpuModel& model = patch.StrataModels[modelIndex];
                    ++familyCounts[SurfaceFamily(model, rock_layer[i])];

                    if (rock_layer[i] == k_FillLayer)
                    {
                        kLayer = static_cast<double>(fillRock[0]);
                        dLayer = static_cast<double>(fillRock[1]);
                    }
                    else if (rock_layer[i] >= k_FirstLavaLayer && rock_layer[i] < k_FillLayer)
                    {
                        const std::array<float, 4>& lava = lavaRock[rock_layer[i] - k_FirstLavaLayer];
                        kLayer = static_cast<double>(lava[0]);
                        dLayer = static_cast<double>(lava[1]);
                    }
                    else
                    {
                        // Rock = (Thickness_m, Erodibility, TalusAngle_deg, Diffusivity).
                        const bool isFill = rock_layer[i] >= k_FirstLayeredFill;
                        const geo::StrataGpuLayer& layer =
                            model.Layers[isFill ? (rock_layer[i] - k_FirstLayeredFill) : rock_layer[i]];
                        kLayer = static_cast<double>(layer.Rock[1]);
                        dLayer = static_cast<double>(layer.Rock[3]);
                    }
                }

                const double kVal = std::max(riverK * static_cast<double>(k_mult_eff[i]) * kLayer, 1.0e-12);
                const double dVal = std::max(options.BaseDiffusivity * dLayer, 0.0);
                kEff.push_back(kVal);
                dEff.push_back(dVal);
                sumLogK += std::log(kVal);
                sumK += kVal;
                sumD += dVal;

                const double pBase = static_cast<double>(patch.Precip[i]);
                const double pEff = static_cast<double>(precip_eff[i]);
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

        if (riverK > 0.0 && landCells > 0)
        {
            const double kRelGeo = kGeoMean / riverK;

            if (kRelGeo < 0.30 || kRelGeo > 3.0)
            {
                warnings.push_back(std::format("K_eff geo-mean {:.3g} is {:.2f}x the river K (outside [0.3, 3.0])", kGeoMean, kRelGeo));
            }
        }

        if (uMax > 10.0)
        {
            warnings.push_back(std::format("U_max {:.2f} mm/yr > 10 mm/yr", uMax));
        }

        if (((options.LayerMask & k_LayerAmplify) != 0u) && fabToTectRatio > 3.0)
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

        if (patch.HasStrata)
        {
            std::cout << std::format("  rock ({} models):", patch.StrataModels.size());

            for (size_t family = 0u; family < familyCounts.size(); ++family)
            {
                if (familyCounts[family] > 0)
                {
                    std::cout << std::format(" {}={:.1f}%", k_RockFamilyNames[family], static_cast<double>(familyCounts[family]) * invLand * 100.0);
                }
            }

            std::cout << "\n";
        }

        for (const std::string& warn : warnings)
        {
            std::cout << std::format("  WARNING: {}\n", warn);
        }

        std::string familiesJson = "{";

        for (size_t family = 0u; family < familyCounts.size(); ++family)
        {
            familiesJson += std::format("{}\"{}\": {:.5f}", (family > 0u) ? ", " : "", k_RockFamilyNames[family], static_cast<double>(familyCounts[family]) * invLand);
        }

        familiesJson += "}";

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
            "  \"rock_family_fracs\": {},\n"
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
            familiesJson,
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

            const size_t wideCount = count & ~size_t{ 3u };

            for (size_t i = 0u; i < wideCount; i += 4u)
            {
                // the payload has no alignment, and Load needs none
                const double* values = reinterpret_cast<const double*>(payload + (i * sizeof(double)));
                math::DoubleVector::Load(values).StoreFloat(out_array.Values.data() + i);
            }

            for (size_t i = wideCount; i < count; ++i)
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

            const math::FloatVector8 zero = math::FloatVector8::Zero();
            const math::FloatVector8 one = math::FloatVector8::Replicate(1.0f);
            const math::IntVector8 none = math::IntVector8::Zero();
            const size_t wideCount = count & ~size_t{ 7u };

            for (size_t i = 0u; i < wideCount; i += 8u)
            {
                const uint8_t* flagBytes = reinterpret_cast<const uint8_t*>(payload + i);
                const math::IntVector8 flags = math::IntVector8::LoadBytes(flagBytes);
                math::Select(flags.CompareNotEqual(none), zero, one).Store(out_array.Values.data() + i);
            }

            for (size_t i = wideCount; i < count; ++i)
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

        if (name == "limestone" || name == "carbonate")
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

    bool LoadEruptions(const std::filesystem::path& path, std::vector<planet::erosion::Eruption>& out_eruptions)
    {
        out_eruptions.clear();

        if (!std::filesystem::exists(path))
        {
            return true;
        }

        std::vector<char> bytes;

        if (!ReadFileBytes(path, bytes))
        {
            return false;
        }

        const nlohmann::json root = nlohmann::json::parse(bytes.begin(), bytes.end(), nullptr, false);

        if (root.is_discarded() || !root.contains("eruptions") || !root["eruptions"].is_array())
        {
            return false;
        }

        for (const nlohmann::json& item : root["eruptions"])
        {
            const std::string kindName = item.value("kind", std::string{});
            const std::optional<planet::erosion::EruptionKind> kind = planet::erosion::ParseEruptionKind(kindName);

            if (!kind.has_value())
            {
                std::cerr << std::format("PlanetErosionPatch: unknown kind of eruption '{}'\n", kindName);
                return false;
            }

            out_eruptions.push_back(planet::erosion::Eruption
            {
                .Kind = *kind,
                .XM = item.value("x_m", 0.0),
                .YM = item.value("y_m", 0.0),
                .StartYr = 1.0e6 * item.value("start_my", 0.0),
                .EndYr = 1.0e6 * item.value("end_my", 0.0),
                .VolumeM3 = 1.0e9 * item.value("volume_km3", 0.0),
                .SinkM = item.value("sink_m", 0.0),
                .SinkRadiusM = 1000.0 * item.value("sink_radius_km", 0.0),
            });
        }

        return true;
    }

    geo::StrataLayer ReadLayer(const nlohmann::json& layer)
    {
        return geo::StrataLayer
        {
            .Thickness_m = layer.value("thickness_m", 50.0),
            .Erodibility = layer.value("erodibility", 1.0),
            .TalusAngle_deg = layer.value("talus_deg", 38.0),
            .Family = ParseRockFamily(layer.value("family", std::string{ "sandstone" })),
            .Color = layer.value("color", std::array<float, 3>{ 0.5f, 0.5f, 0.5f }),
            .Diffusivity = layer.value("diffusivity", 1.0),
            .ScreeAngle_deg = layer.value("scree_deg", 35.0),
            .BedThickness_m = layer.value("bed_m", 0.0),
            .BedContrast = layer.value("bed_contrast", 0.0),
        };
    }

    bool ReadStrataModel(const nlohmann::json& model, geo::StrataGpuModel& out_model)
    {
        const nlohmann::json layers = model.value("layers", nlohmann::json::array());
        const bool hasBands = model.contains("bands");
        const size_t mostLayers = geo::k_StrataMaxLayers - (hasBands ? 1u : 0u);

        if (layers.empty() || layers.size() > mostLayers)
        {
            return false;
        }

        const geo::StrataParams params
        {
            .FoldAxis = model.value("fold_axis", std::array<double, 2>{ 1.0, 0.0 }),
            .Dip = model.value("dip", std::array<double, 2>{ 0.0, 0.0 }),
            .Datum_m = model.value("datum_m", 0.0),
            .Shortening = model.value("shortening", 1.0),
            .Wavelength_m = model.value("wavelength_m", 10000.0),
            .Sharpness = model.value("sharpness", 0.0),
            .Phase_rad = model.value("phase_rad", 0.0),
            .WarpAmplitude_m = model.value("warp_amplitude_m", 0.0),
            .WarpWavelength_m = model.value("warp_wavelength_m", 10000.0),
            .PlungeVariation = model.value("plunge_variation", 0.0),
            .PlungeWavelength_m = model.value("plunge_wavelength_m", 20000.0),
            .FaultNormal = model.value("fault_normal", std::array<double, 2>{ 1.0, 0.0 }),
            .FaultSpacing_m = model.value("fault_spacing_m", 0.0),
            .FaultThrow_m = model.value("fault_throw_m", 0.0),
            .Seed = model.value("seed", 41u),
            .FaultSoftness = model.value("fault_softness", 0.0),
        };

        geo::StrataStack stack{};
        stack.HasBasement = model.value("has_basement", false);
        stack.BasementDepth_m = model.value("basement_depth_m", 3000.0);

        for (const nlohmann::json& layer : layers)
        {
            stack.Layers[stack.LayerCount] = ReadLayer(layer);
            ++stack.LayerCount;
        }

        if (model.contains("basement"))
        {
            stack.Basement = ReadLayer(model["basement"]);
        }

        if (hasBands)
        {
            const nlohmann::json& bands = model["bands"];
            stack.Bands.IsPresent = true;
            stack.Bands.Threshold = bands.value("threshold", 0.0);
            stack.Bands.Rock = ReadLayer(bands);
        }

        out_model = geo::PackStrataGpu(params, stack);
        return true;
    }

    bool LoadStrataJson(const std::filesystem::path& path,
                        std::vector<geo::StrataGpuModel>& out_models,
                        std::vector<int32_t>& out_stacks)
    {
        out_models.clear();
        out_stacks.clear();
        std::ifstream file{ path };
        const nlohmann::json root = nlohmann::json::parse(file, nullptr, false);

        if (!root.is_object())
        {
            return false;
        }

        const nlohmann::json single = nlohmann::json::array({ root });
        const nlohmann::json& models = root.contains("stacks") ? root["stacks"] : single;

        for (const nlohmann::json& model : models)
        {
            out_stacks.push_back(model.value("stack", 0));

            if (!ReadStrataModel(model, out_models.emplace_back()))
            {
                return false;
            }
        }

        return !out_models.empty();
    }

    bool IndexFillModels(std::span<const float> fill_stack_id,
                         std::span<const int32_t> stacks,
                         std::vector<uint32_t>& out_index)
    {
        out_index.assign(fill_stack_id.size(), 0u);
        int32_t lastStack = 0;
        uint32_t lastIndex = 0u;

        // scalar, exception (b): a search for each new stack, and most cells skip it
        for (size_t i = 0u; i < fill_stack_id.size(); ++i)
        {
            const int32_t stack = static_cast<int32_t>(fill_stack_id[i]);

            if (stack != lastStack)
            {
                const auto place = std::ranges::find(stacks, stack);

                if (stack != 0 && place == stacks.end())
                {
                    return false;
                }

                lastStack = stack;
                lastIndex = (stack == 0) ? 0u : (1u + static_cast<uint32_t>(place - stacks.begin()));
            }

            out_index[i] = lastIndex;
        }

        return true;
    }

    bool IndexStrataModels(std::span<const float> stack_id, std::span<const int32_t> stacks, std::vector<uint32_t>& out_index)
    {
        out_index.assign(stack_id.size(), 0u);

        if (stacks.size() < 2u)
        {
            return true;
        }

        foundation::DenseHashMap<int32_t, uint32_t> indexOf;

        for (size_t i = 0u; i < stacks.size(); ++i)
        {
            indexOf.emplace(stacks[i], static_cast<uint32_t>(i));
        }

        for (size_t i = 0u; i < stack_id.size(); ++i)
        {
            const auto place = indexOf.find(static_cast<int32_t>(stack_id[i]));

            if (place == indexOf.end())
            {
                return false;
            }

            out_index[i] = place->second;
        }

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
