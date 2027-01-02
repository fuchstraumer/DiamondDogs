#pragma once
#ifndef DIAMOND_DOGS_LOOM_HANDLE_TEST_TILE_SCENARIO_HPP
#define DIAMOND_DOGS_LOOM_HANDLE_TEST_TILE_SCENARIO_HPP
#include <cstdint>

struct HeadlessBoot;

namespace handle_test
{

    // Textures that the shader finds through handles in a buffer, in the way that terrain streaming uses them. One tile is
    // an image that a pass of the graph paints each frame (ReadsByHandle). The others are uploads that the test evicts and
    // loads again while frames run, and that no import names (WaitForUpload). Returns the count of failures.
    [[nodiscard]] int32_t RunTiles(HeadlessBoot& boot);

}

#endif // !DIAMOND_DOGS_LOOM_HANDLE_TEST_TILE_SCENARIO_HPP
