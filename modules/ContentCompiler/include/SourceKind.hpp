#pragma once
#ifndef DIAMOND_DOGS_CC_SOURCE_KIND_HPP
#define DIAMOND_DOGS_CC_SOURCE_KIND_HPP
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "async/Task.hpp"
#include "content/Key.hpp"
#include "reflect/Describe.hpp"
#include <array>
#include <cstdint>
#include <string_view>
#include <tuple>

namespace cc
{
    struct AuthoredNode;

    // Keyed by content hash rather than path so moving a file preserves recipes.
    struct SourceParams
    {
        uint64_t ContentsHigh{ 0 };
        uint64_t ContentsLow{ 0 };
    };

    // Exposes a SourceTable entry as a zero-copy CpuBytes artifact; requires Executor::UseSources().
    struct SourceKind
    {
        static constexpr std::string_view Name{ "cc.Source" };
        static constexpr uint32_t Version{ 1 };
        static constexpr QualityUse QualityUsage{ QualityUse::Ignored };
        using Params = SourceParams;
        static constexpr std::array<Slot, 0> Slots{};
        static constexpr std::array Outputs
        {
            Output{ "Contents", ArtifactKind::CpuBytes },
        };

        static foundation::Task<KindResult> Run(const Params& params, Inputs inputs, Context& context);
    };

    [[nodiscard]] AuthoredNode MakeSourceNode(const foundation::content::BlobKey& contents);
}

namespace foundation::reflect
{
    template<>
    struct Describe<cc::SourceParams>
    {
        using T = cc::SourceParams;

        static constexpr std::string_view Name = "cc.SourceParams";
        static constexpr std::tuple Fields
        {
            Field<T, uint64_t>{ "ContentsHigh", &T::ContentsHigh },
            Field<T, uint64_t>{ "ContentsLow", &T::ContentsLow },
        };
    };
}

#endif // !DIAMOND_DOGS_CC_SOURCE_KIND_HPP
