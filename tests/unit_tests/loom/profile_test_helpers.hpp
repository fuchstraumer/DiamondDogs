#pragma once
#ifndef DIAMOND_DOGS_LOOM_PROFILE_TEST_HELPERS_HPP
#define DIAMOND_DOGS_LOOM_PROFILE_TEST_HELPERS_HPP
#include "AliasLayout.hpp"
#include "CompiledGraph.hpp"
#include "GraphBuilder.hpp"
#include "LoomError.hpp"
#include "compile/CompiledData.hpp"
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// One graph on two profiles: spirv binds every resource, and spirv-modern-mutable reads buffers through addresses and
// textures through handles. The form of a slot must change nothing that Order, the barriers or the queues see.
namespace profile_tests
{

    inline constexpr std::string_view k_BoundProfile = "spirv";
    inline constexpr std::string_view k_ModernProfile = "spirv-modern-mutable";

    // Compiles, and fails the test on any diagnostic but the warnings that a result with no reader gives
    std::optional<loom::CompiledGraph> CompileClean(const loom::GraphBuilder& graph, std::string_view profile);

    // The same levels, edges and uses
    void ExpectSameCompile(const loom::CompiledData& bound, const loom::CompiledData& addresses);

    // The whole plan of each frame as text, so that a difference prints itself. With segments when a pass is on the
    // compute lane.
    std::vector<std::string> PlansOf(const loom::CompiledGraph& compiled, const loom::AliasLayout& aliases, int32_t frames);

    // [pass] the least common multiple of the copy counts that the pass binds, as Realize computes it
    std::vector<int32_t> PhasesOf(const loom::CompiledData& data);

    // The code of the one diagnostic of a graph that must not compile. It must name `binding` and a pass.
    loom::DiagnosticCode OnlyErrorOf(const loom::GraphBuilder& graph, std::string_view profile, std::string_view binding);

}

#endif // !DIAMOND_DOGS_LOOM_PROFILE_TEST_HELPERS_HPP
