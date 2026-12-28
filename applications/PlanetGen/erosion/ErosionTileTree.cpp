#include "ErosionTileTree.hpp"
#include <algorithm>
#include <cstddef>
#include <format>
#include <fstream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <utility>

namespace
{
    constexpr int32_t k_TileCells = 512;
    constexpr int32_t k_MostTileCells = 2048;
    // the passes work in groups of 16 x 16 cells
    constexpr int32_t k_GroupCells = 16;

    // the id becomes a folder name
    [[nodiscard]] bool IsFolderName(std::string_view id) noexcept;
}

namespace planet::erosion
{
    std::expected<TileTree, std::string> ParseTileTree(std::string_view json)
    {
        const nlohmann::json root = nlohmann::json::parse(json, nullptr, false);

        if (root.is_discarded() || !root.contains("tiles") || !root["tiles"].is_array() || root["tiles"].empty())
        {
            return std::unexpected(std::string{ "a tile tree needs a list \"tiles\" with at least one tile" });
        }

        TileTree tree{ .Tiles = {}, .Roots = {}, .Depth = 0 };

        for (const nlohmann::json& entry : root["tiles"])
        {
            ErosionTile tile
            {
                .Id = entry.value("id", std::string{}),
                .Parent = -1,
                .Depth = 1,
                .CenterX = entry.value("x", 0.5),
                .CenterY = entry.value("y", 0.5),
                .Cells = entry.value("cells", k_TileCells),
                .Children = {},
            };
            const std::string parentId = entry.value("parent", std::string{});
            const int32_t index = static_cast<int32_t>(tree.Tiles.size());

            if (!IsFolderName(tile.Id) || std::ranges::contains(tree.Tiles, tile.Id, &ErosionTile::Id))
            {
                return std::unexpected(std::format("tile {}: the id \"{}\" is empty, used twice, or not a plain name", index, tile.Id));
            }

            if (tile.Cells < 4 * k_GroupCells || tile.Cells > k_MostTileCells || (tile.Cells % k_GroupCells) != 0)
            {
                return std::unexpected(std::format("tile \"{}\": {} cells; use a multiple of {} from {} to {}", tile.Id, tile.Cells, k_GroupCells, 4 * k_GroupCells, k_MostTileCells));
            }

            if (parentId.empty())
            {
                tree.Roots.push_back(index);
            }
            else
            {
                const auto parent = std::ranges::find(tree.Tiles, parentId, &ErosionTile::Id);

                if (parent == tree.Tiles.end())
                {
                    return std::unexpected(std::format("tile \"{}\": its parent \"{}\" does not come before it", tile.Id, parentId));
                }

                tile.Parent = static_cast<int32_t>(parent - tree.Tiles.begin());
                tile.Depth = parent->Depth + 1;
                parent->Children.push_back(index);
            }

            tree.Depth = std::max(tree.Depth, tile.Depth);
            tree.Tiles.push_back(std::move(tile));
        }

        return tree;
    }

    std::expected<TileTree, std::string> LoadTileTree(const std::filesystem::path& path)
    {
        std::ifstream file{ path };

        if (!file.is_open())
        {
            return std::unexpected(std::format("cannot open {}", path.string()));
        }

        const std::string text{ std::istreambuf_iterator<char>{ file }, std::istreambuf_iterator<char>{} };
        return ParseTileTree(text);
    }
}

namespace
{
    bool IsFolderName(std::string_view id) noexcept
    {
        const auto isPlain = [](char c) noexcept
        {
            return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
        };
        return !id.empty() && std::ranges::all_of(id, isPlain);
    }
}
