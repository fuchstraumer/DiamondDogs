#include "PatchIo.hpp"
#include "PatchTypes.hpp"
#include "geo/Strata.hpp"
#include <array>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <nlohmann/json.hpp>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace
{
    [[nodiscard]] std::string_view RockFamilyToJsonName(geo::RockFamily family) noexcept;
}

namespace planet::patch
{
    PatchError WriteNpyFloat2D(const std::filesystem::path& file_path,
                               int32_t height,
                               int32_t width,
                               std::span<const float> data)
    {
        if (height <= 0 || width <= 0 || static_cast<int32_t>(data.size()) != height * width)
        {
            return PatchError::InvalidDimensions;
        }

        std::string dict = std::format("{{'descr': '<f4', 'fortran_order': False, 'shape': ({}, {}), }}", height, width);
        const size_t preambleLen = 10u;
        const size_t totalHeader = preambleLen + dict.size() + 1u;
        const size_t pad = (64u - (totalHeader % 64u)) % 64u;
        dict.append(pad, ' ');
        dict.push_back('\n');

        const uint16_t headerLen = static_cast<uint16_t>(dict.size());
        const size_t payloadBytes = data.size() * sizeof(float);

        std::vector<char> outBuf;
        outBuf.reserve(preambleLen + dict.size() + payloadBytes);
        const std::array<char, 8> magic{ '\x93', 'N', 'U', 'M', 'P', 'Y', '\x01', '\x00' };
        outBuf.insert(outBuf.end(), magic.begin(), magic.end());
        outBuf.push_back(static_cast<char>(headerLen & 0xFFu));
        outBuf.push_back(static_cast<char>((headerLen >> 8u) & 0xFFu));
        outBuf.insert(outBuf.end(), dict.begin(), dict.end());

        const size_t payloadStart = outBuf.size();
        outBuf.resize(payloadStart + payloadBytes);
        std::memcpy(outBuf.data() + payloadStart, data.data(), payloadBytes);

        std::ofstream file{ file_path, std::ios::binary | std::ios::trunc };

        if (!file.is_open())
        {
            return PatchError::IoError;
        }

        file.write(outBuf.data(), static_cast<std::streamsize>(outBuf.size()));
        return file.good() ? PatchError::Success : PatchError::IoError;
    }

    PatchResult<std::vector<float>> ReadNpyFloat2D(const std::filesystem::path& file_path,
                                                   int32_t& out_height,
                                                   int32_t& out_width)
    {
        std::ifstream file{ file_path, std::ios::binary };

        if (!file.is_open())
        {
            return std::unexpected(PatchError::IoError);
        }

        file.seekg(0, std::ios::end);
        const std::streamoff size = file.tellg();

        if (size < 16)
        {
            return std::unexpected(PatchError::InvalidMetadata);
        }

        std::vector<char> bytes(static_cast<size_t>(size));
        file.seekg(0, std::ios::beg);
        file.read(bytes.data(), size);

        if (!file.good() || std::memcmp(bytes.data(), "\x93NUMPY", 6) != 0)
        {
            return std::unexpected(PatchError::InvalidMetadata);
        }

        const uint8_t major = static_cast<uint8_t>(bytes[6]);
        size_t headerOffset = 10u;
        size_t headerLen = 0u;

        if (major == 1u)
        {
            headerLen = static_cast<uint8_t>(bytes[8]) | (static_cast<size_t>(static_cast<uint8_t>(bytes[9])) << 8u);
        }
        else if (major == 2u && bytes.size() >= 12u)
        {
            headerOffset = 12u;
            uint32_t len32 = 0u;
            std::memcpy(&len32, bytes.data() + 8, sizeof(uint32_t));
            headerLen = static_cast<size_t>(len32);
        }
        else
        {
            return std::unexpected(PatchError::InvalidMetadata);
        }

        if (headerOffset + headerLen > bytes.size())
        {
            return std::unexpected(PatchError::InvalidMetadata);
        }

        const std::string_view hdr{ bytes.data() + headerOffset, headerLen };

        if (hdr.find("<f4") == std::string_view::npos)
        {
            return std::unexpected(PatchError::InvalidMetadata);
        }

        const size_t shapePos = hdr.find("shape");

        if (shapePos == std::string_view::npos)
        {
            return std::unexpected(PatchError::InvalidMetadata);
        }

        const size_t lparen = hdr.find('(', shapePos);
        const size_t comma = hdr.find(',', lparen);
        const size_t rparen = hdr.find(')', comma);

        if (lparen == std::string_view::npos || comma == std::string_view::npos || rparen == std::string_view::npos)
        {
            return std::unexpected(PatchError::InvalidMetadata);
        }

        auto parseInt = [](std::string_view sv, int32_t& out) -> bool
        {
            while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t'))
            {
                sv.remove_prefix(1);
            }

            while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t'))
            {
                sv.remove_suffix(1);
            }

            const auto res = std::from_chars(sv.data(), sv.data() + sv.size(), out);
            return res.ec == std::errc{};
        };

        int32_t h = 0;
        int32_t w = 0;

        if (!parseInt(hdr.substr(lparen + 1, comma - lparen - 1), h) ||
            !parseInt(hdr.substr(comma + 1, rparen - comma - 1), w) ||
            h <= 0 || w <= 0)
        {
            return std::unexpected(PatchError::InvalidDimensions);
        }

        const size_t dataOffset = headerOffset + headerLen;
        const size_t expectedBytes = static_cast<size_t>(h) * static_cast<size_t>(w) * sizeof(float);

        if (dataOffset + expectedBytes != bytes.size())
        {
            return std::unexpected(PatchError::InvalidDimensions);
        }

        std::vector<float> out(static_cast<size_t>(h) * static_cast<size_t>(w));
        std::memcpy(out.data(), bytes.data() + dataOffset, expectedBytes);
        out_height = h;
        out_width = w;
        return out;
    }

    PatchError WritePatchMetaJson(const std::filesystem::path& file_path,
                                  const PatchGrid2D& patch,
                                  const std::filesystem::path& source_run)
    {
        nlohmann::json meta;
        meta["dx_m"] = patch.DxM;
        meta["margin_px"] = patch.MarginPx;
        meta["origin_x_m"] = patch.OriginXM;
        meta["origin_y_m"] = patch.OriginYM;
        meta["center_lat_deg"] = patch.CenterLatDeg;
        meta["center_lon_deg"] = patch.CenterLonDeg;
        meta["t_my"] = patch.TimeMy;
        meta["wind_x"] = patch.WindX;
        meta["wind_y"] = patch.WindY;
        meta["sea_level_temp_c"] = patch.SeaLevelTempC;
        meta["source_run"] = source_run.string();

        const std::string text = meta.dump(2) + "\n";
        std::ofstream file{ file_path, std::ios::binary | std::ios::trunc };

        if (!file.is_open())
        {
            return PatchError::IoError;
        }

        file.write(text.data(), static_cast<std::streamsize>(text.size()));
        return file.good() ? PatchError::Success : PatchError::IoError;
    }

    PatchError WriteStrataModelJson(const std::filesystem::path& file_path,
                                    const PatchStrataModel& strata)
    {
        if (!strata.Valid)
        {
            return PatchError::InvalidArguments;
        }

        nlohmann::json j;
        j["note"] = std::format("Auto-generated L0-driven ddStrata model (dominant rock_family={})", strata.DominantFamily);
        j["fold_axis"] = { strata.Params.FoldAxis[0], strata.Params.FoldAxis[1] };
        j["dip"] = { strata.Params.Dip[0], strata.Params.Dip[1] };
        j["datum_m"] = strata.Params.Datum_m;
        j["shortening"] = strata.Params.Shortening;
        j["wavelength_m"] = strata.Params.Wavelength_m;
        j["sharpness"] = strata.Params.Sharpness;
        j["phase_rad"] = strata.Params.Phase_rad;
        j["warp_amplitude_m"] = strata.Params.WarpAmplitude_m;
        j["warp_wavelength_m"] = strata.Params.WarpWavelength_m;
        j["plunge_variation"] = strata.Params.PlungeVariation;
        j["plunge_wavelength_m"] = strata.Params.PlungeWavelength_m;
        j["fault_normal"] = { strata.Params.FaultNormal[0], strata.Params.FaultNormal[1] };
        j["fault_spacing_m"] = strata.Params.FaultSpacing_m;
        j["fault_throw_m"] = strata.Params.FaultThrow_m;
        j["seed"] = strata.Params.Seed;
        j["has_basement"] = strata.Stack.HasBasement;
        j["basement_depth_m"] = strata.Stack.BasementDepth_m;

        nlohmann::json layers = nlohmann::json::array();

        for (uint32_t i = 0u; i < strata.Stack.LayerCount; ++i)
        {
            const geo::StrataLayer& lyr = strata.Stack.Layers[i];
            const std::string name = (i < strata.LayerNames.size()) ? strata.LayerNames[i] : std::format("layer_{}", i);
            nlohmann::json lj;
            lj["name"] = name;
            lj["thickness_m"] = lyr.Thickness_m;
            lj["erodibility"] = lyr.Erodibility;
            lj["diffusivity"] = lyr.Diffusivity;
            lj["talus_deg"] = lyr.TalusAngle_deg;
            lj["scree_deg"] = lyr.ScreeAngle_deg;
            lj["family"] = RockFamilyToJsonName(lyr.Family);
            lj["color"] = { lyr.Color[0], lyr.Color[1], lyr.Color[2] };
            layers.push_back(std::move(lj));
        }

        j["layers"] = std::move(layers);

        const geo::StrataLayer& base = strata.Stack.Basement;
        nlohmann::json bj;
        bj["name"] = strata.BasementName.empty() ? "basement" : strata.BasementName;
        bj["thickness_m"] = base.Thickness_m;
        bj["erodibility"] = base.Erodibility;
        bj["diffusivity"] = base.Diffusivity;
        bj["talus_deg"] = base.TalusAngle_deg;
        bj["scree_deg"] = base.ScreeAngle_deg;
        bj["family"] = RockFamilyToJsonName(base.Family);
        bj["color"] = { base.Color[0], base.Color[1], base.Color[2] };
        j["basement"] = std::move(bj);

        const std::string text = j.dump(2) + "\n";
        std::ofstream file{ file_path, std::ios::binary | std::ios::trunc };

        if (!file.is_open())
        {
            return PatchError::IoError;
        }

        file.write(text.data(), static_cast<std::streamsize>(text.size()));
        return file.good() ? PatchError::Success : PatchError::IoError;
    }

    PatchError WritePatchDirectory(const std::filesystem::path& out_dir,
                                   const PatchGrid2D& patch,
                                   const std::filesystem::path& source_run,
                                   bool write_strata)
    {
        std::error_code ec;
        std::filesystem::create_directories(out_dir, ec);

        if (ec)
        {
            return PatchError::IoError;
        }

        auto writeIfPresent = [&](const char* name, std::span<const float> vec) -> PatchError
        {
            if (vec.empty())
            {
                return PatchError::Success;
            }

            return WriteNpyFloat2D(out_dir / name, patch.Height, patch.Width, vec);
        };

        const std::array<std::pair<const char*, std::span<const float>>, 17> fields
        {
            std::pair{ "start_m.npy", std::span<const float>{ patch.StartM } },
            std::pair{ "U_m_per_yr.npy", std::span<const float>{ patch.UMPerYr } },
            std::pair{ "K_mult.npy", std::span<const float>{ patch.KMult } },
            std::pair{ "ocean.npy", std::span<const float>{ patch.Ocean } },
            std::pair{ "edge_inflow_m2.npy", std::span<const float>{ patch.EdgeInflowM2 } },
            std::pair{ "precip.npy", std::span<const float>{ patch.Precip } },
            std::pair{ "fold_strike_east.npy", std::span<const float>{ patch.FoldStrikeEast } },
            std::pair{ "fold_strike_north.npy", std::span<const float>{ patch.FoldStrikeNorth } },
            std::pair{ "band_strength.npy", std::span<const float>{ patch.BandStrength } },
            std::pair{ "fold_wavelength_km.npy", std::span<const float>{ patch.FoldWavelengthKm } },
            std::pair{ "edot_per_my.npy", std::span<const float>{ patch.EdotPerMy } },
            std::pair{ "exhumation_km.npy", std::span<const float>{ patch.ExhumationKm } },
            std::pair{ "basin_fill_km.npy", std::span<const float>{ patch.BasinFillKm } },
            std::pair{ "volc_km.npy", std::span<const float>{ patch.VolcKm } },
            std::pair{ "volc_growth_km_my.npy", std::span<const float>{ patch.VolcGrowthKmMy } },
            std::pair{ "lip_km.npy", std::span<const float>{ patch.LipKm } },
            std::pair{ "terrane_id.npy", std::span<const float>{ patch.TerraneId } },
        };

        for (const auto& [name, data] : fields)
        {
            const PatchError err = writeIfPresent(name, data);

            if (err != PatchError::Success)
            {
                return err;
            }
        }

        const PatchError metaErr = WritePatchMetaJson(out_dir / "patch_meta.json", patch, source_run);

        if (metaErr != PatchError::Success)
        {
            return metaErr;
        }

        if (write_strata && patch.Strata.Valid)
        {
            const PatchError strataErr = WriteStrataModelJson(out_dir / "strata_model.json", patch.Strata);

            if (strataErr != PatchError::Success)
            {
                return strataErr;
            }
        }

        return PatchError::Success;
    }
}

namespace
{
    std::string_view RockFamilyToJsonName(geo::RockFamily family) noexcept
    {
        switch (family)
        {
        case geo::RockFamily::MaficVolcanic:
            return "mafic_volcanic";
        case geo::RockFamily::FelsicVolcanic:
            return "felsic_volcanic";
        case geo::RockFamily::Granitic:
            return "granitic";
        case geo::RockFamily::Sandstone:
            return "sandstone";
        case geo::RockFamily::ShaleSlate:
            return "shale_slate";
        case geo::RockFamily::Limestone:
            return "carbonate";
        case geo::RockFamily::Metamorphic:
            return "metamorphic";
        case geo::RockFamily::ImpactBreccia:
            return "impact_breccia";
        case geo::RockFamily::Regolith:
            return "regolith";
        case geo::RockFamily::IceRich:
            return "ice_rich";
        }

        return "sandstone";
    }
}
