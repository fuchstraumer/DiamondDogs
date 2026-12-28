#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_START_PREVIEW_MAP_HPP
#define DIAMOND_DOGS_PLANETGEN_START_PREVIEW_MAP_HPP

#include "SphereContinents.hpp"
#include "SphereTypes.hpp"
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace planet::start_editor
{

inline constexpr int32_t k_PreviewWidth = 1024;
inline constexpr int32_t k_PreviewHeight = 512;

enum class PreviewLayer : uint8_t
{
    Invalid = 0,
    Combined = 1,
    CrustThickness = 2,
    Stiffness = 3,
    CratonBlocks = 4,
    MantleDrive = 5,
};

// Holds a cached HEALPix mesh and equirectangular pixel->cell lookup table for instant start-state preview.
class StartPreviewMap
{
public:
    void EnsureOrder(uint32_t order, double radius_km);
    void RebuildStart(const continuum::sphere::RunOptions& options);
    void RebuildMantle(const continuum::sphere::RunOptions& options);
    void UpdateSeaLevel(double target_water_vol_km3) noexcept;
    void RenderToRgba(PreviewLayer layer, bool overlay_mantle, std::span<uint8_t> out_rgba);

    [[nodiscard]] const continuum::sphere::StartPreviewMetrics& Metrics() const noexcept;
    [[nodiscard]] double DryLandFraction() const noexcept;
    [[nodiscard]] double FloodedShelfFraction() const noexcept;
    [[nodiscard]] double DryCoastRoughness() const noexcept;
    [[nodiscard]] double SeaLevelKm() const noexcept;
    [[nodiscard]] double LastBuildMs() const noexcept;
    [[nodiscard]] uint32_t CurrentOrder() const noexcept;

private:
    uint32_t order{ 0u };
    double radiusKm{ 0.0 };
    continuum::sphere::SphereMeshData mesh{};
    continuum::sphere::SphereSceneData scene{};
    std::vector<int32_t> cratonIds;
    std::vector<float> initOceanElevKm;
    std::vector<float> elevKm;
    std::vector<int32_t> edgeCellA;
    std::vector<int32_t> edgeCellB;
    std::vector<float> edgeLenKm;
    std::vector<float> cellDirX;
    std::vector<float> cellDirY;
    std::vector<float> cellDirZ;
    std::vector<float> mantleDrive;
    std::vector<float> mantleHotspot;
    std::vector<uint8_t> isCoast;
    std::vector<int32_t> cellRgba;
    std::vector<int32_t> pixelToCell;
    continuum::sphere::StartPreviewMetrics metrics{};
    double seaLevelKm{ 0.0 };
    double dryLandFraction{ 0.0 };
    double floodedShelfFraction{ 0.0 };
    double dryCoastRoughness{ 0.0 };
    double lastBuildMs{ 0.0 };
};

[[nodiscard]] std::string BuildCliFlags(const continuum::sphere::RunOptions& options);

}

#endif // !DIAMOND_DOGS_PLANETGEN_START_PREVIEW_MAP_HPP
