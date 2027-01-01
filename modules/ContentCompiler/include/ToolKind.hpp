#pragma once
#ifndef DIAMOND_DOGS_CC_TOOL_KIND_HPP
#define DIAMOND_DOGS_CC_TOOL_KIND_HPP
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "async/Task.hpp"
#include "content/Key.hpp"
#include "reflect/Describe.hpp"
#include <array>
#include <cstdint>
#include <optional>
#include <string_view>
#include <tuple>

namespace cc
{
    struct AuthoredNode;

    // The key that ToolTable::Add() returned.
    struct ToolParams
    {
        uint64_t FilesHigh{ 0 };
        uint64_t FilesLow{ 0 };
    };

    // An outside program as an input of a graph. The output identifies the tool and contains no path; RunTool() finds the
    // program. Requires Executor::UseTools().
    struct ToolKind
    {
        static constexpr std::string_view Name{ "cc.Tool" };
        static constexpr uint32_t Version{ 1 };
        using Params = ToolParams;
        static constexpr std::array<Slot, 0> Slots{};
        static constexpr std::array Outputs
        {
            Output{ "Tool", ArtifactKind::CpuBytes, k_ToolPayload },
        };

        static foundation::Task<KindResult> Run(const Params& params, Inputs inputs, Context& context);
    };

    [[nodiscard]] AuthoredNode MakeToolNode(const foundation::content::BlobKey& tool);

    // Returns nothing if the artifact is not the output of a cc.Tool node.
    [[nodiscard]] std::optional<foundation::content::BlobKey> ReadToolArtifact(const Artifact& artifact);
}

namespace foundation::reflect
{
    template<>
    struct Describe<cc::ToolParams>
    {
        using T = cc::ToolParams;

        static constexpr std::string_view Name = "cc.ToolParams";
        static constexpr std::tuple Fields
        {
            Field<T, uint64_t>{ "FilesHigh", &T::FilesHigh },
            Field<T, uint64_t>{ "FilesLow", &T::FilesLow },
        };
    };
}

#endif // !DIAMOND_DOGS_CC_TOOL_KIND_HPP
