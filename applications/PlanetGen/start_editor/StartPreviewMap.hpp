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
};

// Holds a cached HEALPix mesh and equirectangular pixel->cell lookup table for instant start-state preview.
class StartPreviewMap
{
public:
    void EnsureOrder(uint32_t order, double radius_km);
    void RebuildStart(const continuum::sphere::RunOptions& options);
    void RenderToRgba(PreviewLayer layer, std::span<uint8_t> out_rgba) const;

    [[nodiscard]] const continuum::sphere::StartPreviewMetrics& Metrics() const noexcept;
    [[nodiscard]] double LastBuildMs() const noexcept;
    [[nodiscard]] uint32_t CurrentOrder() const noexcept;

private:
    uint32_t order{ 0u };
    double radiusKm{ 0.0 };
    continuum::sphere::SphereMeshData mesh{};
    continuum::sphere::SphereSceneData scene{};
    std::vector<int32_t> cratonIds;
    std::vector<uint32_t> pixelToCell;
    continuum::sphere::StartPreviewMetrics metrics{};
    double lastBuildMs{ 0.0 };
};

[[nodiscard]] std::string BuildCliFlags(const continuum::sphere::RunOptions& options);

}

#endif // !DIAMOND_DOGS_PLANETGEN_START_PREVIEW_MAP_HPP
