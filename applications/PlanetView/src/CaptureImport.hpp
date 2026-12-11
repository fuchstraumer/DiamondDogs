#pragma once
#ifndef DIAMOND_DOGS_PLANET_VIEW_CAPTURE_IMPORT_HPP
#define DIAMOND_DOGS_PLANET_VIEW_CAPTURE_IMPORT_HPP
#include <cstdint>
#include <expected>
#include <filesystem>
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
    };

    [[nodiscard]] std::expected<HeightField, std::string> ImportHeightField(const CaptureIndex& index, uint32_t frame);
}

#endif // !DIAMOND_DOGS_PLANET_VIEW_CAPTURE_IMPORT_HPP
