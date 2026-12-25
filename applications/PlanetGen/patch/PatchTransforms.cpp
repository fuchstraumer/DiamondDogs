#include "PatchTransforms.hpp"
#include "BasinRim.hpp"
#include "ContinuumArchive.hpp"
#include "DescriptorFile.hpp"
#include "FoldFields.hpp"
#include "PatchTypes.hpp"
#include "PlanetConstants.hpp"
#include "RockCracks.hpp"
#include "TerraneStrata.hpp"
#include "TerraneWeld.hpp"
#include "containers/SmallVector.hpp"
#include "geo/Healpix.hpp"
#include "geo/Strata.hpp"
#include "math/Math.hpp"
#include "math/MathDouble.hpp"
#include "math/MathStorage.hpp"
#include "math/MathWide.hpp"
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
    constexpr double k_DegToRad{ std::numbers::pi / 180.0 };
    constexpr double k_RadToDeg{ 180.0 / std::numbers::pi };
    constexpr double k_DamageWeakest{ 2.0 };
    constexpr double k_DamageFull{ 0.5 };
    constexpr float k_DefaultSeaBasinThickKm{ 20.0f };
    // reads every second frame of the planet's past (10 My apart)
    constexpr int32_t k_PastFrameStep{ 2 };
    // eruptions are planned this far ahead, longer than any erosion run so far (7.5 My)
    constexpr double k_EruptionSpanMy{ 25.0 };
    // lava and ash reach at most this far from their vent
    constexpr double k_EruptionReachKm{ 90.0 };
    // an edge detail needs this many cells
    constexpr double k_BendCells{ 2.5 };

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

    // The stencils of a patch, one plane per tap. An unused tap has weight 0 and the first index.
    struct StencilPlanes
    {
        std::array<std::vector<int32_t>, 4> Indices;
        std::array<std::vector<float>, 4> Weights;
        // cells with fewer than 4 taps: an exact hit on a pixel centre
        std::vector<int32_t> ShortCells;
    };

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
    [[nodiscard]] uint64_t NestedIndexOfFacePoint(const geo::HealpixFacePoint& point,
        uint32_t order) noexcept;
    [[nodiscard]] BilinearStencil MakeHealpixStencil(const math::Double3& dir,
                                                     const geo::HealpixFacePoint& point,
                                                     uint32_t order) noexcept;
    void StoreStencil(StencilPlanes& io_planes, int32_t cell, const BilinearStencil& stencil);
    // terrane_ids is sorted and matches patch.Strata.
    std::vector<float> MarkedCover(const planet::patch::PatchGrid2D& patch,
                                   std::span<const int32_t> terrane_ids);
    [[nodiscard]] std::vector<float> GaussianBlur2D(std::span<const float> src,
                                                    int32_t width,
                                                    int32_t height,
                                                    double sigma_px);
    [[nodiscard]] std::vector<float> SampleScalarField(std::span<const float> sphere_values,
                                                       const StencilPlanes& stencils,
                                                       int32_t width,
                                                       int32_t height,
                                                       double sigma_px);
    [[nodiscard]] float HeaviestId(std::span<const float> ids, const BilinearStencil& stencil) noexcept;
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

        const std::optional<DescriptorResult> recorded = LoadRecordedPlanet(metaPath);

        if (recorded.has_value())
        {
            if (!recorded->Succeeded())
            {
                return std::unexpected(PatchError::InvalidMetadata);
            }

            out.Planet = recorded->Descriptor;
        }

        out.PlanetRadiusKm = MakePlanetConstants(out.Planet.value_or(PlanetDescriptor{})).RadiusKm;
        const double sphereKm2 = 4.0 * std::numbers::pi * out.PlanetRadiusKm * out.PlanetRadiusKm;
        out.CellKm = std::sqrt(sphereKm2 / static_cast<double>(out.CellCount));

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

            const math::DoubleVector t0Lanes = math::DoubleVector::Replicate(t0Km);
            const math::DoubleVector perTLanes = math::DoubleVector::Replicate(elevPerT);
            const math::DoubleVector floorLanes = math::DoubleVector::Replicate(oceanFloorKm);
            const math::DoubleVector oneLanes = math::DoubleVector::Replicate(1.0);
            const float blendKm = std::max(static_cast<float>(oceanBlendKm), 1e-6f);
            const math::FloatVector8 blendSpan = math::FloatVector8::Replicate(blendKm);
            const math::FloatVector8 zero8 = math::FloatVector8::Zero();
            const math::FloatVector8 one8 = math::FloatVector8::Replicate(1.0f);
            const math::FloatVector8 minusTwo8 = math::FloatVector8::Replicate(-2.0f);
            const math::FloatVector8 three8 = math::FloatVector8::Replicate(3.0f);

            // CellCount is 12 * 4^order, so there is no tail after the groups of 4
            for (int32_t i = 0; i < out.CellCount; i += 4)
            {
                // The smoothstep is float math, 8 lanes wide. The last group overlaps and computes the
                // same values.
                const int32_t wide = std::min(i, out.CellCount - 8);
                math::FloatVector8 t = math::FloatVector8::Load(out.ThicknessKm.data() + wide) / blendSpan;
                t = math::Select(t.CompareLess(zero8), t, zero8);
                t = math::Select(t.CompareGreater(one8), t, one8);
                std::array<float, 16> blend;
                const math::FloatVector8 smoothA = t * t * minusTwo8.MultiplyAdd(t, three8);
                smoothA.Store(blend.data());
                t = math::FloatVector8::Load(tPrevVec.data() + wide) / blendSpan;
                t = math::Select(t.CompareLess(zero8), t, zero8);
                t = math::Select(t.CompareGreater(one8), t, one8);
                const math::FloatVector8 smoothB = t * t * minusTwo8.MultiplyAdd(t, three8);
                smoothB.Store(blend.data() + 8);

                const math::DoubleVector tA = math::DoubleVector::LoadFloat(out.ThicknessKm.data() + i);
                const math::DoubleVector tB = math::DoubleVector::LoadFloat(tPrevVec.data() + i);
                const math::DoubleVector airyA = (tA - t0Lanes) * perTLanes;
                const math::DoubleVector airyB = (tB - t0Lanes) * perTLanes;
                const math::DoubleVector ocA = hasOceanElev
                    ? math::DoubleVector::LoadFloat(oceanNow.data() + i)
                    : floorLanes;
                const math::DoubleVector ocB = hasOceanElev
                    ? math::DoubleVector::LoadFloat(oceanPrev.data() + i)
                    : floorLanes;
                const math::DoubleVector bA = math::DoubleVector::LoadFloat(blend.data() + (i - wide));
                const math::DoubleVector bB = math::DoubleVector::LoadFloat(blend.data() + 8 + (i - wide));
                math::DoubleVector hA = tA.MultiplyAdd(perTLanes, ocA).MultiplyAdd(oneLanes - bA, airyA * bA);
                math::DoubleVector hB = tB.MultiplyAdd(perTLanes, ocB).MultiplyAdd(oneLanes - bB, airyB * bB);

                if (hasFlex)
                {
                    hA += math::DoubleVector::LoadFloat(flexNow.data() + i);
                    hB += math::DoubleVector::LoadFloat(flexPrev.data() + i);
                }

                if (hasDyn)
                {
                    hA += math::DoubleVector::LoadFloat(dynNow.data() + i);
                    hB += math::DoubleVector::LoadFloat(dynPrev.data() + i);
                }

                hA.StoreFloat(elevNow.data() + i);
                hB.StoreFloat(elevPrev.data() + i);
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

            const math::FloatVector8 riseLanes = math::FloatVector8::Replicate(seaRise);
            const math::FloatVector8 invLanes = math::FloatVector8::Replicate(invNextMy);
            size_t i = 0u;

            for (; i + 8u <= elevNext.size(); i += 8u)
            {
                const math::FloatVector8 rise = math::FloatVector8::Load(elevNext.data() + i) -
                    math::FloatVector8::Load(elevNow.data() + i);
                ((rise - riseLanes) * invLanes).Store(elevNext.data() + i);
            }

            for (; i < elevNext.size(); ++i)
            {
                elevNext[i] = (elevNext[i] - elevNow[i] - seaRise) * invNextMy;
            }

            KeepLastingUplift(elevNext, out.UpliftMmYr);
        }

        // Damage -> KMult. The rock layers carry the strength of the rock.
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
        if (hasDamage)
        {
            const math::DoubleVector zero = math::DoubleVector::Zero();
            const math::DoubleVector one = math::DoubleVector::Replicate(1.0);
            const math::DoubleVector full = math::DoubleVector::Replicate(k_DamageFull);
            const math::DoubleVector gain = math::DoubleVector::Replicate(k_DamageWeakest - 1.0);
            const math::DoubleVector thinnest = math::DoubleVector::Replicate(1e-6);

            // CellCount is 12 * 4^order, so there is no tail
            for (int32_t i = 0; i < out.CellCount; i += 4)
            {
                const math::DoubleVector thickness =
                    math::DoubleVector::LoadFloat(out.ThicknessKm.data() + i);
                math::DoubleVector fraction =
                    (math::DoubleVector::LoadFloat(damage.data() + i) / thickness) / full;
                fraction = math::Select(fraction.CompareLess(zero), fraction, zero);
                fraction = math::Select(fraction.CompareGreater(one), fraction, one);
                const math::DoubleVector multiplier = gain.MultiplyAdd(fraction, one);
                const math::VectorMaskD isThick = thickness.CompareGreater(thinnest);
                math::Select(isThick, one, multiplier).StoreFloat(out.KMult.data() + i);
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

        if (archive.has_value() && archive->FindChannel("vel_div").has_value())
        {
            ReadChannelFrame(archive, run_dir, "vel_div", "vel_div_frames.f32", chosenFrame, out.CellCount, 1, out.VelDivPerMy);
        }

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

        out.HasWornMarker = archive.has_value() && archive->FindChannel("worn_km").has_value() &&
                            archive->FindChannel("meta_grade").has_value();

        if (out.HasWornMarker)
        {
            ReadChannelFrame(archive, run_dir, "worn_km", "worn_km_frames.f32", chosenFrame, out.CellCount, 1, out.ExhumationKm);
            ReadChannelFrame(archive, run_dir, "meta_grade", "meta_grade_frames.f32", chosenFrame, out.CellCount, 1, out.BottomGrade);
            std::vector<float> warmMy;
            std::vector<float> coolMy;

            if (ReadChannelFrame(archive, run_dir, "warm_carbonate_my", "warm_carbonate_my_frames.f32", chosenFrame, out.CellCount, 1, warmMy) &&
                ReadChannelFrame(archive, run_dir, "cool_clastic_my", "cool_clastic_my_frames.f32", chosenFrame, out.CellCount, 1, coolMy))
            {
                out.ShelfCoverM = ShelfCoverM(warmMy, coolMy);
            }
        }
        else if ((archive.has_value() && archive->FindChannel("peak_burial").has_value()) ||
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

        if (archive.has_value() && archive->FindChannel("peak_damage").has_value())
        {
            ReadChannelFrame(archive, run_dir, "peak_damage", "peak_damage_frames.f32", chosenFrame, out.CellCount, 1, out.PeakDamage);
        }

        if (archive.has_value() && archive->FindChannel("last_orogeny_my").has_value() && archive->FindChannel("damage").has_value())
        {
            ReadChannelFrame(archive, run_dir, "last_orogeny_my", "last_orogeny_my_frames.f32", chosenFrame, out.CellCount, 1, out.LastOrogenyMy);
            ReadChannelFrame(archive, run_dir, "damage", "damage_frames.f32", chosenFrame, out.CellCount, 1, out.DamageNow);
            const math::FloatVector8 thinnest = math::FloatVector8::Replicate(1.0e-6f);

            // the channel has thickness x damage; CellCount is 12 * 4^order, so there is no tail from order 1 on
            for (size_t i = 0u; i + 8u <= out.DamageNow.size(); i += 8u)
            {
                const math::FloatVector8 thickness = math::FloatVector8::Load(out.ThicknessKm.data() + i).Max(thinnest);
                (math::FloatVector8::Load(out.DamageNow.data() + i) / thickness).Store(out.DamageNow.data() + i);
            }
        }

        if (archive.has_value() && archive->FindChannel("volc_source").has_value() && archive->FindChannel("last_eruption_my").has_value())
        {
            ReadChannelFrame(archive, run_dir, "volc_source", "volc_source_frames.f32", chosenFrame, out.CellCount, 1, out.VolcSource);
            ReadChannelFrame(archive, run_dir, "last_eruption_my", "last_eruption_my_frames.f32", chosenFrame, out.CellCount, 1, out.LastEruptionMy);
        }

        if (!out.TerraneId.empty())
        {
            TerranePastBuilder pasts{ out.Order };
            std::vector<float> pastId;
            std::vector<float> pastThickness;
            std::vector<float> pastElevation;

            for (int32_t frame = chosenFrame; frame > 0; frame -= k_PastFrameStep)
            {
                const nlohmann::json& pastJson = framesJson[static_cast<size_t>(frame)];
                const double startMy = framesJson[static_cast<size_t>(std::max(frame - k_PastFrameStep, 0))].value("t_my", 0.0);

                if (ReadChannelFrame(archive, run_dir, "terrane_id", "terrane_id_frames.f32", frame, out.CellCount, 1, pastId) &&
                    ReadChannelFrame(archive, run_dir, "T", "T_frames.f32", frame, out.CellCount, 1, pastThickness) &&
                    ReadChannelFrame(archive, run_dir, "elevation", "elevation_frames.f32", frame, out.CellCount, 1, pastElevation))
                {
                    pasts.AddFrame(pastId, pastThickness, pastElevation, pastJson.value("sea_level_km", -0.5), pastJson.value("t_my", 0.0) - startMy);
                }
            }

            out.TerranePasts = pasts.Finish();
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

    PatchResult<std::vector<float>> LoadRockCracks(const std::filesystem::path& run_dir,
                                                   const ContinuumFrameData& frame,
                                                   const PatchGridSpec& spec)
    {
        const std::filesystem::path archivePath = run_dir / "continuum.pcon";

        if (!frame.HasWornMarker || !std::filesystem::exists(archivePath))
        {
            return std::vector<float>{};
        }

        const std::expected<ContinuumArchiveReader, PconError> archive = ContinuumArchiveReader::Open(archivePath);
        std::ifstream metaFile{ run_dir / "raw_frames.json" };
        const nlohmann::json meta = nlohmann::json::parse(metaFile, nullptr, false);

        if (!archive.has_value() || meta.is_discarded())
        {
            return std::unexpected(PatchError::IoError);
        }

        std::vector<CrackFrame> frames;
        frames.reserve(static_cast<size_t>(frame.FrameIndex) + 1u);

        for (int32_t i = 0; i <= frame.FrameIndex; ++i)
        {
            frames.push_back(CrackFrame
            {
                .TimeMy = meta["frames"][static_cast<size_t>(i)].value("t_my", 0.0),
                .StrainPerMy = archive->ReadFloatFrameView("edot", i),
                .MagmaKm = archive->ReadFloatFrameView("volc", i),
                .WornKm = archive->ReadFloatFrameView("worn_km", i),
                .VelEastMmYr = archive->ReadFloatFrameView("vel_east", i),
                .VelNorthMmYr = archive->ReadFloatFrameView("vel_north", i),
            });
            const CrackFrame& last = frames.back();
            const size_t cellCount = static_cast<size_t>(frame.CellCount);

            if (last.StrainPerMy.size() != cellCount || last.MagmaKm.size() != cellCount || last.WornKm.size() != cellCount ||
                last.VelEastMmYr.size() != cellCount || last.VelNorthMmYr.size() != cellCount)
            {
                return std::vector<float>{};
            }
        }

        const TangentBasis basis = BuildTangentBasis(spec.CenterLatDeg, spec.CenterLonDeg);
        const double fullKm = spec.SizeKm * static_cast<double>(spec.InnerPx + (2 * spec.MarginPx)) / static_cast<double>(spec.InnerPx);
        // the corner of the patch, and four cells for the smoothing
        const double reachRad = std::atan(fullKm * std::numbers::sqrt2 * 0.5 / frame.PlanetRadiusKm) + (4.0 * frame.CellKm / frame.PlanetRadiusKm);
        const double nearest = std::cos(reachRad);
        std::vector<int32_t> cells;

        // SIMD exception (b): a list of the cells that pass, and most do not
        for (int32_t i = 0; i < frame.CellCount; ++i)
        {
            if (frame.ThicknessKm[static_cast<size_t>(i)] > k_DefaultSeaBasinThickKm &&
                geo::HealpixPixelCenter(static_cast<uint64_t>(i), frame.Order).Dot(basis.Center) >= nearest)
            {
                cells.push_back(i);
            }
        }

        const std::vector<float> strain = SurfaceRockStrain(frame.Order, frame.PlanetRadiusKm, frames, cells);
        const std::vector<float> joints = JointsPerMetreLog10(strain);
        std::vector<float> cracks(static_cast<size_t>(frame.CellCount), k_BeltJointsLog10);

        for (size_t i = 0u; i < cells.size(); ++i)
        {
            cracks[static_cast<size_t>(cells[i])] = joints[i];
        }

        return cracks;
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
        patch.Planet = frame.Planet;
        // from the centre of the patch, so that every patch with one centre has one frame
        patch.OriginXM = -0.5 * static_cast<double>(fullPx) * dxM;
        patch.OriginYM = patch.OriginXM;

        patch.LatDeg.resize(static_cast<size_t>(cellCount));
        patch.LonDeg.resize(static_cast<size_t>(cellCount));
        StencilPlanes stencils;

        for (size_t tap = 0u; tap < 4u; ++tap)
        {
            stencils.Indices[tap].resize(static_cast<size_t>(cellCount));
            stencils.Weights[tap].resize(static_cast<size_t>(cellCount));
        }

        std::vector<int32_t> nearestPix(static_cast<size_t>(cellCount));

        const TangentBasis basis = BuildTangentBasis(spec.CenterLatDeg, spec.CenterLonDeg);
        const double halfCenter = 0.5 * static_cast<double>(fullPx - 1);
        const double invEarthR = 1.0 / frame.PlanetRadiusKm;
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
                    const geo::HealpixFacePoint point = geo::HealpixDirectionToFace(dir);
                    const BilinearStencil stencil = MakeHealpixStencil(dir, point, frame.Order);
                    StoreStencil(stencils, row * fullPx + col + lane, stencil);
                    nearestPix[idx] = static_cast<int32_t>(NestedIndexOfFacePoint(point, frame.Order));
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
                const geo::HealpixFacePoint point = geo::HealpixDirectionToFace(dir);
                StoreStencil(stencils, row * fullPx + col, MakeHealpixStencil(dir, point, frame.Order));
                nearestPix[idx] = static_cast<int32_t>(NestedIndexOfFacePoint(point, frame.Order));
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
            const math::FloatVector8 zero = math::FloatVector8::Zero();
            const math::FloatVector8 one = math::FloatVector8::Replicate(1.0f);
            int32_t i = 0;

            for (; i + 8 <= cellCount; i += 8)
            {
                // there is no byte gather, so the lanes are read one by one
                std::array<uint8_t, 8> l0Ocean;

                for (int32_t lane = 0; lane < 8; ++lane)
                {
                    const int32_t pixel = nearestPix[static_cast<size_t>(i + lane)];
                    l0Ocean[static_cast<size_t>(lane)] = frame.ConnectedOcean[static_cast<size_t>(pixel)];
                }

                const math::VectorMask8 isOcean = math::VectorMask8::LoadBytes(l0Ocean.data()) &
                    math::FloatVector8::Load(patch.StartM.data() + i).CompareLessOrEqual(zero);
                math::Select(isOcean, zero, one).Store(rawOcean.data() + i);
            }

            for (; i < cellCount; ++i)
            {
                const size_t idx = static_cast<size_t>(i);
                const bool l0Ocean = frame.ConnectedOcean[static_cast<size_t>(nearestPix[idx])] != 0u;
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

                const math::DoubleVector eastX = math::DoubleVector::Replicate(basis.East.x);
                const math::DoubleVector eastY = math::DoubleVector::Replicate(basis.East.y);
                const math::DoubleVector eastZ = math::DoubleVector::Replicate(basis.East.z);
                const math::DoubleVector northX = math::DoubleVector::Replicate(basis.North.x);
                const math::DoubleVector northY = math::DoubleVector::Replicate(basis.North.y);
                const math::DoubleVector northZ = math::DoubleVector::Replicate(basis.North.z);
                const math::DoubleVector zero = math::DoubleVector::Zero();
                const math::DoubleVector one = math::DoubleVector::Replicate(1.0);
                const math::DoubleVector two = math::DoubleVector::Replicate(2.0);
                const math::DoubleVector shortest = math::DoubleVector::Replicate(1e-8);
                const math::IntVector4 stride = math::IntVector4::Replicate(3);
                const float* strike = frame.FoldStrikeXyz.data();

                // CellCount is 12 * 4^order, so there is no tail
                for (int32_t i = 0; i < frame.CellCount; i += 4)
                {
                    const math::IntVector4 at = math::IntVector4{ i, i + 1, i + 2, i + 3 } * stride;
                    const math::DoubleVector stX = math::DoubleVector::GatherFloat(strike, at);
                    const math::DoubleVector stY = math::DoubleVector::GatherFloat(strike + 1, at);
                    const math::DoubleVector stZ = math::DoubleVector::GatherFloat(strike + 2, at);
                    const math::DoubleVector sx = stZ.MultiplyAdd(eastZ, stX.MultiplyAdd(eastX, stY * eastY));
                    const math::DoubleVector sy =
                        stZ.MultiplyAdd(northZ, stX.MultiplyAdd(northX, stY * northY));
                    const math::DoubleVector s2 = sx.MultiplyAdd(sx, sy * sy);
                    math::DoubleVector w =
                        one - math::DoubleVector::LoadFloat(frame.FoldShortening.data() + i);
                    w = math::Select(w.CompareLess(zero), w, zero);
                    w = math::Select(w.CompareGreater(one), w, one);
                    const math::VectorMaskD hasStrike = s2.CompareGreater(shortest);
                    const math::DoubleVector cosine = w * sx.MultiplyAdd(sx, -(sy * sy)) / s2;
                    const math::DoubleVector sine = w * (two * sx * sy) / s2;
                    math::Select(hasStrike, zero, cosine).StoreFloat(qCos.data() + i);
                    math::Select(hasStrike, zero, sine).StoreFloat(qSin.data() + i);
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

        if (!frame.VelDivPerMy.empty())
        {
            patch.SqueezePerMy = SampleScalarField(frame.VelDivPerMy, stencils, fullPx, fullPx, sigmaPx);

            for (float& value : patch.SqueezePerMy)
            {
                value = std::max(-value, 0.0f);
            }
        }

        if (spec.FaultHealMy > 0.0 && !frame.LastOrogenyMy.empty() && !frame.DamageNow.empty())
        {
            const std::vector<float> fresh = FaultFreshness(frame.LastOrogenyMy, frame.DamageNow, frame.TimeMy, spec.FaultHealMy);
            patch.FaultFresh = SampleScalarField(fresh, stencils, fullPx, fullPx, sigmaPx);
        }

        if (!frame.ExhumationKm.empty())
        {
            patch.ExhumationKm = SampleScalarField(frame.ExhumationKm, stencils, fullPx, fullPx, sigmaPx);
        }

        if (!frame.BottomGrade.empty())
        {
            patch.BottomGrade = SampleScalarField(frame.BottomGrade, stencils, fullPx, fullPx, sigmaPx);
        }

        if (!frame.CracksLog10.empty())
        {
            patch.CracksLog10 = SampleScalarField(frame.CracksLog10, stencils, fullPx, fullPx, sigmaPx);
        }

        if (!frame.ShelfCoverM.empty())
        {
            patch.ShelfCoverM = SampleScalarField(frame.ShelfCoverM, stencils, fullPx, fullPx, sigmaPx);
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

            const math::DoubleVector cellM = math::DoubleVector::Replicate(dxM);
            const math::DoubleVector halfCellM = math::DoubleVector::Replicate(0.5 * dxM);
            const math::DoubleVector originX = math::DoubleVector::Replicate(patch.OriginXM);
            const math::DoubleVector originY = math::DoubleVector::Replicate(patch.OriginYM);
            const math::DoubleVector one = math::DoubleVector::Replicate(1.0);

            // the lanes past the last cell are computed and not used
            for (int32_t first = 0; first < cellCount; first += 4)
            {
                const math::IntVector4 cells =
                    math::IntVector4{ 0, 1, 2, 3 } + math::IntVector4::Replicate(first);
                math::Int4 cell{};
                cells.Store(cell);
                const math::IntVector4 columns{ cell[0] % fullPx,
                                                cell[1] % fullPx,
                                                cell[2] % fullPx,
                                                cell[3] % fullPx };
                const math::IntVector4 rows{ cell[0] / fullPx,
                                             cell[1] / fullPx,
                                             cell[2] / fullPx,
                                             cell[3] / fullPx };
                const std::array<math::DoubleVector, 2> place
                {
                    math::DoubleVector::FromInt(columns).MultiplyAdd(cellM, originX),
                    math::DoubleVector::FromInt(rows).MultiplyAdd(cellM, originY),
                };
                const std::array<math::DoubleVector, 2> bent =
                    geo::BendStrataEdge4(place, std::numeric_limits<double>::infinity(), k_BendCells * dxM);
                const math::DoubleVector gx = (bent[0] + halfCellM) * 1.0e-3 * invEarthR;
                const math::DoubleVector gy = -(bent[1] + halfCellM) * 1.0e-3 * invEarthR;
                const math::DoubleVector3x4 rawDir = north4.MultiplyAdd(gy, east4.MultiplyAdd(gx, center4));
                const math::DoubleVector length2 =
                    rawDir.z.MultiplyAdd(rawDir.z, rawDir.x.MultiplyAdd(rawDir.x, rawDir.y * rawDir.y));
                const math::DoubleVector3x4 dirs = rawDir * (one / length2.Sqrt());
                math::Double4 dirX;
                math::Double4 dirY;
                math::Double4 dirZ;
                dirs.x.Store(&dirX.x);
                dirs.y.Store(&dirY.x);
                dirs.z.Store(&dirZ.x);

                for (int32_t lane = 0; lane < std::min(cellCount - first, 4); ++lane)
                {
                    const size_t at = static_cast<size_t>(lane);
                    const math::Double3 dir{ dirX[at], dirY[at], dirZ[at] };
                    const geo::HealpixFacePoint point = geo::HealpixDirectionToFace(dir);
                    const BilinearStencil stencil = MakeHealpixStencil(dir, point, frame.Order);
                    patch.TerraneId[static_cast<size_t>(first + lane)] = HeaviestId(frame.TerraneId, stencil);
                }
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
                const double gx = pxKm / frame.PlanetRadiusKm;
                const double gy = pyKm / frame.PlanetRadiusKm;
                const math::Double3 rawDir{
                    basis.Center.x + gx * basis.East.x + gy * basis.North.x,
                    basis.Center.y + gx * basis.East.y + gy * basis.North.y,
                    basis.Center.z + gx * basis.East.z + gy * basis.North.z,
                };
                const double invLen = 1.0 / std::sqrt(rawDir.x * rawDir.x + rawDir.y * rawDir.y + rawDir.z * rawDir.z);
                const math::Double3 dir{ rawDir.x * invLen, rawDir.y * invLen, rawDir.z * invLen };

                const BilinearStencil st =
                    MakeHealpixStencil(dir, geo::HealpixDirectionToFace(dir), frame.Order);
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
            // ctxPx is at least 8. The last group overlaps the one before it and finds the same receivers.
            for (int32_t next = 1; next < ctxPx - 1; next += 4)
            {
                const int32_t idx = row * ctxPx + std::min(next, ctxPx - 5);
                const math::DoubleVector hSelf = math::DoubleVector::Load(filled.data() + idx);
                const math::IntVector4 group{ idx, idx + 1, idx + 2, idx + 3 };
                const math::DoubleVector cells = math::DoubleVector::FromInt(group);
                // indices in double lanes are exact, and the select then needs no narrower mask
                math::DoubleVector bestNb =
                    math::DoubleVector::FromInt(math::IntVector4::Load(parent.data() + idx));
                math::DoubleVector bestSlope = math::DoubleVector::Zero();

                for (int32_t k = 0; k < 8; ++k)
                {
                    const int32_t offset =
                        k_Dy8[static_cast<size_t>(k)] * ctxPx + k_Dx8[static_cast<size_t>(k)];
                    const math::DoubleVector drop =
                        hSelf - math::DoubleVector::Load(filled.data() + idx + offset);
                    const math::DoubleVector dist =
                        math::DoubleVector::Replicate(k_Dist8[static_cast<size_t>(k)]);
                    const math::DoubleVector slope = drop / dist;
                    // bestSlope is never below 0, so a greater slope is a real drop
                    const math::VectorMaskD isSteeper = slope.CompareGreater(bestSlope);
                    bestSlope = math::Select(isSteeper, bestSlope, slope);
                    const math::DoubleVector there =
                        cells + math::DoubleVector::Replicate(static_cast<double>(offset));
                    bestNb = math::Select(isSteeper, bestNb, there);
                }

                bestNb.StoreInt32(receiver.data() + idx);
            }

            for (int32_t col = 1; col < ctxPx - 1; ++col)
            {
                const int32_t bestNb = receiver[static_cast<size_t>(row * ctxPx + col)];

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

    PatchError DeriveFoldFields(PatchGrid2D& io_patch)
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

        return PatchError::Success;
    }

    void DeriveTerraneRock(const ContinuumFrameData& frame, const PatchGridSpec& spec, PatchGrid2D& io_patch)
    {
        const size_t cellCount = io_patch.StartM.size();
        const std::vector<float> seams = SeamFactors(io_patch.TerraneId, io_patch.Ocean, io_patch.Width, io_patch.Height, io_patch.DxM, spec.SeamSoftness);
        std::vector<int32_t> ids(cellCount);

        size_t idCount = 0u;

        for (size_t i = 0u; i < cellCount; ++i)
        {
            io_patch.KMult[i] *= io_patch.FaultFresh.empty() ? seams[i] : (1.0f + ((seams[i] - 1.0f) * io_patch.FaultFresh[i]));
            const int32_t id = static_cast<int32_t>(io_patch.TerraneId[i]);

            // neighbours mostly share an id, so we keep one of each run and the sort stays small
            if (idCount == 0u || ids[idCount - 1u] != id)
            {
                ids[idCount] = id;
                ++idCount;
            }
        }

        ids.resize(idCount);
        std::ranges::sort(ids);
        ids.erase(std::ranges::unique(ids).begin(), ids.end());
        const TangentBasis basis = BuildTangentBasis(spec.CenterLatDeg, spec.CenterLonDeg);
        const std::vector<TerraneFacts> facts = GatherTerraneFacts(frame, ids, basis.East, basis.North);
        io_patch.Strata.clear();
        io_patch.Strata.reserve(facts.size());

        for (const TerraneFacts& fact : facts)
        {
            io_patch.Strata.push_back(BuildTerraneStack(fact));
        }

        FoldDirections directions
        {
            .Width = io_patch.Width,
            .Height = io_patch.Height,
            .DxM = io_patch.DxM,
            .OriginM = { io_patch.OriginXM, io_patch.OriginYM },
            .Cos2 = std::vector<float>(cellCount, 0.0f),
            .Sin2 = std::vector<float>(cellCount, 0.0f),
        };

        if (!io_patch.FoldCoherence.empty())
        {
            const math::FloatVector8 two = math::FloatVector8::Replicate(2.0f);
            size_t i = 0u;

            for (; i + 8u <= cellCount; i += 8u)
            {
                const math::FloatVector8 toEast =
                    math::FloatVector8::Load(io_patch.FoldStrikeEast.data() + i);
                const math::FloatVector8 toSouth =
                    -math::FloatVector8::Load(io_patch.FoldStrikeNorth.data() + i);
                const math::FloatVector8 coherence =
                    math::FloatVector8::Load(io_patch.FoldCoherence.data() + i);
                const math::FloatVector8 difference = toEast.MultiplyAdd(toEast, -(toSouth * toSouth));
                (coherence * difference).Store(directions.Cos2.data() + i);
                (coherence * two * toEast * toSouth).Store(directions.Sin2.data() + i);
            }

            for (; i < cellCount; ++i)
            {
                const float toEast = io_patch.FoldStrikeEast[i];
                const float toSouth = -io_patch.FoldStrikeNorth[i];
                directions.Cos2[i] = io_patch.FoldCoherence[i] * ((toEast * toEast) - (toSouth * toSouth));
                directions.Sin2[i] = io_patch.FoldCoherence[i] * 2.0f * toEast * toSouth;
            }
        }

        io_patch.Folds = BuildFoldFields(directions, io_patch.FoldShortening, io_patch.SqueezePerMy, io_patch.TerraneId, io_patch.Strata);

        if (!io_patch.ShelfCoverM.empty() && spec.Cover != CoverRule::TerraneMean)
        {
            io_patch.CoverM = MarkedCover(io_patch, ids);
            const std::vector<float> none(cellCount, 0.0f);
            io_patch.CoverFillM = PartM(io_patch.BasinFillKm.empty() ? none : io_patch.BasinFillKm);
            io_patch.CoverLavaM = PartM(io_patch.LipKm.empty() ? none : io_patch.LipKm);
            return;
        }

        // the bits of old patches depend on this loop
        io_patch.CoverM.resize(cellCount);
        int32_t lastId = ids.empty() ? 0 : ids.front();
        size_t slot = 0u;

        for (size_t i = 0u; i < cellCount; ++i)
        {
            const int32_t id = static_cast<int32_t>(io_patch.TerraneId[i]);

            if (id != lastId)
            {
                lastId = id;
                slot = static_cast<size_t>(std::ranges::lower_bound(ids, id) - ids.begin());
            }

            const double fillKm = io_patch.BasinFillKm.empty() ? 0.0 : static_cast<double>(io_patch.BasinFillKm[i]);
            const double lavaKm = io_patch.LipKm.empty() ? 0.0 : static_cast<double>(io_patch.LipKm[i]);
            const double wornKm = io_patch.ExhumationKm.empty() ? 0.0 : static_cast<double>(io_patch.ExhumationKm[i]);
            const double coverM = io_patch.Strata[slot].DepositedM + (1000.0 * (fillKm + lavaKm - wornKm));
            io_patch.CoverM[i] = static_cast<float>(std::max(coverM, 0.0));
        }
    }

    void PlacePatchEruptions(const ContinuumFrameData& frame, const PatchGridSpec& spec, PatchGrid2D& io_patch)
    {
        const TangentBasis basis = BuildTangentBasis(spec.CenterLatDeg, spec.CenterLonDeg);
        const double halfM = (0.5 * static_cast<double>(io_patch.Width) * io_patch.DxM) + (1000.0 * k_EruptionReachKm);
        io_patch.Eruptions.clear();

        for (const Eruption& eruption : PlanEruptions(frame, k_EruptionSpanMy))
        {
            const double depth = eruption.Direction.Dot(basis.Center);

            if (depth <= 0.0)
            {
                continue;
            }

            const double toM = 1000.0 * frame.PlanetRadiusKm / depth;
            const double x = eruption.Direction.Dot(basis.East) * toM;
            const double y = -eruption.Direction.Dot(basis.North) * toM;

            if (std::abs(x) <= halfM && std::abs(y) <= halfM)
            {
                io_patch.Eruptions.push_back(PatchEruption{ .Event = eruption, .XM = x, .YM = y });
            }
        }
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

        PatchResult<std::vector<float>> cracksRes = LoadRockCracks(run_dir, frame, spec);

        if (!cracksRes.has_value())
        {
            return std::unexpected(cracksRes.error());
        }

        frame.CracksLog10 = std::move(*cracksRes);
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

        const PatchError deriveErr = DeriveFoldFields(patch);

        if (deriveErr != PatchError::Success)
        {
            return std::unexpected(deriveErr);
        }

        if (spec.EmitStrata && !patch.TerraneId.empty())
        {
            DeriveTerraneRock(frame, spec, patch);
        }

        PlacePatchEruptions(frame, spec, patch);
        return patch;
    }
}

namespace
{
    std::vector<float> MarkedCover(const planet::patch::PatchGrid2D& patch,
                                   std::span<const int32_t> terrane_ids)
    {
        const size_t cellCount = patch.TerraneId.size();
        const std::vector<float> none(cellCount, 0.0f);
        std::vector<float> desertM(cellCount);
        int32_t lastId = -1;
        float lastDesertM = 0.0f;

        // scalar, exception (b): a search for each new id, and most cells skip it
        for (size_t i = 0u; i < cellCount; ++i)
        {
            const int32_t id = static_cast<int32_t>(patch.TerraneId[i]);

            if (id != lastId)
            {
                const auto place = std::ranges::lower_bound(terrane_ids, id);
                const planet::patch::TerraneStack& stack = patch.Strata[static_cast<size_t>(place - terrane_ids.begin())];
                lastId = id;
                lastDesertM = static_cast<float>(planet::patch::DesertCoverM(stack.Facts.Past));
            }

            desertM[i] = lastDesertM;
        }

        const planet::patch::CoverLayers layers
        {
            .ShelfM = patch.ShelfCoverM,
            .DesertM = desertM,
            .FillKm = patch.BasinFillKm.empty() ? none : patch.BasinFillKm,
            .LavaKm = patch.LipKm.empty() ? none : patch.LipKm,
            .WornKm = patch.ExhumationKm.empty() ? none : patch.ExhumationKm,
        };

        return planet::patch::CellCoverM(layers);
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

    uint64_t NestedIndexOfFacePoint(const geo::HealpixFacePoint& point, uint32_t order) noexcept
    {
        const double nside = static_cast<double>(uint64_t{ 1 } << order);
        const uint32_t last = static_cast<uint32_t>((uint64_t{ 1 } << order) - 1u);
        const uint32_t x = std::min(static_cast<uint32_t>(point.X * nside), last);
        const uint32_t y = std::min(static_cast<uint32_t>(point.Y * nside), last);
        return geo::HealpixFromFacePixel({ point.Face, x, y }, order);
    }

    BilinearStencil MakeHealpixStencil(const math::Double3& dir,
                                       const geo::HealpixFacePoint& point,
                                       uint32_t order) noexcept
    {
        const int32_t nside = 1 << static_cast<int32_t>(order);
        const double fx = point.X * static_cast<double>(nside) - 0.5;
        const double fy = point.Y * static_cast<double>(nside) - 0.5;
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
            st.Indices[0] = static_cast<int32_t>(geo::HealpixFromFacePixel({ point.Face, ux0, uy0 }, order));
            st.Indices[1] =
                static_cast<int32_t>(geo::HealpixFromFacePixel({ point.Face, ux0 + 1u, uy0 }, order));
            st.Indices[2] =
                static_cast<int32_t>(geo::HealpixFromFacePixel({ point.Face, ux0, uy0 + 1u }, order));
            st.Indices[3] =
                static_cast<int32_t>(geo::HealpixFromFacePixel({ point.Face, ux0 + 1u, uy0 + 1u }, order));
            st.Weights[0] = (1.0f - tx) * (1.0f - ty);
            st.Weights[1] = tx * (1.0f - ty);
            st.Weights[2] = (1.0f - tx) * ty;
            st.Weights[3] = tx * ty;
            return st;
        }

        // Cross-face seam fallback: inverse-distance weighted average of the 4 nearest neighbors among self + 8-ring
        const uint64_t selfPix = NestedIndexOfFacePoint(point, order);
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

    void StoreStencil(StencilPlanes& io_planes, int32_t cell, const BilinearStencil& stencil)
    {
        for (int32_t tap = 0; tap < 4; ++tap)
        {
            const bool isUsed = tap < stencil.Count;
            const size_t plane = static_cast<size_t>(tap);
            io_planes.Indices[plane][static_cast<size_t>(cell)] = stencil.Indices[isUsed ? plane : 0u];
            io_planes.Weights[plane][static_cast<size_t>(cell)] = isUsed ? stencil.Weights[plane] : 0.0f;
        }

        if (stencil.Count < 4)
        {
            io_planes.ShortCells.push_back(cell);
        }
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

        // tmp has rows of whole groups of 8, so that neither pass has a tail
        const int32_t stride = (width + 7) & ~7;
        std::vector<float> tmp(static_cast<size_t>(stride) * static_cast<size_t>(height));
        std::vector<float> dst(count);
        // one source row with its edge values repeated on both sides
        std::vector<float> padded(static_cast<size_t>(stride + 2 * radius));

        for (int32_t y = 0; y < height; ++y)
        {
            const float* srcRow = src.data() + static_cast<size_t>(y * width);
            float* tmpRow = tmp.data() + static_cast<size_t>(y * stride);
            std::fill(padded.begin(), padded.begin() + radius, srcRow[0]);
            std::copy(srcRow, srcRow + width, padded.begin() + radius);
            std::fill(padded.begin() + radius + width, padded.end(), srcRow[width - 1]);

            for (int32_t x = 0; x < stride; x += 8)
            {
                math::FloatVector8 acc = math::FloatVector8::Zero();

                for (int32_t tap = 0; tap < kLen; ++tap)
                {
                    const math::FloatVector8 weight =
                        math::FloatVector8::Replicate(kernel[static_cast<size_t>(tap)]);
                    acc = math::FloatVector8::Load(padded.data() + x + tap).MultiplyAdd(weight, acc);
                }

                acc.Store(tmpRow + x);
            }
        }

        // Vertical pass: outer tap loop d, inner contiguous SIMD across x so each row streams once through
        // L1D
        std::vector<float> sum(static_cast<size_t>(stride));

        for (int32_t y = 0; y < height; ++y)
        {
            std::fill(sum.begin(), sum.end(), 0.0f);

            for (int32_t d = -radius; d <= radius; ++d)
            {
                const int32_t sy = std::clamp(y + d, 0, height - 1);
                const float tapWeight = kernel[static_cast<size_t>(d + radius)];
                const math::FloatVector8 weight = math::FloatVector8::Replicate(tapWeight);
                const float* tmpRow = tmp.data() + static_cast<size_t>(sy * stride);

                for (int32_t x = 0; x < stride; x += 8)
                {
                    const math::FloatVector8 cur = math::FloatVector8::Load(sum.data() + x);
                    math::FloatVector8::Load(tmpRow + x).MultiplyAdd(weight, cur).Store(sum.data() + x);
                }
            }

            std::copy(sum.begin(), sum.begin() + width, dst.begin() + static_cast<size_t>(y * width));
        }

        return dst;
    }

    std::vector<float> SampleScalarField(std::span<const float> sphere_values,
                                         const StencilPlanes& stencils,
                                         int32_t width,
                                         int32_t height,
                                         double sigma_px)
    {
        const int32_t count = width * height;
        std::vector<float> raw(static_cast<size_t>(count), 0.0f);
        int32_t i = 0;

        for (; i + 8 <= count; i += 8)
        {
            math::FloatVector8 acc = math::FloatVector8::Zero();

            for (size_t tap = 0u; tap < 4u; ++tap)
            {
                const math::IntVector8 index = math::IntVector8::Load(stencils.Indices[tap].data() + i);
                const math::FloatVector8 weight = math::FloatVector8::Load(stencils.Weights[tap].data() + i);
                acc = weight.MultiplyAdd(math::FloatVector8::Gather(sphere_values.data(), index), acc);
            }

            acc.Store(raw.data() + i);
        }

        for (; i < count; ++i)
        {
            float acc = 0.0f;

            for (size_t tap = 0u; tap < 4u; ++tap)
            {
                const int32_t index = stencils.Indices[tap][static_cast<size_t>(i)];
                const float weight = stencils.Weights[tap][static_cast<size_t>(i)];
                acc += weight * sphere_values[static_cast<size_t>(index)];
            }

            raw[static_cast<size_t>(i)] = acc;
        }

        // Do these again with their one tap: an unused tap of weight 0 gives NaN where the value is infinite.
        for (const int32_t cell : stencils.ShortCells)
        {
            const int32_t index = stencils.Indices[0][static_cast<size_t>(cell)];
            raw[static_cast<size_t>(cell)] = sphere_values[static_cast<size_t>(index)] + 0.0f;
        }

        return GaussianBlur2D(raw, width, height, sigma_px);
    }

    float HeaviestId(std::span<const float> ids, const BilinearStencil& stencil) noexcept
    {
        float best = 0.0f;
        float bestWeight = -1.0f;

        for (int32_t i = 0; i < stencil.Count; ++i)
        {
            const float id = ids[static_cast<size_t>(stencil.Indices[static_cast<size_t>(i)])];
            float weight = 0.0f;

            for (int32_t k = 0; k < stencil.Count; ++k)
            {
                const bool isSame = ids[static_cast<size_t>(stencil.Indices[static_cast<size_t>(k)])] == id;
                weight += isSame ? stencil.Weights[static_cast<size_t>(k)] : 0.0f;
            }

            if (weight > bestWeight)
            {
                bestWeight = weight;
                best = id;
            }
        }

        return best;
    }

    float Smoothstep(float edge0, float edge1, float x) noexcept
    {
        const float t = std::clamp((x - edge0) / std::max(edge1 - edge0, 1e-6f), 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    }
}
