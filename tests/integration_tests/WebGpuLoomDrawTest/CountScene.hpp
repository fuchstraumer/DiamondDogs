#pragma once
#ifndef DIAMOND_DOGS_WEBGPU_LOOM_COUNT_SCENE_HPP
#define DIAMOND_DOGS_WEBGPU_LOOM_COUNT_SCENE_HPP
#include "LoomKeys.hpp"
#include <array>
#include <cstdint>
#include <optional>

namespace loom
{
    class Graph;
    class GraphBuilder;
}

// Two DrawIndirectCount passes over four columns. Each draw fills one column, so the frame shows which draws ran. Both
// passes start past the first arguments and past the first count:
//  - Red, not indexed: columns 1, 2 and 3 with a count of 2, under a max of 3. Column 3 stays empty.
//  - Green, indexed and added: columns 0, 2 and 1 with a max of 2, under a count of 5. Column 1 gets no green.
namespace loom_count
{
    inline constexpr loom::FrameTargetKey k_CountScreen{ "LoomCount.Screen" };

    void BuildCountGraph(loom::GraphBuilder& graph);
    // The arguments, the counts and the indices, from the CPU
    void WriteCountInputs(loom::Graph& graph);

    [[nodiscard]] std::optional<std::array<int32_t, 4u>> ExpectedCount(int32_t x, int32_t y, int32_t size) noexcept;
}

#endif // !DIAMOND_DOGS_WEBGPU_LOOM_COUNT_SCENE_HPP
