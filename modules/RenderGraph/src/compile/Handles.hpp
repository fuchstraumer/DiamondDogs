#pragma once
#ifndef DIAMOND_DOGS_LOOM_COMPILE_HANDLES_HPP
#define DIAMOND_DOGS_LOOM_COMPILE_HANDLES_HPP

#include <span>

// Handles.cpp: the descriptor table states one layout for each descriptor, so an image behind a handle cannot take
// another one (LM605). The images of ReadsByHandle have the same rule.
namespace loom
{
    class DiagnosticSink;
    struct CompiledData;
    struct SlotSource;

    namespace compile
    {
        // Runs after GatherUses. Reports LM605 for each image that a pass reads through a handle, when the table has no
        // descriptor for that use. `sources` is Bind's table, at the same index as CompiledData::Slots.
        void CheckHandles(const CompiledData& data, std::span<const SlotSource> sources, DiagnosticSink& sink);
    }
}

#endif // !DIAMOND_DOGS_LOOM_COMPILE_HANDLES_HPP
