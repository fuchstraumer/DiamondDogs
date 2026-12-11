#include "CaptureImport.hpp"
#include "geo/Healpix.hpp"
#include <nlohmann/json.hpp>
#include <cmath>
#include <format>
#include <fstream>

namespace planet_view
{
    namespace
    {
        constexpr double k_MetresPerKm = 1000.0;

        [[nodiscard]] std::string FrameTimeList(const CaptureIndex& index)
        {
            std::string list;

            for (const RawFrameInfo& frame : index.Frames)
            {
                list += std::format("{}{:.4f}", list.empty() ? "" : ", ", frame.TimeMy);
            }

            return list;
        }
    }

    std::expected<CaptureIndex, std::string> ReadCaptureIndex(const std::filesystem::path& captureDir)
    {
        const std::filesystem::path indexPath = captureDir / "raw_frames.json";
        std::ifstream file(indexPath);

        if (!file)
        {
            return std::unexpected(std::format("cannot open {} (run PlanetContinuumSphere with --dump-raw-window)",
                                               indexPath.string()));
        }

        const nlohmann::json json = nlohmann::json::parse(file, nullptr, false);

        if (json.is_discarded() || !json.contains("order") || !json.contains("cells") || !json.contains("frames"))
        {
            return std::unexpected(std::format("{} is not a raw frame index", indexPath.string()));
        }

        CaptureIndex index
        {
            .Dir = captureDir,
            .Order = json["order"].get<uint32_t>(),
            .CellCount = json["cells"].get<uint64_t>(),
            .Law = k_ContinuumV1ElevationLaw,
            .LawFromCapture = false,
            .Frames = {},
        };

        if (index.Order > geo::k_HealpixMaxOrder || index.CellCount != geo::HealpixPixelCount(index.Order))
        {
            return std::unexpected(std::format("{}: {} cells do not match order {}", indexPath.string(),
                                               index.CellCount, index.Order));
        }

        if (json.contains("elevation"))
        {
            const nlohmann::json& law = json["elevation"];
            index.Law = ElevationLaw
            {
                .T0Km = law["t0_km"].get<double>(),
                .ElevPerT = law["elev_per_t"].get<double>(),
                .OceanFloorKm = law["ocean_floor_km"].get<double>(),
                .LandEpsKm = law["land_eps_km"].get<double>(),
            };
            index.LawFromCapture = true;
        }

        for (const nlohmann::json& frame : json["frames"])
        {
            index.Frames.push_back(RawFrameInfo{ frame["t_my"].get<double>(), frame["sea_level_km"].get<double>() });
        }

        if (index.Frames.empty())
        {
            return std::unexpected(std::format("{} lists no frames", indexPath.string()));
        }

        return index;
    }

    std::expected<uint32_t, std::string> PickFrame(const CaptureIndex& index, double timeMy)
    {
        const double first = index.Frames.front().TimeMy;
        const double last = index.Frames.back().TimeMy;

        if (!(timeMy >= first && timeMy <= last))
        {
            return std::unexpected(std::format("--time-my={} is outside the capture ({:.4f} to {:.4f} My); frames: {}",
                                               timeMy, first, last, FrameTimeList(index)));
        }

        uint32_t best = 0u;

        for (uint32_t i = 1u; i < index.Frames.size(); ++i)
        {
            if (std::abs(index.Frames[i].TimeMy - timeMy) < std::abs(index.Frames[best].TimeMy - timeMy))
            {
                best = i;
            }
        }

        return best;
    }

    std::expected<HeightField, std::string> ImportHeightField(const CaptureIndex& index, uint32_t frame)
    {
        const std::filesystem::path framesPath = index.Dir / "T_frames.f32";
        std::ifstream file(framesPath, std::ios::binary);

        if (!file)
        {
            return std::unexpected(std::format("cannot open {}", framesPath.string()));
        }

        const uint64_t frameBytes = index.CellCount * sizeof(float);
        const uint64_t expectedBytes = frameBytes * index.Frames.size();
        const uint64_t fileBytes = std::filesystem::file_size(framesPath);

        if (fileBytes != expectedBytes)
        {
            return std::unexpected(std::format("{} holds {} bytes; {} frames of {} cells need {}", framesPath.string(),
                                               fileBytes, index.Frames.size(), index.CellCount, expectedBytes));
        }

        std::vector<float> thickness_km(index.CellCount);
        file.seekg(static_cast<std::streamoff>(frameBytes * frame));
        file.read(reinterpret_cast<char*>(thickness_km.data()), static_cast<std::streamsize>(frameBytes));

        if (!file)
        {
            return std::unexpected(std::format("cannot read frame {} of {}", frame, framesPath.string()));
        }

        const ElevationLaw& law = index.Law;
        const double seaLevelKm = index.Frames[frame].SeaLevelKm;
        HeightField field{ .Order = index.Order, .Elevation_m = std::vector<float>(index.CellCount) };

        for (uint64_t cell = 0u; cell < index.CellCount; ++cell)
        {
            const double t = static_cast<double>(thickness_km[cell]);
            const double elevationKm = (t > law.LandEpsKm) ? (t - law.T0Km) * law.ElevPerT : law.OceanFloorKm;
            field.Elevation_m[cell] = static_cast<float>((elevationKm - seaLevelKm) * k_MetresPerKm);
        }

        return field;
    }
}
