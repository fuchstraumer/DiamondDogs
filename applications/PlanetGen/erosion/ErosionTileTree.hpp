#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_EROSION_TILE_TREE_HPP
#define DIAMOND_DOGS_PLANET_GEN_EROSION_TILE_TREE_HPP
#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

// Tiles under one patch, each with a parent. README, "Cascade Levels, Borders, Anchoring, and Tile Trees".
namespace planet::erosion
{
    struct ErosionTile
    {
        // also the name of its output folder
        std::string Id;
        // index of the parent in TileTree::Tiles, or -1 under the patch itself
        int32_t Parent;
        // 1 = under the patch
        int32_t Depth;
        // the centre of the tile in its parent, 0 to 1
        double CenterX;
        double CenterY;
        // cells per side
        int32_t Cells;
        std::vector<int32_t> Children;
    };

    struct TileTree
    {
        std::vector<ErosionTile> Tiles;
        std::vector<int32_t> Roots;
        int32_t Depth;
    };

    // {"tiles": [{"id": "0", "parent": "", "x": 0.5, "y": 0.5, "cells": 512}, ...]}. A parent comes before its children. The error is a sentence for the user.
    [[nodiscard]] std::expected<TileTree, std::string> ParseTileTree(std::string_view json);
    [[nodiscard]] std::expected<TileTree, std::string> LoadTileTree(const std::filesystem::path& path);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_TILE_TREE_HPP
