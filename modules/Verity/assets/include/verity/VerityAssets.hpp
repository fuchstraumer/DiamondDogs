#pragma once
#ifndef DIAMOND_DOGS_VERITY_ASSETS_VERITY_ASSETS_HPP
#define DIAMOND_DOGS_VERITY_ASSETS_VERITY_ASSETS_HPP
#include "DocumentJson.hpp"
#include "GraphDocument.hpp"
#include "verity/AssetFile.hpp"
#include "verity/AssetHeader.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityResult.hpp"
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace cc
{
    class KindRegistry;
}

namespace vy
{
inline constexpr std::string_view k_NoiseGraphTypeName{ "noise.Graph" };
inline constexpr std::string_view k_SeaStateTypeName{ "ocean.SeaState" };
inline constexpr std::string_view k_PlanetDescriptorTypeName{ "planet.PlanetDescriptor" };
inline constexpr std::string_view k_AssetTexture2DTypeName{ "asset.Texture2D" };
inline constexpr std::string_view k_AssetMaterialTypeName{ "asset.Material" };
inline constexpr std::string_view k_AssetStaticMeshTypeName{ "asset.StaticMesh" };
inline constexpr std::string_view k_WorldFrameTypeName{ "world.Frame" };
inline constexpr std::string_view k_WorldLevelTypeName{ "world.Level" };
inline constexpr std::string_view k_WorldPlacedItemTypeName{ "world.PlacedItem" };

inline constexpr std::string_view k_NoiseGraphShortType{ "noise" };
inline constexpr std::string_view k_SeaStateShortType{ "seastate" };
inline constexpr std::string_view k_PlanetDescriptorShortType{ "planetstart" };
inline constexpr std::string_view k_AssetTexture2DShortType{ "tex" };
inline constexpr std::string_view k_AssetMaterialShortType{ "mat" };
inline constexpr std::string_view k_AssetStaticMeshShortType{ "mesh" };
inline constexpr std::string_view k_WorldFrameShortType{ "frame" };
inline constexpr std::string_view k_WorldLevelShortType{ "level" };
inline constexpr std::string_view k_WorldPlacedItemShortType{ "item" };

/** @brief Registers the built-in asset types: noise.Graph, ocean.SeaState, planet.PlanetDescriptor,
 *  asset.Texture2D, asset.Material, asset.StaticMesh, world.Frame, world.Level, and world.PlacedItem. */
[[nodiscard]] RegisterResult RegisterBuiltinAssetTypes(TypeRegistry& registry);

/** @brief Converts a legacy graphdoc.GraphDocument JSON file into a Verity noise.Graph "data" object JSON string.
 *  Moves data.nodes[] into data.objects keyed by stringified NodeId. Returns empty string and sets error on failure. */
[[nodiscard]] std::string ConvertLegacyGraphDocumentJsonToNoiseGraphData(std::string_view legacy_json,
                                                                          std::string& error_message);

/** @brief Converts a Verity noise.Graph "data" object JSON string into a legacy graphdoc.GraphDocument JSON string.
 *  Moves data.objects into data.nodes[] ordered numerically by NodeId. Returns empty string and sets error on failure. */
[[nodiscard]] std::string ConvertNoiseGraphDataToLegacyGraphDocumentJson(std::string_view data_json,
                                                                          std::string& error_message);

/** @brief Encodes a graphdoc::GraphDocument as a canonical Verity noise.Graph .vy.json document. */
[[nodiscard]] AssetWriteResult WriteNoiseGraphAsset(const AssetHeader& header,
                                                    const graphdoc::GraphDocument& document);

/** @brief Reads a Verity noise.Graph AssetDocument back into a graphdoc::GraphDocument. */
[[nodiscard]] graphdoc::DocumentRead ReadNoiseGraphAsset(const AssetDocument& document,
                                                         const cc::KindRegistry& registry,
                                                         const graphdoc::GraphSettings& defaults);

struct AdoptResult
{
    VerityCode Code{ VerityCode::Invalid };
    AssetId Id{};
    std::string AssetType;
    std::string LogicalPath;
    std::filesystem::path OutputPath;
    std::vector<VerityDiagnostic> Diagnostics;

    [[nodiscard]] constexpr bool Succeeded() const noexcept
    {
        return Code == VerityCode::Success;
    }
};

/** @brief Adopts a legacy JSON file (graphdoc.GraphDocument, planet.PlanetDescriptor, or ocean.SeaState) into
 *  <project_root>/assets/<dir>/<slug>.<short6>.<short_type>.vy.json with a fresh AssetId. */
[[nodiscard]] AdoptResult AdoptLegacyFile(const std::filesystem::path& source_path,
                                          const std::filesystem::path& project_root,
                                          std::string_view logical_path,
                                          const TypeRegistry& registry);
} // namespace vy

#endif // !DIAMOND_DOGS_VERITY_ASSETS_VERITY_ASSETS_HPP
