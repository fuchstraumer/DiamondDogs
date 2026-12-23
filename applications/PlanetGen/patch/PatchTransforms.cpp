#include "PatchTransforms.hpp"
#include "BasinRim.hpp"
#include "ContinuumArchive.hpp"
#include "PatchTypes.hpp"
#include "containers/SmallVector.hpp"
#include "geo/Healpix.hpp"
#include "geo/Strata.hpp"
#include "math/Math.hpp"
#include "math/MathDouble.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <expected>
#include <filesystem>
#include <fstream>
#include <functional>
#include <ios>
#include <limits>
#include <nlohmann/json.hpp>
#include <numbers>
#include <optional>
#include <queue>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
    constexpr double k_EarthRadiusKm{ 6371.0 };
    constexpr double k_DegToRad{ std::numbers::pi / 180.0 };
    constexpr double k_RadToDeg{ 180.0 / std::numbers::pi };
    constexpr double k_DamageWeakest{ 2.0 };
    constexpr double k_DamageFull{ 0.5 };
    constexpr double k_BasaltHardest{ 0.3 };
    constexpr double k_BasaltFullKm{ 1.0 };
    constexpr float k_DefaultSeaBasinThickKm{ 20.0f };

    struct TangentBasis
    {
        math::Double3 Center;
        math::Double3 East;
        math::Double3 North;
    };

    struct BilinearStencil
    {
        std::array<int32_t, 4> Indices;
        std::array<float, 4> Weights;
        int32_t Count;
    };

    [[nodiscard]] double DefaultFamilyK(std::string_view name) noexcept;
    [[nodiscard]] double FamilyFoldSusceptibility(std::string_view name) noexcept;
    [[nodiscard]] double FamilyFoldWavelengthKm(std::string_view name) noexcept;
    bool ReadFloatFrame(const std::filesystem::path& file_path,
                        int32_t frame_index,
                        int32_t cell_count,
                        int32_t stride,
                        std::vector<float>& out_values);
    bool ReadChannelFrame(const std::optional<planet::patch::ContinuumArchiveReader>& archive,
                          const std::filesystem::path& run_dir,
                          std::string_view channel_name,
                          const std::filesystem::path& legacy_file,
                          int32_t frame_index,
                          int32_t cell_count,
                          int32_t stride,
                          std::vector<float>& out_values);
    [[nodiscard]] TangentBasis BuildTangentBasis(double center_lat_deg, double center_lon_deg) noexcept;
    [[nodiscard]] BilinearStencil MakeHealpixStencil(const math::Double3& dir, uint32_t order) noexcept;
    [[nodiscard]] std::vector<float> GaussianBlur2D(std::span<const float> src,
                                                    int32_t width,
                                                    int32_t height,
                                                    double sigma_px);
    [[nodiscard]] std::vector<float> SampleScalarField(std::span<const float> sphere_values,
                                                       std::span<const BilinearStencil> stencils,
                                                       int32_t width,
                                                       int32_t height,
                                                       double sigma_px);
    [[nodiscard]] float Percentile(std::vector<float> values, double fraction);
    [[nodiscard]] float Smoothstep(float edge0, float edge1, float x) noexcept;
}

namespace planet::patch
{
    
    PatchResult<ContinuumFrameData> LoadContinuumFrame(const std::filesystem::path& run_dir,
                                                       int32_t frame_index,
                                                       double target_t_my)
    {
        const std::filesystem::path metaPath = run_dir / "raw_frames.json";
        std::ifstream metaFile{ metaPath };

        if (!metaFile.is_open())
        {
            return std::unexpected(PatchError::IoError);
        }

        const nlohmann::json meta = nlohmann::json::parse(metaFile, nullptr, false);

        if (meta.is_discarded() || !meta.is_object())
        {
            return std::unexpected(PatchError::InvalidMetadata);
        }

        if (!meta.contains("order") || !meta.contains("cells") || !meta.contains("frames") || !meta["frames"].is_array())
        {
            return std::unexpected(PatchError::InvalidMetadata);
        }

        const nlohmann::json& framesJson = meta["frames"];
        const int32_t frameCount = static_cast<int32_t>(framesJson.size());

        if (frameCount < 2)
        {
            return std::unexpected(PatchError::InvalidFrame);
        }

        int32_t chosenFrame = frame_index;

        if (chosenFrame < 0)
        {
            double bestDist = std::numeric_limits<double>::infinity();

            for (int32_t i = 0; i < frameCount; ++i)
            {
                const double tMy = framesJson[static_cast<size_t>(i)].value("t_my", 0.0);
                const double dist = std::abs(tMy - target_t_my);

                if (dist < bestDist)
                {
                    bestDist = dist;
                    chosenFrame = i;
                }
            }
        }

        if (chosenFrame <= 0 || chosenFrame >= frameCount)
        {
            return std::unexpected(PatchError::InvalidFrame);
        }

        ContinuumFrameData out{};
        out.Order = meta["order"].get<uint32_t>();
        out.CellCount = meta["cells"].get<int32_t>();
        out.FrameIndex = chosenFrame;

        if (out.CellCount <= 0 || static_cast<uint64_t>(out.CellCount) != geo::HealpixPixelCount(out.Order))
        {
            return std::unexpected(PatchError::InvalidDimensions);
        }

        const double tNow = framesJson[static_cast<size_t>(chosenFrame)].value("t_my", 0.0);
        const double tPrev = framesJson[static_cast<size_t>(chosenFrame - 1)].value("t_my", 0.0);
        const double seaNow = framesJson[static_cast<size_t>(chosenFrame)].value("sea_level_km", -0.5);
        const double seaPrev = framesJson[static_cast<size_t>(chosenFrame - 1)].value("sea_level_km", -0.5);

        out.TimeMy = tNow;
        out.DtMy = std::max(tNow - tPrev, 1e-6);
        out.SeaLevelKm = seaNow;
        out.CellKm = std::sqrt((4.0 * std::numbers::pi * k_EarthRadiusKm * k_EarthRadiusKm) / static_cast<double>(out.CellCount));

        std::optional<ContinuumArchiveReader> archive;
        std::filesystem::path archivePath;

        if (meta.contains("archive_file") && meta["archive_file"].is_string())
        {
            archivePath = run_dir / meta["archive_file"].get<std::string>();
        }
        else if (std::filesystem::exists(run_dir / "continuum.pcon"))
        {
            archivePath = run_dir / "continuum.pcon";
        }

        if (!archivePath.empty())
        {
            std::expected<ContinuumArchiveReader, PconError> opened = ContinuumArchiveReader::Open(archivePath);

            if (!opened.has_value())
            {
                return std::unexpected(PatchError::IoError);
            }

            archive = std::move(*opened);
        }

        // Load T (required)
        if (!ReadChannelFrame(archive, run_dir, "T", "T_frames.f32", chosenFrame, out.CellCount, 1, out.ThicknessKm))
        {
            return std::unexpected(PatchError::MissingField);
        }

        // Load elevation (prefer unified elevation, fall back to Airy + ocean_elev + flexure + dyn_topo)
        std::vector<float> elevNow;
        std::vector<float> elevPrev;
        std::vector<float> elevNext;
        const bool hasNext = chosenFrame + 1 < frameCount;
        const bool hasElevInArchive = archive.has_value() && archive->FindChannel("elevation").has_value();
        const bool hasElevMeta = meta.contains("elevation_file") && meta["elevation_file"].is_string();

        if (hasElevInArchive || (!archive.has_value() && hasElevMeta))
        {
            const std::filesystem::path elevFile = hasElevMeta ? meta["elevation_file"].get<std::string>() : "elevation_frames.f32";

            if (!ReadChannelFrame(archive, run_dir, "elevation", elevFile, chosenFrame, out.CellCount, 1, elevNow) ||
                !ReadChannelFrame(archive, run_dir, "elevation", elevFile, chosenFrame - 1, out.CellCount, 1, elevPrev) ||
                (hasNext && !ReadChannelFrame(archive, run_dir, "elevation", elevFile, chosenFrame + 1, out.CellCount, 1, elevNext)))
            {
                return std::unexpected(PatchError::MissingField);
            }
        }
        else
        {
            std::vector<float> tPrevVec;

            if (!ReadChannelFrame(archive, run_dir, "T", "T_frames.f32", chosenFrame - 1, out.CellCount, 1, tPrevVec))
            {
                return std::unexpected(PatchError::MissingField);
            }

            const nlohmann::json elevCfg = meta.value("elevation", nlohmann::json::object());
            const double t0Km = elevCfg.value("t0_km", 36.0);
            const double elevPerT = elevCfg.value("elev_per_t", 1.0 - (2800.0 / 3300.0));
            const double oceanFloorKm = elevCfg.value("ocean_floor_km", -4.0);
            const double oceanBlendKm = meta.value("ocean_blend_km", 20.0);

            std::vector<float> oceanNow;
            std::vector<float> oceanPrev;
            const std::filesystem::path oceanFile = (meta.contains("ocean_elev_file") && meta["ocean_elev_file"].is_string())
                ? meta["ocean_elev_file"].get<std::string>()
                : "ocean_elev_frames.f32";
            const bool hasOceanElev =
                (archive.has_value() ? archive->FindChannel("ocean_elev").has_value() : (meta.contains("ocean_elev_file") && meta["ocean_elev_file"].is_string())) &&
                ReadChannelFrame(archive, run_dir, "ocean_elev", oceanFile, chosenFrame, out.CellCount, 1, oceanNow) &&
                ReadChannelFrame(archive, run_dir, "ocean_elev", oceanFile, chosenFrame - 1, out.CellCount, 1, oceanPrev);

            std::vector<float> flexNow;
            std::vector<float> flexPrev;
            const std::filesystem::path flexFile = (meta.contains("flexure_offset_file") && meta["flexure_offset_file"].is_string())
                ? meta["flexure_offset_file"].get<std::string>()
                : "flexure_offset_frames.f32";
            const bool hasFlex =
                (archive.has_value() ? archive->FindChannel("flexure_offset").has_value() : (meta.contains("flexure_offset_file") && meta["flexure_offset_file"].is_string())) &&
                ReadChannelFrame(archive, run_dir, "flexure_offset", flexFile, chosenFrame, out.CellCount, 1, flexNow) &&
                ReadChannelFrame(archive, run_dir, "flexure_offset", flexFile, chosenFrame - 1, out.CellCount, 1, flexPrev);

            std::vector<float> dynNow;
            std::vector<float> dynPrev;
            const std::filesystem::path dynFile = (meta.contains("dynamic_topo_file") && meta["dynamic_topo_file"].is_string())
                ? meta["dynamic_topo_file"].get<std::string>()
                : "dynamic_topo_frames.f32";
            const bool hasDyn =
                (archive.has_value() ? archive->FindChannel("dynamic_topo").has_value() : (meta.contains("dynamic_topo_file") && meta["dynamic_topo_file"].is_string())) &&
                ReadChannelFrame(archive, run_dir, "dynamic_topo", dynFile, chosenFrame, out.CellCount, 1, dynNow) &&
                ReadChannelFrame(archive, run_dir, "dynamic_topo", dynFile, chosenFrame - 1, out.CellCount, 1, dynPrev);

            elevNow.resize(static_cast<size_t>(out.CellCount));
            elevPrev.resize(static_cast<size_t>(out.CellCount));

            for (int32_t i = 0; i < out.CellCount; ++i)
            {
                const size_t idx = static_cast<size_t>(i);
                const double tA = static_cast<double>(out.ThicknessKm[idx]);
                const double tB = static_cast<double>(tPrevVec[idx]);
                const double airyA = (tA - t0Km) * elevPerT;
                const double airyB = (tB - t0Km) * elevPerT;
                const double ocA = hasOceanElev ? static_cast<double>(oceanNow[idx]) : oceanFloorKm;
                const double ocB = hasOceanElev ? static_cast<double>(oceanPrev[idx]) : oceanFloorKm;
                const double bA = static_cast<double>(Smoothstep(0.0f, static_cast<float>(oceanBlendKm), static_cast<float>(tA)));
                const double bB = static_cast<double>(Smoothstep(0.0f, static_cast<float>(oceanBlendKm), static_cast<float>(tB)));
                double hA = ((ocA + tA * elevPerT) * (1.0 - bA)) + (airyA * bA);
                double hB = ((ocB + tB * elevPerT) * (1.0 - bB)) + (airyB * bB);

                if (hasFlex)
                {
                    hA += static_cast<double>(flexNow[idx]);
                    hB += static_cast<double>(flexPrev[idx]);
                }

                if (hasDyn)
                {
                    hA += static_cast<double>(dynNow[idx]);
                    hB += static_cast<double>(dynPrev[idx]);
                }

                elevNow[idx] = static_cast<float>(hA);
                elevPrev[idx] = static_cast<float>(hB);
            }
        }

        out.ElevationAboveSeaKm.resize(static_cast<size_t>(out.CellCount));
        out.UpliftMmYr.resize(static_cast<size_t>(out.CellCount));

        

        {
            int32_t i = 0;
            const math::Vector seaNowV{ static_cast<float>(seaNow) };
            const math::Vector seaPrevV{ static_cast<float>(seaPrev) };
            const math::Vector invDtV{ static_cast<float>(1.0 / out.DtMy) };
            const math::Vector zeroV{ 0.0f };

            for (; i + 4 <= out.CellCount; i += 4)
            {
                const math::Vector hNowV = math::Vector::Load(elevNow.data() + i) - seaNowV;
                const math::Vector hPrevV = math::Vector::Load(elevPrev.data() + i) - seaPrevV;
                const math::Vector rateV = (hNowV - hPrevV) * invDtV;
                const math::VectorMask landMask = hNowV.CompareGreater(zeroV);
                const math::Vector upliftV = math::Select(landMask, zeroV, rateV);
                hNowV.Store(out.ElevationAboveSeaKm.data() + i);
                upliftV.Store(out.UpliftMmYr.data() + i);
            }

            for (; i < out.CellCount; ++i)
            {
                const size_t idx = static_cast<size_t>(i);
                const float hNow = elevNow[idx] - static_cast<float>(seaNow);
                const float hPrev = elevPrev[idx] - static_cast<float>(seaPrev);
                out.ElevationAboveSeaKm[idx] = hNow;
                out.UpliftMmYr[idx] = (hNow > 0.0f) ? ((hNow - hPrev) / static_cast<float>(out.DtMy)) : 0.0f;
            }
        }

        if (!elevNext.empty())
        {
            const nlohmann::json& nextJson = framesJson[static_cast<size_t>(chosenFrame + 1)];
            const float seaRise = static_cast<float>(nextJson.value("sea_level_km", -0.5) - seaNow);
            const float invNextMy = static_cast<float>(1.0 / std::max(nextJson.value("t_my", 0.0) - tNow, 1.0e-6));

            for (size_t i = 0u; i < elevNext.size(); ++i)
            {
                elevNext[i] = (elevNext[i] - elevNow[i] - seaRise) * invNextMy;
            }

            KeepLastingUplift(elevNext, out.UpliftMmYr);
        }

        // Damage & rock family -> KMult
        std::vector<float> damage;
        const bool hasDamage = ReadChannelFrame(archive, run_dir, "damage", "damage_frames.f32", chosenFrame, out.CellCount, 1, damage);

        const bool hasRockFamilies = meta.contains("rock_families") && meta["rock_families"].is_array();
        const bool hasRockFile = meta.contains("rock_family_file") && meta["rock_family_file"].is_string();
        const bool hasRockInArchive = archive.has_value() && archive->FindChannel("rock_family").has_value();

        if (hasRockFamilies && (hasRockInArchive || (!archive.has_value() && hasRockFile)))
        {
            const nlohmann::json& famsJson = meta["rock_families"];
            out.RockFamilyCount = static_cast<int32_t>(famsJson.size());
            out.RockFamilyNames.reserve(static_cast<size_t>(out.RockFamilyCount));

            for (int32_t f = 0; f < out.RockFamilyCount; ++f)
            {
                out.RockFamilyNames.push_back(famsJson[static_cast<size_t>(f)].get<std::string>());
            }

            const std::filesystem::path rfFile = hasRockFile ? meta["rock_family_file"].get<std::string>() : "rock_family_frames.f32";

            if (!ReadChannelFrame(archive, run_dir, "rock_family", rfFile, chosenFrame, out.CellCount, out.RockFamilyCount, out.RockFamilyWeights))
            {
                out.RockFamilyCount = 0;
                out.RockFamilyNames.clear();
                out.RockFamilyWeights.clear();
            }
        }

        const std::filesystem::path lipFile = (meta.contains("lip_file") && meta["lip_file"].is_string())
            ? meta["lip_file"].get<std::string>()
            : "lip_frames.f32";
        ReadChannelFrame(archive, run_dir, "lip", lipFile, chosenFrame, out.CellCount, 1, out.LipKm);

        out.KMult.resize(static_cast<size_t>(out.CellCount), 1.0f);
        foundation::SmallVector<double, 16> famK;
        famK.resize(static_cast<size_t>(out.RockFamilyCount), 1.0);

        for (int32_t f = 0; f < out.RockFamilyCount; ++f)
        {
            famK[static_cast<size_t>(f)] = DefaultFamilyK(out.RockFamilyNames[static_cast<size_t>(f)]);
        }

        for (int32_t i = 0; i < out.CellCount; ++i)
        {
            const size_t idx = static_cast<size_t>(i);
            const double tVal = static_cast<double>(out.ThicknessKm[idx]);
            double dmgMult = 1.0;

            if (hasDamage && tVal > 1e-6)
            {
                const double dmgFrac = std::clamp((static_cast<double>(damage[idx]) / tVal) / k_DamageFull, 0.0, 1.0);
                dmgMult = 1.0 + ((k_DamageWeakest - 1.0) * dmgFrac);
            }

            if (out.RockFamilyCount > 0)
            {
                double wSum = 0.0;
                double kAcc = 0.0;
                const size_t base = idx * static_cast<size_t>(out.RockFamilyCount);

                for (int32_t f = 0; f < out.RockFamilyCount; ++f)
                {
                    const double w = static_cast<double>(out.RockFamilyWeights[base + static_cast<size_t>(f)]);
                    wSum += w;
                    kAcc += w * famK[static_cast<size_t>(f)];
                }

                const double baseK = (wSum > 1e-6) ? (kAcc / wSum) : 1.0;
                out.KMult[idx] = static_cast<float>(baseK * dmgMult);
            }
            else
            {
                double kVal = dmgMult;

                if (!out.LipKm.empty())
                {
                    const double lipFrac = std::clamp(static_cast<double>(out.LipKm[idx]) / k_BasaltFullKm, 0.0, 1.0);
                    kVal *= (1.0 + (k_BasaltHardest - 1.0) * lipFrac);
                }

                out.KMult[idx] = static_cast<float>(kVal);
            }
        }

        // Optional structural & tectonic layers
        if ((archive.has_value() && archive->FindChannel("fold_shortening").has_value()) ||
            (!archive.has_value() && meta.contains("fold_shortening_file") && meta["fold_shortening_file"].is_string()))
        {
            const std::filesystem::path fsFile = (meta.contains("fold_shortening_file") && meta["fold_shortening_file"].is_string())
                ? meta["fold_shortening_file"].get<std::string>()
                : "fold_shortening_frames.f32";
            ReadChannelFrame(archive, run_dir, "fold_shortening", fsFile, chosenFrame, out.CellCount, 1, out.FoldShortening);
        }

        if ((archive.has_value() && archive->FindChannel("fold_strike").has_value()) ||
            (!archive.has_value() && meta.contains("fold_strike_file") && meta["fold_strike_file"].is_string()))
        {
            const std::filesystem::path fstFile = (meta.contains("fold_strike_file") && meta["fold_strike_file"].is_string())
                ? meta["fold_strike_file"].get<std::string>()
                : "fold_strike_frames.f32";
            ReadChannelFrame(archive, run_dir, "fold_strike", fstFile, chosenFrame, out.CellCount, 3, out.FoldStrikeXyz);
        }

        ReadChannelFrame(archive, run_dir, "edot", "edot_frames.f32", chosenFrame, out.CellCount, 1, out.EdotPerMy);

        std::vector<float> volcPrev;

        if (ReadChannelFrame(archive, run_dir, "volc", "volc_frames.f32", chosenFrame, out.CellCount, 1, out.VolcKm) &&
            ReadChannelFrame(archive, run_dir, "volc", "volc_frames.f32", chosenFrame - 1, out.CellCount, 1, volcPrev))
        {
            out.VolcGrowthKmMy.resize(static_cast<size_t>(out.CellCount));

            for (int32_t i = 0; i < out.CellCount; ++i)
            {
                const size_t idx = static_cast<size_t>(i);
                out.VolcGrowthKmMy[idx] = static_cast<float>((static_cast<double>(out.VolcKm[idx]) - static_cast<double>(volcPrev[idx])) / out.DtMy);
            }
        }

        if ((archive.has_value() && archive->FindChannel("basin_fill").has_value()) ||
            (!archive.has_value() && meta.contains("basin_fill_file") && meta["basin_fill_file"].is_string()))
        {
            const std::filesystem::path bfFile = (meta.contains("basin_fill_file") && meta["basin_fill_file"].is_string())
                ? meta["basin_fill_file"].get<std::string>()
                : "basin_fill_frames.f32";
            ReadChannelFrame(archive, run_dir, "basin_fill", bfFile, chosenFrame, out.CellCount, 1, out.BasinFillKm);
        }

        if ((archive.has_value() && archive->FindChannel("peak_burial").has_value()) ||
            (!archive.has_value() && meta.contains("peak_burial_file") && meta["peak_burial_file"].is_string()))
        {
            std::vector<float> peakBurial;
            const std::filesystem::path pbFile = (meta.contains("peak_burial_file") && meta["peak_burial_file"].is_string())
                ? meta["peak_burial_file"].get<std::string>()
                : "peak_burial_frames.f32";

            if (ReadChannelFrame(archive, run_dir, "peak_burial", pbFile, chosenFrame, out.CellCount, 1, peakBurial))
            {
                out.ExhumationKm.resize(static_cast<size_t>(out.CellCount));

                for (int32_t i = 0; i < out.CellCount; ++i)
                {
                    const size_t idx = static_cast<size_t>(i);
                    out.ExhumationKm[idx] = std::max(peakBurial[idx] - out.ThicknessKm[idx], 0.0f);
                }
            }
        }

        if ((archive.has_value() && archive->FindChannel("terrane_id").has_value()) ||
            (!archive.has_value() && meta.contains("terrane_id_file") && meta["terrane_id_file"].is_string()))
        {
            const std::filesystem::path tidFile = (meta.contains("terrane_id_file") && meta["terrane_id_file"].is_string())
                ? meta["terrane_id_file"].get<std::string>()
                : "terrane_id_frames.f32";
            ReadChannelFrame(archive, run_dir, "terrane_id", tidFile, chosenFrame, out.CellCount, 1, out.TerraneId);
        }

        if ((archive.has_value() && archive->FindChannel("depression_depth").has_value()) ||
            (!archive.has_value() && meta.contains("depression_depth_file") && meta["depression_depth_file"].is_string()))
        {
            const std::filesystem::path ddFile = (meta.contains("depression_depth_file") && meta["depression_depth_file"].is_string())
                ? meta["depression_depth_file"].get<std::string>()
                : "depression_depth_frames.f32";
            ReadChannelFrame(archive, run_dir, "depression_depth", ddFile, chosenFrame, out.CellCount, 1, out.DepressionDepthKm);
        }

        return out;
    }

    ConnectedOceanStats FloodConnectedOceanSphere(uint32_t healpix_order,
                                                  std::span<const float> thickness_km,
                                                  std::span<const float> elev_above_sea_km,
                                                  float sea_basin_thick_km,
                                                  std::vector<uint8_t>& out_connected_ocean)
    {
        const int32_t cellCount = static_cast<int32_t>(elev_above_sea_km.size());
        out_connected_ocean.assign(static_cast<size_t>(cellCount), 0u);
        ConnectedOceanStats stats{};

        if (cellCount <= 0 || static_cast<uint64_t>(cellCount) != geo::HealpixPixelCount(healpix_order))
        {
            return stats;
        }

        std::deque<int32_t> queue;
        int32_t lowestCell = -1;
        float lowestElev = 0.0f;

        for (int32_t i = 0; i < cellCount; ++i)
        {
            const float h = elev_above_sea_km[static_cast<size_t>(i)];

            if (h >= 0.0f)
            {
                continue;
            }

            ++stats.TotalBelowSeaCells;

            if (lowestCell < 0 || h < lowestElev)
            {
                lowestCell = i;
                lowestElev = h;
            }

            const bool isOceanicCrust = thickness_km.empty() ||
                (thickness_km[static_cast<size_t>(i)] <= sea_basin_thick_km);

            if (isOceanicCrust)
            {
                out_connected_ocean[static_cast<size_t>(i)] = 1u;
                queue.push_back(i);
            }
        }

        // Fallback when no thin-crust ocean cell exists: seed from the lowest below-sea cell.
        if (queue.empty() && lowestCell >= 0)
        {
            out_connected_ocean[static_cast<size_t>(lowestCell)] = 1u;
            queue.push_back(lowestCell);
        }

        while (!queue.empty())
        {
            const int32_t cur = queue.front();
            queue.pop_front();
            ++stats.ConnectedOceanCells;

            const std::array<int64_t, 8> nbrs = geo::HealpixNeighbors8(static_cast<uint64_t>(cur), healpix_order);

            for (int32_t k = 0; k < 8; ++k)
            {
                const int64_t nb = nbrs[static_cast<size_t>(k)];

                if (nb < 0 || nb >= static_cast<int64_t>(cellCount))
                {
                    continue;
                }

                const size_t nbIdx = static_cast<size_t>(nb);

                if (out_connected_ocean[nbIdx] == 0u && elev_above_sea_km[nbIdx] < 0.0f)
                {
                    out_connected_ocean[nbIdx] = 1u;
                    queue.push_back(static_cast<int32_t>(nb));
                }
            }
        }

        stats.EnclosedBasinCells = stats.TotalBelowSeaCells - stats.ConnectedOceanCells;
        return stats;
    }

    void KeepLastingUplift(std::span<const float> next_rate, std::span<float> io_uplift)
    {
        for (size_t i = 0u; i < io_uplift.size(); ++i)
        {
            const float last = io_uplift[i];
            const float next = next_rate[i];
            const float smaller = (std::abs(next) < std::abs(last)) ? next : last;
            io_uplift[i] = (last * next > 0.0f) ? smaller : 0.0f;
        }
    }

    void GrowOceanToShore(int32_t width,
                          int32_t height,
                          std::span<const float> start_m,
                          int32_t reach_px,
                          std::span<float> io_ocean)
    {
        const size_t cellCount = static_cast<size_t>(width) * static_cast<size_t>(height);

        if (width <= 0 || height <= 0 || start_m.size() != cellCount || io_ocean.size() != cellCount)
        {
            return;
        }

        // edge neighbours first
        constexpr std::array<int32_t, 8> k_Dx{ -1, 1, 0, 0, -1, 1, -1, 1 };
        constexpr std::array<int32_t, 8> k_Dy{ 0, 0, -1, 1, -1, -1, 1, 1 };
        std::vector<int32_t> front;
        std::vector<int32_t> next;

        for (size_t i = 0u; i < cellCount; ++i)
        {
            if (io_ocean[i] > 0.5f)
            {
                front.push_back(static_cast<int32_t>(i));
            }
        }

        for (int32_t step = 0; step < reach_px && !front.empty(); ++step)
        {
            // steps with 4 and with 8 neighbours take turns, so the reach is nearly a circle
            const size_t neighborCount = (step % 2 == 0) ? 4u : 8u;
            next.clear();

            for (const int32_t cell : front)
            {
                const int32_t x = cell % width;
                const int32_t y = cell / width;
                bool isOpen = false;

                for (size_t k = 0u; k < k_Dx.size(); ++k)
                {
                    const int32_t nx = x + k_Dx[k];
                    const int32_t ny = y + k_Dy[k];

                    if (nx < 0 || ny < 0 || nx >= width || ny >= height)
                    {
                        continue;
                    }

                    const size_t other = (static_cast<size_t>(ny) * static_cast<size_t>(width)) + static_cast<size_t>(nx);

                    if (io_ocean[other] > 0.5f || start_m[other] > 0.0f)
                    {
                        continue;
                    }

                    if (k < neighborCount)
                    {
                        io_ocean[other] = 1.0f;
                        next.push_back(static_cast<int32_t>(other));
                    }
                    else
                    {
                        isOpen = true;
                    }
                }

                // a corner that this step skipped waits for the next one
                if (isOpen)
                {
                    next.push_back(cell);
                }
            }

            std::swap(front, next);
        }
    }

    ConnectedOceanStats FloodConnectedOceanPatch(int32_t width,
                                                 int32_t height,
                                                 std::span<const float> ocean_mask,
                                                 std::vector<float>& out_connected_ocean)
    {
        const int32_t cellCount = width * height;
        out_connected_ocean.assign(static_cast<size_t>(cellCount), 0.0f);
        ConnectedOceanStats stats{};

        if (width <= 0 || height <= 0 || static_cast<int32_t>(ocean_mask.size()) != cellCount)
        {
            return stats;
        }

        std::vector<uint8_t> visited(static_cast<size_t>(cellCount), 0u);
        std::deque<int32_t> queue;

        for (int32_t i = 0; i < cellCount; ++i)
        {
            if (ocean_mask[static_cast<size_t>(i)] > 0.5f)
            {
                ++stats.TotalBelowSeaCells;
            }
        }

        for (int32_t x = 0; x < width; ++x)
        {
            const int32_t topIdx = x;
            const int32_t botIdx = (height - 1) * width + x;

            if (ocean_mask[static_cast<size_t>(topIdx)] > 0.5f && visited[static_cast<size_t>(topIdx)] == 0u)
            {
                visited[static_cast<size_t>(topIdx)] = 1u;
                queue.push_back(topIdx);
            }

            if (ocean_mask[static_cast<size_t>(botIdx)] > 0.5f && visited[static_cast<size_t>(botIdx)] == 0u)
            {
                visited[static_cast<size_t>(botIdx)] = 1u;
                queue.push_back(botIdx);
            }
        }

        for (int32_t y = 1; y < height - 1; ++y)
        {
            const int32_t leftIdx = y * width;
            const int32_t rightIdx = y * width + (width - 1);

            if (ocean_mask[static_cast<size_t>(leftIdx)] > 0.5f && visited[static_cast<size_t>(leftIdx)] == 0u)
            {
                visited[static_cast<size_t>(leftIdx)] = 1u;
                queue.push_back(leftIdx);
            }

            if (ocean_mask[static_cast<size_t>(rightIdx)] > 0.5f && visited[static_cast<size_t>(rightIdx)] == 0u)
            {
                visited[static_cast<size_t>(rightIdx)] = 1u;
                queue.push_back(rightIdx);
            }
        }

        constexpr std::array<int32_t, 4> k_Dx{ -1, 1, 0, 0 };
        constexpr std::array<int32_t, 4> k_Dy{ 0, 0, -1, 1 };

        while (!queue.empty())
        {
            const int32_t cur = queue.front();
            queue.pop_front();
            out_connected_ocean[static_cast<size_t>(cur)] = 1.0f;
            ++stats.ConnectedOceanCells;

            const int32_t cx = cur % width;
            const int32_t cy = cur / width;

            for (int32_t k = 0; k < 4; ++k)
            {
                const int32_t nx = cx + k_Dx[static_cast<size_t>(k)];
                const int32_t ny = cy + k_Dy[static_cast<size_t>(k)];

                if (nx < 0 || nx >= width || ny < 0 || ny >= height)
                {
                    continue;
                }

                const int32_t nIdx = ny * width + nx;

                if (visited[static_cast<size_t>(nIdx)] == 0u && ocean_mask[static_cast<size_t>(nIdx)] > 0.5f)
                {
                    visited[static_cast<size_t>(nIdx)] = 1u;
                    queue.push_back(nIdx);
                }
            }
        }

        stats.EnclosedBasinCells = stats.TotalBelowSeaCells - stats.ConnectedOceanCells;
        return stats;
    }

    PatchResult<PatchGrid2D> SampleGnomonicPatch(const ContinuumFrameData& frame,
                                                 const PatchGridSpec& spec)
    {
        if (spec.InnerPx <= 0 || spec.MarginPx < 0 || spec.SizeKm <= 0.0 || frame.CellCount <= 0)
        {
            return std::unexpected(PatchError::InvalidDimensions);
        }

        const int32_t fullPx = spec.InnerPx + 2 * spec.MarginPx;
        const double dxKm = spec.SizeKm / static_cast<double>(spec.InnerPx);
        const double dxM = dxKm * 1000.0;
        const double sigmaPx = 0.5 * frame.CellKm / dxKm;
        const int32_t cellCount = fullPx * fullPx;

        PatchGrid2D patch{};
        patch.Width = fullPx;
        patch.Height = fullPx;
        patch.MarginPx = spec.MarginPx;
        patch.DxM = dxM;
        patch.CenterLatDeg = spec.CenterLatDeg;
        patch.CenterLonDeg = spec.CenterLonDeg;
        patch.TimeMy = frame.TimeMy;

        patch.LatDeg.resize(static_cast<size_t>(cellCount));
        patch.LonDeg.resize(static_cast<size_t>(cellCount));
        std::vector<BilinearStencil> stencils(static_cast<size_t>(cellCount));
        std::vector<int32_t> nearestPix(static_cast<size_t>(cellCount));

        const TangentBasis basis = BuildTangentBasis(spec.CenterLatDeg, spec.CenterLonDeg);
        const double halfCenter = 0.5 * static_cast<double>(fullPx - 1);
        const double invEarthR = 1.0 / k_EarthRadiusKm;
        const math::DoubleVector3x4 center4 = math::DoubleVector3x4::Replicate(basis.Center);
        const math::DoubleVector3x4 east4 = math::DoubleVector3x4::Replicate(basis.East);
        const math::DoubleVector3x4 north4 = math::DoubleVector3x4::Replicate(basis.North);

        for (int32_t row = 0; row < fullPx; ++row)
        {
            const double gy = -(static_cast<double>(row) - halfCenter) * dxKm * invEarthR;
            const math::DoubleVector3x4 rowOrigin = north4.MultiplyAdd(math::DoubleVector{ gy }, center4);
            int32_t col = 0;

            for (; col + 4 <= fullPx; col += 4)
            {
                const math::DoubleVector gx4{
                    (static_cast<double>(col + 0) - halfCenter) * dxKm * invEarthR,
                    (static_cast<double>(col + 1) - halfCenter) * dxKm * invEarthR,
                    (static_cast<double>(col + 2) - halfCenter) * dxKm * invEarthR,
                    (static_cast<double>(col + 3) - halfCenter) * dxKm * invEarthR,
                };
                const math::DoubleVector3x4 dirs = east4.MultiplyAdd(gx4, rowOrigin).Normalize();
                std::array<double, 4> dxArr{};
                std::array<double, 4> dyArr{};
                std::array<double, 4> dzArr{};
                dirs.x.Store(dxArr.data());
                dirs.y.Store(dyArr.data());
                dirs.z.Store(dzArr.data());

                for (int32_t lane = 0; lane < 4; ++lane)
                {
                    const math::Double3 dir{ dxArr[static_cast<size_t>(lane)], dyArr[static_cast<size_t>(lane)], dzArr[static_cast<size_t>(lane)] };
                    const size_t idx = static_cast<size_t>(row * fullPx + col + lane);
                    patch.LatDeg[idx] = static_cast<float>(std::asin(std::clamp(dir.z, -1.0, 1.0)) * k_RadToDeg);
                    patch.LonDeg[idx] = static_cast<float>(std::atan2(dir.y, dir.x) * k_RadToDeg);
                    stencils[idx] = MakeHealpixStencil(dir, frame.Order);
                    nearestPix[idx] = static_cast<int32_t>(geo::HealpixNestedIndex(dir, frame.Order));
                }
            }

            for (; col < fullPx; ++col)
            {
                const double gx = (static_cast<double>(col) - halfCenter) * dxKm * invEarthR;
                const math::Double3 rawDir{
                    basis.Center.x + gx * basis.East.x + gy * basis.North.x,
                    basis.Center.y + gx * basis.East.y + gy * basis.North.y,
                    basis.Center.z + gx * basis.East.z + gy * basis.North.z,
                };
                const double invLen = 1.0 / std::sqrt(rawDir.x * rawDir.x + rawDir.y * rawDir.y + rawDir.z * rawDir.z);
                const math::Double3 dir{ rawDir.x * invLen, rawDir.y * invLen, rawDir.z * invLen };

                const size_t idx = static_cast<size_t>(row * fullPx + col);
                patch.LatDeg[idx] = static_cast<float>(std::asin(std::clamp(dir.z, -1.0, 1.0)) * k_RadToDeg);
                patch.LonDeg[idx] = static_cast<float>(std::atan2(dir.y, dir.x) * k_RadToDeg);
                stencils[idx] = MakeHealpixStencil(dir, frame.Order);
                nearestPix[idx] = static_cast<int32_t>(geo::HealpixNestedIndex(dir, frame.Order));
            }
        }

        // Sample start elevation (m)
        patch.StartM = SampleScalarField(frame.ElevationAboveSeaKm, stencils, fullPx, fullPx, sigmaPx);

        {
            const math::Vector kmToMV{ 1000.0f };
            int32_t idx4 = 0;

            for (; idx4 + 4 <= cellCount; idx4 += 4)
            {
                (math::Vector::Load(patch.StartM.data() + idx4) * kmToMV).Store(patch.StartM.data() + idx4);
            }

            for (; idx4 < cellCount; ++idx4)
            {
                patch.StartM[static_cast<size_t>(idx4)] *= 1000.0f;
            }
        }

        if (spec.UseL0ConnectedOcean && !frame.ConnectedOcean.empty() && !frame.DepressionDepthKm.empty())
        {
            std::vector<uint8_t> oceanCell(static_cast<size_t>(cellCount), 0u);
            std::vector<uint8_t> basinCell(static_cast<size_t>(cellCount), 0u);
            std::vector<float> rimM(static_cast<size_t>(cellCount), 0.0f);

            for (int32_t i = 0; i < cellCount; ++i)
            {
                const size_t idx = static_cast<size_t>(i);
                const size_t cell = static_cast<size_t>(nearestPix[idx]);
                const float heightKm = frame.ElevationAboveSeaKm[cell];
                const float outKm = heightKm + frame.DepressionDepthKm[cell];
                oceanCell[idx] = frame.ConnectedOcean[cell];
                // A basin with a rim at or below the sea has nothing to keep the sea out.
                basinCell[idx] = (oceanCell[idx] == 0u && heightKm < 0.0f && outKm > 0.0f) ? 1u : 0u;
                rimM[idx] = 1000.0f * outKm;
            }

            patch.RimPixels = RestoreBasinRims(fullPx, fullPx, frame.CellKm * 1000.0 / patch.DxM, oceanCell, basinCell, rimM, patch.StartM);
        }

        // Sample ocean mask: either L0 global connected-ocean mask or start_m <= 0
        std::vector<float> rawOcean(static_cast<size_t>(cellCount), 0.0f);

        if (spec.UseL0ConnectedOcean && !frame.ConnectedOcean.empty())
        {
            for (int32_t i = 0; i < cellCount; ++i)
            {
                const size_t idx = static_cast<size_t>(i);
                const int32_t hpIdx = nearestPix[idx];
                const bool l0Ocean = frame.ConnectedOcean[static_cast<size_t>(hpIdx)] != 0u;
                rawOcean[idx] = (patch.StartM[idx] <= 0.0f && l0Ocean) ? 1.0f : 0.0f;
            }

            const int32_t reachPx = static_cast<int32_t>(std::ceil(frame.CellKm * 1000.0 / patch.DxM));
            GrowOceanToShore(fullPx, fullPx, patch.StartM, reachPx, rawOcean);
        }
        else
        {
            for (int32_t i = 0; i < cellCount; ++i)
            {
                const size_t idx = static_cast<size_t>(i);
                rawOcean[idx] = (patch.StartM[idx] <= 0.0f) ? 1.0f : 0.0f;
            }
        }

        if (spec.KeepEnclosedOcean)
        {
            patch.Ocean = std::move(rawOcean);
        }
        else
        {
            patch.PatchOceanStats = FloodConnectedOceanPatch(fullPx, fullPx, rawOcean, patch.Ocean);
        }

        // Uplift rate (m/yr, land only)
        patch.UMPerYr = SampleScalarField(frame.UpliftMmYr, stencils, fullPx, fullPx, sigmaPx);

        {
            const math::Vector mmToMV{ 1.0e-3f };
            const math::Vector zeroV{ 0.0f };
            int32_t idx4 = 0;

            for (; idx4 + 4 <= cellCount; idx4 += 4)
            {
                const math::VectorMask landMask = math::Vector::Load(patch.StartM.data() + idx4).CompareGreater(zeroV);
                const math::Vector uV = math::Select(landMask, zeroV, math::Vector::Load(patch.UMPerYr.data() + idx4) * mmToMV);
                uV.Store(patch.UMPerYr.data() + idx4);
            }

            for (; idx4 < cellCount; ++idx4)
            {
                const size_t idx = static_cast<size_t>(idx4);
                patch.UMPerYr[idx] = (patch.StartM[idx] > 0.0f) ? (patch.UMPerYr[idx] * 1.0e-3f) : 0.0f;
            }
        }

        patch.KMult = SampleScalarField(frame.KMult, stencils, fullPx, fullPx, sigmaPx);
        patch.Precip.assign(static_cast<size_t>(cellCount), 1.0f);
        patch.EdgeInflowM2.assign(static_cast<size_t>(cellCount), 0.0f);

        // Optional structural & tectonic layers
        if (!frame.FoldShortening.empty())
        {
            patch.FoldShortening = SampleScalarField(frame.FoldShortening, stencils, fullPx, fullPx, sigmaPx);

            for (float& v : patch.FoldShortening)
            {
                v = std::clamp(v, 0.05f, 1.0f);
            }

            if (static_cast<int32_t>(frame.FoldStrikeXyz.size()) == frame.CellCount * 3)
            {
                std::vector<float> qCos(static_cast<size_t>(frame.CellCount), 0.0f);
                std::vector<float> qSin(static_cast<size_t>(frame.CellCount), 0.0f);

                for (int32_t i = 0; i < frame.CellCount; ++i)
                {
                    const size_t idx = static_cast<size_t>(i);
                    const double stX = static_cast<double>(frame.FoldStrikeXyz[idx * 3u + 0u]);
                    const double stY = static_cast<double>(frame.FoldStrikeXyz[idx * 3u + 1u]);
                    const double stZ = static_cast<double>(frame.FoldStrikeXyz[idx * 3u + 2u]);
                    const double sx = stX * basis.East.x + stY * basis.East.y + stZ * basis.East.z;
                    const double sy = stX * basis.North.x + stY * basis.North.y + stZ * basis.North.z;
                    const double s2 = sx * sx + sy * sy;

                    if (s2 > 1e-8)
                    {
                        const double w = std::clamp(1.0 - static_cast<double>(frame.FoldShortening[idx]), 0.0, 1.0);
                        qCos[idx] = static_cast<float>(w * (sx * sx - sy * sy) / s2);
                        qSin[idx] = static_cast<float>(w * (2.0 * sx * sy) / s2);
                    }
                }

                const std::vector<float> qCosP = SampleScalarField(qCos, stencils, fullPx, fullPx, sigmaPx);
                const std::vector<float> qSinP = SampleScalarField(qSin, stencils, fullPx, fullPx, sigmaPx);

                patch.FoldStrikeEast.resize(static_cast<size_t>(cellCount));
                patch.FoldStrikeNorth.resize(static_cast<size_t>(cellCount));
                patch.FoldCoherence.resize(static_cast<size_t>(cellCount));

                for (int32_t i = 0; i < cellCount; ++i)
                {
                    const size_t idx = static_cast<size_t>(i);
                    const double qc = static_cast<double>(qCosP[idx]);
                    const double qs = static_cast<double>(qSinP[idx]);
                    const double theta = 0.5 * std::atan2(qs, qc);
                    patch.FoldStrikeEast[idx] = static_cast<float>(std::cos(theta));
                    patch.FoldStrikeNorth[idx] = static_cast<float>(std::sin(theta));
                    patch.FoldCoherence[idx] = static_cast<float>(std::hypot(qc, qs));
                }
            }
        }

        if (frame.RockFamilyCount > 0 && !frame.RockFamilyWeights.empty())
        {
            patch.RockFamilyCount = frame.RockFamilyCount;
            patch.RockFamilyNames = frame.RockFamilyNames;
            patch.RockFamilyWeights.assign(static_cast<size_t>(cellCount) * static_cast<size_t>(frame.RockFamilyCount), 0.0f);
            std::vector<float> channel(static_cast<size_t>(frame.CellCount));

            for (int32_t f = 0; f < frame.RockFamilyCount; ++f)
            {
                for (int32_t i = 0; i < frame.CellCount; ++i)
                {
                    channel[static_cast<size_t>(i)] = frame.RockFamilyWeights[static_cast<size_t>(i) * static_cast<size_t>(frame.RockFamilyCount) + static_cast<size_t>(f)];
                }

                const std::vector<float> sampled = SampleScalarField(channel, stencils, fullPx, fullPx, sigmaPx);

                for (int32_t i = 0; i < cellCount; ++i)
                {
                    patch.RockFamilyWeights[static_cast<size_t>(i) * static_cast<size_t>(frame.RockFamilyCount) + static_cast<size_t>(f)] = std::clamp(sampled[static_cast<size_t>(i)], 0.0f, 1.0f);
                }
            }

            for (int32_t i = 0; i < cellCount; ++i)
            {
                const size_t base = static_cast<size_t>(i) * static_cast<size_t>(frame.RockFamilyCount);
                float sum = 0.0f;

                for (int32_t f = 0; f < frame.RockFamilyCount; ++f)
                {
                    sum += patch.RockFamilyWeights[base + static_cast<size_t>(f)];
                }

                if (sum > 1e-6f)
                {
                    const float invSum = 1.0f / sum;

                    for (int32_t f = 0; f < frame.RockFamilyCount; ++f)
                    {
                        patch.RockFamilyWeights[base + static_cast<size_t>(f)] *= invSum;
                    }
                }
            }
        }

        if (!frame.EdotPerMy.empty())
        {
            patch.EdotPerMy = SampleScalarField(frame.EdotPerMy, stencils, fullPx, fullPx, sigmaPx);
        }

        if (!frame.ExhumationKm.empty())
        {
            patch.ExhumationKm = SampleScalarField(frame.ExhumationKm, stencils, fullPx, fullPx, sigmaPx);
        }

        if (!frame.BasinFillKm.empty())
        {
            patch.BasinFillKm = SampleScalarField(frame.BasinFillKm, stencils, fullPx, fullPx, sigmaPx);
        }

        if (!frame.VolcKm.empty())
        {
            patch.VolcKm = SampleScalarField(frame.VolcKm, stencils, fullPx, fullPx, sigmaPx);
        }

        if (!frame.VolcGrowthKmMy.empty())
        {
            patch.VolcGrowthKmMy = SampleScalarField(frame.VolcGrowthKmMy, stencils, fullPx, fullPx, sigmaPx);
        }

        if (!frame.LipKm.empty())
        {
            patch.LipKm = SampleScalarField(frame.LipKm, stencils, fullPx, fullPx, sigmaPx);
        }

        if (!frame.TerraneId.empty())
        {
            patch.TerraneId.resize(static_cast<size_t>(cellCount));

            for (int32_t i = 0; i < cellCount; ++i)
            {
                patch.TerraneId[static_cast<size_t>(i)] = frame.TerraneId[static_cast<size_t>(nearestPix[static_cast<size_t>(i)])];
            }
        }

        return patch;
    }

    PatchResult<std::vector<float>> ComputeEdgeInflow(const ContinuumFrameData& frame,
                                                      const PatchGridSpec& spec)
    {
        if (spec.InnerPx <= 0 || spec.MarginPx < 0 || spec.SizeKm <= 0.0 || frame.CellCount <= 0)
        {
            return std::unexpected(PatchError::InvalidDimensions);
        }

        const int32_t fullPx = spec.InnerPx + 2 * spec.MarginPx;
        std::vector<float> inflow(static_cast<size_t>(fullPx) * static_cast<size_t>(fullPx), 0.0f);

        if (spec.InflowContext <= 1.0)
        {
            return inflow;
        }

        const double patchDxKm = spec.SizeKm / static_cast<double>(spec.InnerPx);
        const double fullKm = patchDxKm * static_cast<double>(fullPx);
        const double contextKm = fullKm * spec.InflowContext;
        const int32_t ctxPx = std::max(8, static_cast<int32_t>(std::ceil(contextKm / (0.5 * frame.CellKm))));
        const double ctxDxKm = contextKm / static_cast<double>(ctxPx);
        const double ctxDxM = ctxDxKm * 1000.0;
        const int32_t ctxCount = ctxPx * ctxPx;

        const TangentBasis basis = BuildTangentBasis(spec.CenterLatDeg, spec.CenterLonDeg);
        const double ctxHalf = 0.5 * static_cast<double>(ctxPx - 1);

        std::vector<double> elevM(static_cast<size_t>(ctxCount), 0.0);
        std::vector<double> planeX(static_cast<size_t>(ctxCount), 0.0);
        std::vector<double> planeY(static_cast<size_t>(ctxCount), 0.0);

        for (int32_t row = 0; row < ctxPx; ++row)
        {
            const double pyKm = -(static_cast<double>(row) - ctxHalf) * ctxDxKm;

            for (int32_t col = 0; col < ctxPx; ++col)
            {
                const double pxKm = (static_cast<double>(col) - ctxHalf) * ctxDxKm;
                const double gx = pxKm / k_EarthRadiusKm;
                const double gy = pyKm / k_EarthRadiusKm;
                const math::Double3 rawDir{
                    basis.Center.x + gx * basis.East.x + gy * basis.North.x,
                    basis.Center.y + gx * basis.East.y + gy * basis.North.y,
                    basis.Center.z + gx * basis.East.z + gy * basis.North.z,
                };
                const double invLen = 1.0 / std::sqrt(rawDir.x * rawDir.x + rawDir.y * rawDir.y + rawDir.z * rawDir.z);
                const math::Double3 dir{ rawDir.x * invLen, rawDir.y * invLen, rawDir.z * invLen };

                const BilinearStencil st = MakeHealpixStencil(dir, frame.Order);
                double hKm = 0.0;

                for (int32_t k = 0; k < st.Count; ++k)
                {
                    hKm += static_cast<double>(st.Weights[static_cast<size_t>(k)]) *
                        static_cast<double>(frame.ElevationAboveSeaKm[static_cast<size_t>(st.Indices[static_cast<size_t>(k)])]);
                }

                const size_t idx = static_cast<size_t>(row * ctxPx + col);
                elevM[idx] = hKm * 1000.0;
                planeX[idx] = pxKm;
                planeY[idx] = pyKm;
            }
        }

        // Barnes (2014) Priority-Flood with strict downhill eps on flats/depressions -> guaranteed acyclic D8 tree
        using HeapNode = std::pair<double, int32_t>;
        std::priority_queue<HeapNode, std::vector<HeapNode>, std::greater<HeapNode>> pq;
        std::vector<double> filled(static_cast<size_t>(ctxCount), std::numeric_limits<double>::infinity());
        std::vector<int32_t> parent(static_cast<size_t>(ctxCount), -1);
        std::vector<uint8_t> closed(static_cast<size_t>(ctxCount), 0u);

        for (int32_t row = 0; row < ctxPx; ++row)
        {
            for (int32_t col = 0; col < ctxPx; ++col)
            {
                const int32_t idx = row * ctxPx + col;
                const bool onBorder = (row == 0 || row == ctxPx - 1 || col == 0 || col == ctxPx - 1);

                if (onBorder)
                {
                    filled[static_cast<size_t>(idx)] = elevM[static_cast<size_t>(idx)];
                    closed[static_cast<size_t>(idx)] = 1u;
                    pq.emplace(filled[static_cast<size_t>(idx)], idx);
                }
            }
        }

        constexpr std::array<int32_t, 8> k_Dx8{ -1, 0, 1, -1, 1, -1, 0, 1 };
        constexpr std::array<int32_t, 8> k_Dy8{ -1, -1, -1, 0, 0, 1, 1, 1 };
        constexpr std::array<double, 8> k_Dist8{ 1.4142135623730951, 1.0, 1.4142135623730951, 1.0, 1.0, 1.4142135623730951, 1.0, 1.4142135623730951 };
        constexpr double k_FlatEpsM{ 1.0e-3 };

        while (!pq.empty())
        {
            const auto [curH, curIdx] = pq.top();
            pq.pop();

            const int32_t cx = curIdx % ctxPx;
            const int32_t cy = curIdx / ctxPx;

            for (int32_t k = 0; k < 8; ++k)
            {
                const int32_t nx = cx + k_Dx8[static_cast<size_t>(k)];
                const int32_t ny = cy + k_Dy8[static_cast<size_t>(k)];

                if (nx < 0 || nx >= ctxPx || ny < 0 || ny >= ctxPx)
                {
                    continue;
                }

                const int32_t nIdx = ny * ctxPx + nx;

                if (closed[static_cast<size_t>(nIdx)] != 0u)
                {
                    continue;
                }

                closed[static_cast<size_t>(nIdx)] = 1u;
                parent[static_cast<size_t>(nIdx)] = curIdx;
                const double minNext = curH + k_FlatEpsM * k_Dist8[static_cast<size_t>(k)];
                filled[static_cast<size_t>(nIdx)] = std::max(elevM[static_cast<size_t>(nIdx)], minNext);
                pq.emplace(filled[static_cast<size_t>(nIdx)], nIdx);
            }
        }

        // Steepest descent on filled surface (falls back to Priority-Flood parent on ties)
        std::vector<int32_t> receiver(static_cast<size_t>(ctxCount), -1);
        std::vector<int32_t> inDegree(static_cast<size_t>(ctxCount), 0);

        for (int32_t row = 1; row < ctxPx - 1; ++row)
        {
            for (int32_t col = 1; col < ctxPx - 1; ++col)
            {
                const int32_t idx = row * ctxPx + col;
                const double hSelf = filled[static_cast<size_t>(idx)];
                int32_t bestNb = parent[static_cast<size_t>(idx)];
                double bestSlope = 0.0;

                for (int32_t k = 0; k < 8; ++k)
                {
                    const int32_t nIdx = (row + k_Dy8[static_cast<size_t>(k)]) * ctxPx + (col + k_Dx8[static_cast<size_t>(k)]);
                    const double drop = hSelf - filled[static_cast<size_t>(nIdx)];

                    if (drop > 0.0)
                    {
                        const double slope = drop / k_Dist8[static_cast<size_t>(k)];

                        if (slope > bestSlope)
                        {
                            bestSlope = slope;
                            bestNb = nIdx;
                        }
                    }
                }

                receiver[static_cast<size_t>(idx)] = bestNb;

                if (bestNb >= 0)
                {
                    ++inDegree[static_cast<size_t>(bestNb)];
                }
            }
        }

        // Kahn's topological area accumulation (m^2)
        const double cellAreaM2 = ctxDxM * ctxDxM;
        std::vector<double> areaM2(static_cast<size_t>(ctxCount), cellAreaM2);
        std::deque<int32_t> topo;

        for (int32_t i = 0; i < ctxCount; ++i)
        {
            if (inDegree[static_cast<size_t>(i)] == 0)
            {
                topo.push_back(i);
            }
        }

        while (!topo.empty())
        {
            const int32_t cur = topo.front();
            topo.pop_front();
            const int32_t recv = receiver[static_cast<size_t>(cur)];

            if (recv >= 0)
            {
                areaM2[static_cast<size_t>(recv)] += areaM2[static_cast<size_t>(cur)];
                --inDegree[static_cast<size_t>(recv)];

                if (inDegree[static_cast<size_t>(recv)] == 0)
                {
                    topo.push_back(recv);
                }
            }
        }

        // Map external land catchments crossing into the patch footprint onto ring-1 patch pixels
        const double halfKm = 0.5 * fullKm;
        const double patchHalfCenter = 0.5 * static_cast<double>(fullPx - 1);

        for (int32_t i = 0; i < ctxCount; ++i)
        {
            const size_t idx = static_cast<size_t>(i);
            const bool insideSelf = (std::abs(planeX[idx]) <= halfKm) && (std::abs(planeY[idx]) <= halfKm);

            if (insideSelf || elevM[idx] <= 0.0)
            {
                continue;
            }

            const int32_t recv = receiver[idx];

            if (recv < 0)
            {
                continue;
            }

            const size_t rIdx = static_cast<size_t>(recv);
            const bool insideRecv = (std::abs(planeX[rIdx]) <= halfKm) && (std::abs(planeY[rIdx]) <= halfKm);

            if (!insideRecv)
            {
                continue;
            }

            const int32_t col = std::clamp(static_cast<int32_t>(std::llround(planeX[rIdx] / patchDxKm + patchHalfCenter)), 1, fullPx - 2);
            const int32_t row = std::clamp(static_cast<int32_t>(std::llround(patchHalfCenter - planeY[rIdx] / patchDxKm)), 1, fullPx - 2);
            inflow[static_cast<size_t>(row * fullPx + col)] += static_cast<float>(areaM2[idx]);
        }

        return inflow;
    }

    PatchError DerivePatchFieldsAndStrata(const PatchGridSpec& spec, PatchGrid2D& io_patch)
    {
        const int32_t cellCount = io_patch.Width * io_patch.Height;

        if (cellCount <= 0 || static_cast<int32_t>(io_patch.StartM.size()) != cellCount)
        {
            return PatchError::InvalidDimensions;
        }

        // Derive band_strength and fold_wavelength_km from fold_shortening, fold_coherence, rock_family
        if (!io_patch.FoldShortening.empty())
        {
            io_patch.BandStrength.assign(static_cast<size_t>(cellCount), 0.0f);
            io_patch.FoldWavelengthKm.assign(static_cast<size_t>(cellCount), 18.0f);

            foundation::SmallVector<double, 16> suscByFam;
            foundation::SmallVector<double, 16> wlByFam;
            suscByFam.resize(static_cast<size_t>(io_patch.RockFamilyCount), 0.5);
            wlByFam.resize(static_cast<size_t>(io_patch.RockFamilyCount), 20.0);

            for (int32_t f = 0; f < io_patch.RockFamilyCount; ++f)
            {
                suscByFam[static_cast<size_t>(f)] = FamilyFoldSusceptibility(io_patch.RockFamilyNames[static_cast<size_t>(f)]);
                wlByFam[static_cast<size_t>(f)] = FamilyFoldWavelengthKm(io_patch.RockFamilyNames[static_cast<size_t>(f)]);
            }

            for (int32_t i = 0; i < cellCount; ++i)
            {
                const size_t idx = static_cast<size_t>(i);
                const float fs = std::clamp(io_patch.FoldShortening[idx], 0.05f, 1.0f);
                const float coh = io_patch.FoldCoherence.empty() ? 1.0f : io_patch.FoldCoherence[idx];
                const float dipRad = std::acos(fs);
                const float foldStr = Smoothstep(0.15f, 1.15f, dipRad) * Smoothstep(0.05f, 0.25f, coh);

                double susc = 0.5;
                double wlKm = 18.0;

                if (io_patch.RockFamilyCount > 0 && !io_patch.RockFamilyWeights.empty())
                {
                    susc = 0.0;
                    wlKm = 0.0;
                    const size_t base = idx * static_cast<size_t>(io_patch.RockFamilyCount);

                    for (int32_t f = 0; f < io_patch.RockFamilyCount; ++f)
                    {
                        const double w = static_cast<double>(io_patch.RockFamilyWeights[base + static_cast<size_t>(f)]);
                        susc += w * suscByFam[static_cast<size_t>(f)];
                        wlKm += w * wlByFam[static_cast<size_t>(f)];
                    }
                }

                io_patch.BandStrength[idx] = static_cast<float>(std::clamp(static_cast<double>(foldStr) * susc, 0.0, 1.0));
                io_patch.FoldWavelengthKm[idx] = static_cast<float>(std::clamp(wlKm, 8.0, 40.0));
            }
        }

        if (!spec.EmitStrata)
        {
            return PatchError::Success;
        }

        // Build L0-driven ddStrata model (parity with patch_npz_to_dir.py::build_l0_strata_json)
        std::vector<float> landH;
        landH.reserve(static_cast<size_t>(cellCount));

        for (int32_t i = 0; i < cellCount; ++i)
        {
            const size_t idx = static_cast<size_t>(i);

            if (io_patch.Ocean.empty() || io_patch.Ocean[idx] <= 0.5f)
            {
                landH.push_back(io_patch.StartM[idx]);
            }
        }

        const double datumM = landH.empty() ? 1200.0 : static_cast<double>(Percentile(landH, 0.75));
        const double p10M = landH.empty() ? 0.0 : static_cast<double>(Percentile(landH, 0.10));
        const double basementDepthM = std::max(datumM - p10M + 1500.0, 5000.0);

        // Nematic mean fold axis on land
        std::array<double, 2> foldAxis{ 0.8, 0.6 };

        if (!io_patch.FoldStrikeEast.empty() && !io_patch.FoldStrikeNorth.empty())
        {
            double sumC2 = 0.0;
            double sumS2 = 0.0;
            int32_t count = 0;

            for (int32_t i = 0; i < cellCount; ++i)
            {
                const size_t idx = static_cast<size_t>(i);

                if (!io_patch.Ocean.empty() && io_patch.Ocean[idx] > 0.5f)
                {
                    continue;
                }

                const double ang = std::atan2(static_cast<double>(io_patch.FoldStrikeNorth[idx]),
                                              static_cast<double>(io_patch.FoldStrikeEast[idx]));
                sumC2 += std::cos(2.0 * ang);
                sumS2 += std::sin(2.0 * ang);
                ++count;
            }

            if (count > 0)
            {
                const double c2 = sumC2 / static_cast<double>(count);
                const double s2 = sumS2 / static_cast<double>(count);

                if (c2 * c2 + s2 * s2 > 1e-6)
                {
                    const double ang = 0.5 * std::atan2(s2, c2);
                    foldAxis = { std::cos(ang), std::sin(ang) };
                }
            }
        }

        double shortening = 0.94;
        double wavelengthM = 18000.0;

        if (!io_patch.FoldShortening.empty())
        {
            std::vector<float> validFs;
            validFs.reserve(static_cast<size_t>(cellCount));

            for (int32_t i = 0; i < cellCount; ++i)
            {
                const size_t idx = static_cast<size_t>(i);

                if ((!io_patch.Ocean.empty() && io_patch.Ocean[idx] > 0.5f) || io_patch.FoldShortening[idx] <= 0.05f)
                {
                    continue;
                }

                validFs.push_back(io_patch.FoldShortening[idx]);
            }

            if (!validFs.empty())
            {
                const double medFs = static_cast<double>(Percentile(std::move(validFs), 0.50));
                shortening = std::clamp(1.0 - 0.12 * std::max(0.0, medFs - 0.9), 0.78, 0.98);
                wavelengthM = std::clamp(26000.0 / std::max(medFs, 0.8), 10000.0, 28000.0);
            }
        }

        // Dominant rock family on land
        int32_t domFamily = 2;

        if (io_patch.RockFamilyCount > 0 && !io_patch.RockFamilyWeights.empty())
        {
            foundation::SmallVector<int32_t, 16> counts;
            counts.resize(static_cast<size_t>(io_patch.RockFamilyCount), 0);

            for (int32_t i = 0; i < cellCount; ++i)
            {
                const size_t idx = static_cast<size_t>(i);

                if (!io_patch.Ocean.empty() && io_patch.Ocean[idx] > 0.5f)
                {
                    continue;
                }

                const size_t base = idx * static_cast<size_t>(io_patch.RockFamilyCount);
                int32_t bestF = 0;
                float bestW = io_patch.RockFamilyWeights[base];

                for (int32_t f = 1; f < io_patch.RockFamilyCount; ++f)
                {
                    const float w = io_patch.RockFamilyWeights[base + static_cast<size_t>(f)];

                    if (w > bestW)
                    {
                        bestW = w;
                        bestF = f;
                    }
                }

                ++counts[static_cast<size_t>(bestF)];
            }

            int32_t bestCount = -1;

            for (int32_t f = 0; f < io_patch.RockFamilyCount; ++f)
            {
                if (counts[static_cast<size_t>(f)] > bestCount)
                {
                    bestCount = counts[static_cast<size_t>(f)];
                    domFamily = f;
                }
            }
        }

        PatchStrataModel model{};
        model.Valid = true;
        model.DominantFamily = domFamily;
        model.Params.FoldAxis = foldAxis;
        model.Params.Dip = { 0.008, -0.004 };
        model.Params.Datum_m = datumM;
        model.Params.Shortening = shortening;
        model.Params.Wavelength_m = wavelengthM;
        model.Params.Sharpness = 0.15;
        model.Params.Phase_rad = 0.0;
        model.Params.WarpAmplitude_m = 1400.0;
        model.Params.WarpWavelength_m = 28000.0;
        model.Params.PlungeVariation = 0.70;
        model.Params.PlungeWavelength_m = 36000.0;
        model.Params.FaultNormal = { -foldAxis[1], foldAxis[0] };
        model.Params.FaultSpacing_m = 16000.0;
        model.Params.FaultThrow_m = 90.0;
        model.Params.Seed = 42u;

        model.Stack.LayerCount = 4u;
        model.Stack.HasBasement = true;
        model.Stack.BasementDepth_m = basementDepthM;

        if (domFamily == 0 || domFamily == 1)
        {
            model.LayerNames = { "basalt_flow_a", "tuff_shale", "basalt_flow_b", "volc_sandstone" };
            model.BasementName = "pluton_granite";
            model.Stack.Layers[0] = { 85.0, 0.65, 46.0, geo::RockFamily::MaficVolcanic, { 0.22f, 0.21f, 0.20f }, 0.60, 35.0 };
            model.Stack.Layers[1] = { 45.0, 1.90, 30.0, geo::RockFamily::ShaleSlate, { 0.52f, 0.36f, 0.24f }, 1.70, 30.0 };
            model.Stack.Layers[2] = { 95.0, 0.60, 46.0, geo::RockFamily::MaficVolcanic, { 0.16f, 0.15f, 0.16f }, 0.55, 35.0 };
            model.Stack.Layers[3] = { 60.0, 1.25, 40.0, geo::RockFamily::Sandstone, { 0.58f, 0.46f, 0.32f }, 1.20, 34.0 };
            model.Stack.Basement = { 0.0, 0.65, 45.0, geo::RockFamily::Granitic, { 0.64f, 0.56f, 0.52f }, 0.75, 35.0 };
        }
        else if (domFamily == 2 || domFamily == 6)
        {
            model.LayerNames = { "quartzite_sand", "shale_slate", "limestone_cap", "metabasalt" };
            model.BasementName = "craton_granite";
            model.Stack.Layers[0] = { 75.0, 0.80, 44.0, geo::RockFamily::Sandstone, { 0.62f, 0.54f, 0.42f }, 0.75, 34.0 };
            model.Stack.Layers[1] = { 65.0, 1.85, 30.0, geo::RockFamily::ShaleSlate, { 0.42f, 0.40f, 0.38f }, 1.70, 30.0 };
            model.Stack.Layers[2] = { 55.0, 0.90, 45.0, geo::RockFamily::Limestone, { 0.72f, 0.69f, 0.62f }, 0.85, 35.0 };
            model.Stack.Layers[3] = { 75.0, 0.62, 46.0, geo::RockFamily::MaficVolcanic, { 0.24f, 0.23f, 0.22f }, 0.58, 35.0 };
            model.Stack.Basement = { 0.0, 0.65, 45.0, geo::RockFamily::Granitic, { 0.66f, 0.58f, 0.54f }, 0.75, 35.0 };
        }
        else
        {
            model.LayerNames = { "sandstone_a", "shale_a", "carbonate_a", "sandstone_b" };
            model.BasementName = "metamorphic_base";
            model.Stack.Layers[0] = { 80.0, 0.85, 43.0, geo::RockFamily::Sandstone, { 0.64f, 0.52f, 0.36f }, 0.85, 34.0 };
            model.Stack.Layers[1] = { 70.0, 1.90, 29.0, geo::RockFamily::ShaleSlate, { 0.44f, 0.42f, 0.40f }, 1.75, 30.0 };
            model.Stack.Layers[2] = { 60.0, 0.70, 45.0, geo::RockFamily::Limestone, { 0.74f, 0.70f, 0.62f }, 0.65, 35.0 };
            model.Stack.Layers[3] = { 70.0, 0.90, 42.0, geo::RockFamily::Sandstone, { 0.58f, 0.46f, 0.32f }, 0.85, 34.0 };
            model.Stack.Basement = { 0.0, 0.65, 44.0, geo::RockFamily::Metamorphic, { 0.48f, 0.46f, 0.48f }, 0.75, 35.0 };
        }

        // Normalize thickness-weighted geometric mean K and D of cover stack to 1.0
        double totalThick = 0.0;

        for (uint32_t i = 0u; i < model.Stack.LayerCount; ++i)
        {
            totalThick += model.Stack.Layers[i].Thickness_m;
        }

        if (totalThick > 0.0)
        {
            double logK = 0.0;
            double logD = 0.0;

            for (uint32_t i = 0u; i < model.Stack.LayerCount; ++i)
            {
                const double w = model.Stack.Layers[i].Thickness_m / totalThick;
                logK += w * std::log(std::max(model.Stack.Layers[i].Erodibility, 1e-4));
                logD += w * std::log(std::max(model.Stack.Layers[i].Diffusivity, 1e-4));
            }

            const double geoK = std::exp(logK);
            const double geoD = std::exp(logD);

            for (uint32_t i = 0u; i < model.Stack.LayerCount; ++i)
            {
                model.Stack.Layers[i].Erodibility = std::clamp(model.Stack.Layers[i].Erodibility / geoK, 0.45, 2.2);
                model.Stack.Layers[i].Diffusivity = std::clamp(model.Stack.Layers[i].Diffusivity / geoD, 0.45, 2.2);
            }
        }

        io_patch.Strata = std::move(model);
        return PatchError::Success;
    }

    PatchResult<PatchGrid2D> ExtractPatchPipeline(const std::filesystem::path& run_dir,
                                                  int32_t frame_index,
                                                  double target_t_my,
                                                  const PatchGridSpec& spec)
    {
        PatchResult<ContinuumFrameData> frameRes = LoadContinuumFrame(run_dir, frame_index, target_t_my);

        if (!frameRes.has_value())
        {
            return std::unexpected(frameRes.error());
        }

        ContinuumFrameData frame = std::move(*frameRes);
        ConnectedOceanStats l0OceanStats{};

        if (spec.UseL0ConnectedOcean)
        {
            l0OceanStats = FloodConnectedOceanSphere(frame.Order,
                                                     frame.ThicknessKm,
                                                     frame.ElevationAboveSeaKm,
                                                     k_DefaultSeaBasinThickKm,
                                                     frame.ConnectedOcean);
        }

        TerraneWeldStats terraneStats{};

        if (!frame.TerraneId.empty() && frame.CellKm > 0.0)
        {
            const double minCells = spec.MinTerraneKm2 / (frame.CellKm * frame.CellKm);
            terraneStats = WeldSmallTerranes(frame.Order,
                                             frame.ThicknessKm,
                                             k_DefaultSeaBasinThickKm,
                                             static_cast<int32_t>(std::lround(minCells)),
                                             frame.TerraneId);
        }

        PatchResult<PatchGrid2D> patchRes = SampleGnomonicPatch(frame, spec);

        if (!patchRes.has_value())
        {
            return std::unexpected(patchRes.error());
        }

        PatchGrid2D patch = std::move(*patchRes);
        patch.L0OceanStats = l0OceanStats;
        patch.TerraneStats = terraneStats;

        if (spec.InflowContext > 1.0)
        {
            PatchResult<std::vector<float>> inflowRes = ComputeEdgeInflow(frame, spec);

            if (!inflowRes.has_value())
            {
                return std::unexpected(inflowRes.error());
            }

            patch.EdgeInflowM2 = std::move(*inflowRes);
        }

        const PatchError deriveErr = DerivePatchFieldsAndStrata(spec, patch);

        if (deriveErr != PatchError::Success)
        {
            return std::unexpected(deriveErr);
        }

        return patch;
    }
}

namespace
{
    double DefaultFamilyK(std::string_view name) noexcept
    {
        if (name == "mafic_volcanic")
        {
            return 0.30;
        }

        if (name == "felsic_volcanic")
        {
            return 0.40;
        }

        if (name == "granitic")
        {
            return 0.25;
        }

        if (name == "sandstone")
        {
            return 1.00;
        }

        if (name == "shale_slate")
        {
            return 1.40;
        }

        if (name == "limestone" || name == "carbonate" || name == "metamorphic")
        {
            return 0.55;
        }

        if (name == "impact_breccia")
        {
            return 2.50;
        }

        if (name == "regolith")
        {
            return 3.50;
        }

        if (name == "ice_rich")
        {
            return 3.00;
        }

        return 1.00;
    }

    double FamilyFoldSusceptibility(std::string_view name) noexcept
    {
        if (name == "sandstone" || name == "shale_slate")
        {
            return 1.00;
        }

        if (name == "limestone" || name == "carbonate")
        {
            return 0.90;
        }

        if (name == "metamorphic")
        {
            return 0.85;
        }

        if (name == "felsic_volcanic")
        {
            return 0.45;
        }

        if (name == "granitic")
        {
            return 0.30;
        }

        if (name == "mafic_volcanic")
        {
            return 0.20;
        }

        if (name == "impact_breccia")
        {
            return 0.15;
        }

        if (name == "regolith")
        {
            return 0.10;
        }

        if (name == "ice_rich")
        {
            return 0.05;
        }

        return 0.50;
    }

    double FamilyFoldWavelengthKm(std::string_view name) noexcept
    {
        if (name == "sandstone" || name == "shale_slate" || name == "limestone" || name == "carbonate")
        {
            return 10.0;
        }

        if (name == "metamorphic" || name == "felsic_volcanic")
        {
            return 20.0;
        }

        if (name == "granitic" || name == "mafic_volcanic")
        {
            return 35.0;
        }

        return 20.0;
    }

    bool ReadFloatFrame(const std::filesystem::path& file_path,
                        int32_t frame_index,
                        int32_t cell_count,
                        int32_t stride,
                        std::vector<float>& out_values)
    {
        std::ifstream file{ file_path, std::ios::binary };

        if (!file.is_open() || frame_index < 0 || cell_count <= 0 || stride <= 0)
        {
            return false;
        }

        const uint64_t count = static_cast<uint64_t>(cell_count) * static_cast<uint64_t>(stride);
        const uint64_t byteOffset = static_cast<uint64_t>(frame_index) * count * sizeof(float);
        const uint64_t byteSize = count * sizeof(float);

        file.seekg(0, std::ios::end);
        const std::streamoff fileSize = file.tellg();

        if (fileSize < 0 || byteOffset + byteSize > static_cast<uint64_t>(fileSize))
        {
            return false;
        }

        out_values.resize(static_cast<size_t>(count));
        file.seekg(static_cast<std::streamoff>(byteOffset), std::ios::beg);
        file.read(reinterpret_cast<char*>(out_values.data()), static_cast<std::streamsize>(byteSize));
        return file.good();
    }

    bool ReadChannelFrame(const std::optional<planet::patch::ContinuumArchiveReader>& archive,
                          const std::filesystem::path& run_dir,
                          std::string_view channel_name,
                          const std::filesystem::path& legacy_file,
                          int32_t frame_index,
                          int32_t cell_count,
                          int32_t stride,
                          std::vector<float>& out_values)
    {
        if (archive.has_value())
        {
            const std::span<const float> view = archive->ReadFloatFrameView(channel_name, frame_index);
            const size_t expectedCount = static_cast<size_t>(cell_count) * static_cast<size_t>(stride);

            if (view.size() != expectedCount)
            {
                return false;
            }

            out_values.assign(view.begin(), view.end());
            return true;
        }

        return ReadFloatFrame(run_dir / legacy_file, frame_index, cell_count, stride, out_values);
    }

    TangentBasis BuildTangentBasis(double center_lat_deg, double center_lon_deg) noexcept
    {
        const double la = center_lat_deg * k_DegToRad;
        const double lo = center_lon_deg * k_DegToRad;
        const math::Double3 center{ std::cos(la) * std::cos(lo), std::cos(la) * std::sin(lo), std::sin(la) };
        const math::Double3 rawEast{ -center.y, center.x, 0.0 };
        const double eastLen = std::sqrt(rawEast.x * rawEast.x + rawEast.y * rawEast.y);
        const math::Double3 east = (eastLen > 1e-12)
            ? math::Double3{ rawEast.x / eastLen, rawEast.y / eastLen, 0.0 }
            : math::Double3{ 0.0, 1.0, 0.0 };
        const math::Double3 north{
            center.y * east.z - center.z * east.y,
            center.z * east.x - center.x * east.z,
            center.x * east.y - center.y * east.x,
        };
        return TangentBasis{ center, east, north };
    }

    BilinearStencil MakeHealpixStencil(const math::Double3& dir, uint32_t order) noexcept
    {
        const geo::HealpixFacePoint fp = geo::HealpixDirectionToFace(dir);
        const int32_t nside = 1 << static_cast<int32_t>(order);
        const double fx = fp.X * static_cast<double>(nside) - 0.5;
        const double fy = fp.Y * static_cast<double>(nside) - 0.5;
        const int32_t x0 = static_cast<int32_t>(std::floor(fx));
        const int32_t y0 = static_cast<int32_t>(std::floor(fy));

        if (x0 >= 0 && x0 + 1 < nside && y0 >= 0 && y0 + 1 < nside)
        {
            const float tx = static_cast<float>(fx - static_cast<double>(x0));
            const float ty = static_cast<float>(fy - static_cast<double>(y0));
            const uint32_t ux0 = static_cast<uint32_t>(x0);
            const uint32_t uy0 = static_cast<uint32_t>(y0);
            BilinearStencil st{};
            st.Count = 4;
            st.Indices[0] = static_cast<int32_t>(geo::HealpixFromFacePixel({ fp.Face, ux0, uy0 }, order));
            st.Indices[1] = static_cast<int32_t>(geo::HealpixFromFacePixel({ fp.Face, ux0 + 1u, uy0 }, order));
            st.Indices[2] = static_cast<int32_t>(geo::HealpixFromFacePixel({ fp.Face, ux0, uy0 + 1u }, order));
            st.Indices[3] = static_cast<int32_t>(geo::HealpixFromFacePixel({ fp.Face, ux0 + 1u, uy0 + 1u }, order));
            st.Weights[0] = (1.0f - tx) * (1.0f - ty);
            st.Weights[1] = tx * (1.0f - ty);
            st.Weights[2] = (1.0f - tx) * ty;
            st.Weights[3] = tx * ty;
            return st;
        }

        // Cross-face seam fallback: inverse-distance weighted average of the 4 nearest neighbors among self + 8-ring
        const uint64_t selfPix = geo::HealpixNestedIndex(dir, order);
        const std::array<int64_t, 8> nbrs = geo::HealpixNeighbors8(selfPix, order);
        std::array<std::pair<double, int32_t>, 9> candidates{};
        int32_t candCount = 0;

        auto pushCandidate = [&](int64_t pix)
        {
            if (pix < 0)
            {
                return;
            }

            const math::Double3 c = geo::HealpixPixelCenter(static_cast<uint64_t>(pix), order);
            const double dx = dir.x - c.x;
            const double dy = dir.y - c.y;
            const double dz = dir.z - c.z;
            const double dist2 = dx * dx + dy * dy + dz * dz;
            candidates[static_cast<size_t>(candCount)] = { dist2, static_cast<int32_t>(pix) };
            ++candCount;
        };

        pushCandidate(static_cast<int64_t>(selfPix));

        for (int32_t k = 0; k < 8; ++k)
        {
            pushCandidate(nbrs[static_cast<size_t>(k)]);
        }

        std::sort(candidates.begin(), candidates.begin() + candCount,
                  [](const std::pair<double, int32_t>& a, const std::pair<double, int32_t>& b)
                  {
                      return a.first < b.first;
                  });

        BilinearStencil st{};
        st.Count = std::min(candCount, 4);

        if (candidates[0].first < 1e-18)
        {
            st.Count = 1;
            st.Indices[0] = candidates[0].second;
            st.Weights[0] = 1.0f;
            return st;
        }

        double wSum = 0.0;

        for (int32_t k = 0; k < st.Count; ++k)
        {
            const double w = 1.0 / std::sqrt(candidates[static_cast<size_t>(k)].first);
            st.Indices[static_cast<size_t>(k)] = candidates[static_cast<size_t>(k)].second;
            st.Weights[static_cast<size_t>(k)] = static_cast<float>(w);
            wSum += w;
        }

        const float invSum = static_cast<float>(1.0 / wSum);

        for (int32_t k = 0; k < st.Count; ++k)
        {
            st.Weights[static_cast<size_t>(k)] *= invSum;
        }

        return st;
    }

    std::vector<float> GaussianBlur2D(std::span<const float> src,
                                      int32_t width,
                                      int32_t height,
                                      double sigma_px)
    {
        const size_t count = static_cast<size_t>(width) * static_cast<size_t>(height);

        if (sigma_px <= 1e-3 || width <= 0 || height <= 0)
        {
            return std::vector<float>{ src.begin(), src.end() };
        }

        const int32_t radius = std::max(1, static_cast<int32_t>(std::ceil(3.5 * sigma_px)));
        const int32_t kLen = 2 * radius + 1;
        foundation::SmallVector<float, 128> kernel;
        kernel.resize(static_cast<size_t>(kLen), 0.0f);
        const double invTwoSigma2 = 1.0 / (2.0 * sigma_px * sigma_px);
        double kSum = 0.0;

        for (int32_t d = -radius; d <= radius; ++d)
        {
            const double w = std::exp(-static_cast<double>(d * d) * invTwoSigma2);
            kernel[static_cast<size_t>(d + radius)] = static_cast<float>(w);
            kSum += w;
        }

        const float invKSum = static_cast<float>(1.0 / kSum);

        for (int32_t k = 0; k < kLen; ++k)
        {
            kernel[static_cast<size_t>(k)] *= invKSum;
        }

        std::vector<float> tmp(count, 0.0f);
        std::vector<float> dst(count, 0.0f);

        // Horizontal pass: scalar edge margins + 4-wide SIMD interior
        const int32_t xSimdStart = std::min(radius, width);
        const int32_t xSimdEnd = std::max(xSimdStart, width - radius);

        for (int32_t y = 0; y < height; ++y)
        {
            const float* srcRow = src.data() + static_cast<size_t>(y * width);
            float* tmpRow = tmp.data() + static_cast<size_t>(y * width);

            for (int32_t x = 0; x < xSimdStart; ++x)
            {
                float acc = 0.0f;

                for (int32_t d = -radius; d <= radius; ++d)
                {
                    acc += kernel[static_cast<size_t>(d + radius)] * srcRow[std::clamp(x + d, 0, width - 1)];
                }

                tmpRow[x] = acc;
            }

            int32_t x = xSimdStart;

            for (; x + 4 <= xSimdEnd; x += 4)
            {
                math::Vector acc{ 0.0f };

                for (int32_t d = -radius; d <= radius; ++d)
                {
                    const math::Vector wVec{ kernel[static_cast<size_t>(d + radius)] };
                    acc = math::Vector::Load(srcRow + x + d).MultiplyAdd(wVec, acc);
                }

                acc.Store(tmpRow + x);
            }

            for (; x < width; ++x)
            {
                float acc = 0.0f;

                for (int32_t d = -radius; d <= radius; ++d)
                {
                    acc += kernel[static_cast<size_t>(d + radius)] * srcRow[std::clamp(x + d, 0, width - 1)];
                }

                tmpRow[x] = acc;
            }
        }

        // Vertical pass: outer tap loop d, inner contiguous 4-wide SIMD across x so each row streams once through L1D
        for (int32_t y = 0; y < height; ++y)
        {
            float* dstRow = dst.data() + static_cast<size_t>(y * width);

            for (int32_t d = -radius; d <= radius; ++d)
            {
                const int32_t sy = std::clamp(y + d, 0, height - 1);
                const float w = kernel[static_cast<size_t>(d + radius)];
                const math::Vector wVec{ w };
                const float* tmpRow = tmp.data() + static_cast<size_t>(sy * width);
                int32_t x = 0;

                for (; x + 4 <= width; x += 4)
                {
                    const math::Vector cur = math::Vector::Load(dstRow + x);
                    math::Vector::Load(tmpRow + x).MultiplyAdd(wVec, cur).Store(dstRow + x);
                }

                for (; x < width; ++x)
                {
                    dstRow[x] += w * tmpRow[x];
                }
            }
        }

        return dst;
    }

    std::vector<float> SampleScalarField(std::span<const float> sphere_values,
                                         std::span<const BilinearStencil> stencils,
                                         int32_t width,
                                         int32_t height,
                                         double sigma_px)
    {
        const int32_t count = width * height;
        std::vector<float> raw(static_cast<size_t>(count), 0.0f);

        for (int32_t i = 0; i < count; ++i)
        {
            const BilinearStencil& st = stencils[static_cast<size_t>(i)];
            float acc = 0.0f;

            for (int32_t k = 0; k < st.Count; ++k)
            {
                acc += st.Weights[static_cast<size_t>(k)] * sphere_values[static_cast<size_t>(st.Indices[static_cast<size_t>(k)])];
            }

            raw[static_cast<size_t>(i)] = acc;
        }

        return GaussianBlur2D(raw, width, height, sigma_px);
    }

    float Percentile(std::vector<float> values, double fraction)
    {
        if (values.empty())
        {
            return 0.0f;
        }

        const double clamped = std::clamp(fraction, 0.0, 1.0);
        const size_t idx = static_cast<size_t>(clamped * static_cast<double>(values.size() - 1u));
        std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(idx), values.end());
        return values[idx];
    }

    float Smoothstep(float edge0, float edge1, float x) noexcept
    {
        const float t = std::clamp((x - edge0) / std::max(edge1 - edge0, 1e-6f), 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    }
}
