#pragma once
#ifndef DIAMOND_DOGS_PLANET_VIEW_CAPTURE_IMPORT_HPP
#define DIAMOND_DOGS_PLANET_VIEW_CAPTURE_IMPORT_HPP
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

// Reads PlanetGen continuum captures: raw_frames.json and the raw frame binaries (README.md, "Capture import").
namespace planet_view
{
    // Elevation from crustal thickness T: land (T > LandEpsKm) stands at (T - T0Km) * ElevPerT, the rest at
    // OceanFloorKm; then the frame's sea level is subtracted
    struct ElevationLaw
    {
        double T0Km;
        double ElevPerT;
        double OceanFloorKm;
        double LandEpsKm;
    };

    // The law of PlanetContinuumSphere before it wrote the law into raw_frames.json (captures up to 2026-12-10)
    inline constexpr ElevationLaw k_ContinuumV1ElevationLaw{
        .T0Km = 36.0,
        .ElevPerT = 1.0 - (2800.0 / 3300.0),
        .OceanFloorKm = -4.0,
        .LandEpsKm = 0.5,
    };

    // Ocean bathymetry from raw_frames.json "ocean_elev_file" (PlanetContinuumSphere, 2026-12-12 and later): one
    // absolute elevation per cell and frame (km, age subsidence and trenches), defined where T <= BlendKm
    struct OceanBathymetry
    {
        std::filesystem::path File;
        double BlendKm;
    };

    // Elastic flexure from raw_frames.json "flexure_offset_file" (PlanetContinuumSphere --flexure-te, 2026-12-12 and
    // later): one elevation offset per cell and frame (km, gain already applied), added to the elevation. TeKm and
    // Gain are the run's settings, for display only.
    struct FlexureOffset
    {
        std::filesystem::path File;
        double TeKm;
        double Gain;
    };

    // Flood basalt from raw_frames.json "lip_file" (PlanetContinuumSphere --lip-scale, 2026-12-13 and later): the km of
    // layered flood-basalt cover per cell and frame (0 <= cover <= T). Scale is the run's setting, for display only.
    struct FloodBasalt
    {
        std::filesystem::path File;
        double Scale;
    };

    // Absolute elevation (km, before the sea level) of one cell: the law alone, or with bathymetry the smooth blend
    // from the ocean floor (T = 0) to Airy isostasy (T >= BlendKm) (README.md, "Capture import")
    [[nodiscard]] double ElevationKm(const ElevationLaw& law, double thickness_km) noexcept;
    [[nodiscard]] double BlendedElevationKm(const ElevationLaw& law, double thickness_km, double ocean_elevation_km,
                                            double blend_km) noexcept;

    struct RawFrameInfo
    {
        double TimeMy;
        double SeaLevelKm;
    };

    struct CaptureIndex
    {
        std::filesystem::path Dir;
        uint32_t Order;
        uint64_t CellCount;
        ElevationLaw Law;
        // false when raw_frames.json has no "elevation" block and Law is k_ContinuumV1ElevationLaw
        bool LawFromCapture;
        // absent in captures without "elevation_file" (falls back to blended law + flexure + dynamic topo)
        std::optional<std::filesystem::path> ElevationFile;
        // absent in captures without "ocean_elev_file"; the ocean is then flat at Law.OceanFloorKm
        std::optional<OceanBathymetry> Ocean;
        // absent in captures without "flexure_offset_file" (local Airy isostasy only)
        std::optional<FlexureOffset> Flexure;
        // absent in captures without "dynamic_topo_file"
        std::optional<std::filesystem::path> DynamicTopoFile;
        // absent in captures without "lip_file"
        std::optional<FloodBasalt> Basalt;
        std::vector<RawFrameInfo> Frames;
    };

    [[nodiscard]] std::expected<CaptureIndex, std::string> ReadCaptureIndex(const std::filesystem::path& captureDir);

    // The frame nearest to timeMy (the earlier one on a tie). A time outside [first, last] fails, and the message
    // lists the frame times.
    [[nodiscard]] std::expected<uint32_t, std::string> PickFrame(const CaptureIndex& index, double timeMy);

    // One elevation per nested HEALPix cell at index.Order, in metres above the frame's sea level
    struct HeightField
    {
        uint32_t Order;
        std::vector<float> Elevation_m;
        // flood-basalt cover per cell (km); empty when the capture has none
        std::vector<float> FloodBasalt_km;
    };

    [[nodiscard]] std::expected<HeightField, std::string> ImportHeightField(const CaptureIndex& index, uint32_t frame);

    // A per-cell field as a terrain texture: one layer per face, (2^order + 2) texels square, texel (x + 1, y + 1) =
    // face pixel (x, y), and a one-texel apron copied from the neighbouring faces (README.md, "Face-edge apron")
    [[nodiscard]] std::vector<float> FaceLayersWithApron(uint32_t order, std::span<const float> values);
}

#endif // !DIAMOND_DOGS_PLANET_VIEW_CAPTURE_IMPORT_HPP
