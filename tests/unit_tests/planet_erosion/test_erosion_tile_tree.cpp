#include "ErosionTileTree.hpp"
#include <expected>
#include <gtest/gtest.h>
#include <string>

namespace
{
    using planet::erosion::ParseTileTree;
    using planet::erosion::TileTree;

    TEST(ErosionTileTree, ChildrenHangUnderTheirParent)
    {
        const std::expected<TileTree, std::string> tree = ParseTileTree(
            R"({"tiles": [{"id": "a", "x": 0.3125, "y": 0.6875}, {"id": "b", "cells": 1280}, {"id": "a0", "parent": "a"}, {"id": "a01", "parent": "a0"}, {"id": "a1", "parent": "a"}]})");
        ASSERT_TRUE(tree.has_value()) << tree.error();
        EXPECT_EQ(tree->Depth, 3);
        ASSERT_EQ(tree->Roots.size(), 2u);
        EXPECT_DOUBLE_EQ(tree->Tiles[0].CenterX, 0.3125);
        EXPECT_DOUBLE_EQ(tree->Tiles[0].CenterY, 0.6875);
        ASSERT_EQ(tree->Tiles[0].Children.size(), 2u);
        EXPECT_EQ(tree->Tiles[static_cast<size_t>(tree->Tiles[0].Children[1])].Id, "a1");
        EXPECT_EQ(tree->Tiles[3].Depth, 3);
        EXPECT_EQ(tree->Tiles[1].Parent, -1);
        EXPECT_EQ(tree->Tiles[1].Cells, 1280);
        EXPECT_EQ(tree->Tiles[0].Cells, 512);
    }

    TEST(ErosionTileTree, RefusesWhatItCannotRun)
    {
        EXPECT_FALSE(ParseTileTree("not json").has_value());
        EXPECT_FALSE(ParseTileTree(R"({"tiles": []})").has_value());
        // the child stands before its parent
        EXPECT_FALSE(ParseTileTree(R"({"tiles": [{"id": "a0", "parent": "a"}, {"id": "a"}]})").has_value());
        EXPECT_FALSE(ParseTileTree(R"({"tiles": [{"id": "a"}, {"id": "a"}]})").has_value());
        EXPECT_FALSE(ParseTileTree(R"({"tiles": [{"id": "a", "cells": 500}]})").has_value());
        // the id becomes a folder
        EXPECT_FALSE(ParseTileTree(R"({"tiles": [{"id": "../a"}]})").has_value());
    }
}
