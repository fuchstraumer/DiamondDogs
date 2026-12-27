#pragma once
#ifndef DIAMOND_DOGS_CC_CONTENT_TYPES_HPP
#define DIAMOND_DOGS_CC_CONTENT_TYPES_HPP

#include "reflect/Describe.hpp"

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace cc
{
    enum class Quality : uint8_t
    {
        Invalid = 0,
        Preview,
        Final,
        // the level of a recipe whose kind ignores quality; never a level that a caller asks for
        Any,
    };

    // Whether the quality of a request changes what a kind makes. A kind states it as QualityUsage. A kind that
    // states nothing is InKey: a needless second run costs time, and a wrongly shared result is wrong content.
    enum class QualityUse : uint8_t
    {
        Invalid = 0,
        // Preview and Final are two recipes
        InKey,
        // one recipe serves both, and Run must not read Context::Level
        Ignored,
    };

    // What a run does when nobody wants its result any more. A kind states it as StopUsage. A kind that states nothing
    // is RunsToEnd.
    enum class StopUse : uint8_t
    {
        Invalid = 0,
        // the run is never asked to stop, and its result is cached
        RunsToEnd,
        // Run looks at Context::StopRequested, and returns KindStatus::Stopped when it is true
        StopsEarly,
    };

    // Whether the results of a kind go to the store on disk. A kind states it as StoreUsage. A kind that states nothing
    // is MemoryOnly: a result on disk outlives the program, so a forgotten Version gives wrong content for months.
    enum class StoreUse : uint8_t
    {
        Invalid = 0,
        MemoryOnly,
        // Every output must be CpuBytes. Everything that changes the result must be in the key.
        Disk,
    };

    enum class ArtifactKind : uint8_t
    {
        Invalid = 0,
        CpuBytes,
        GpuImage,
        GpuBuffer,
    };

    enum class SlotUse : uint8_t
    {
        Invalid = 0,
        Required,
        Optional,
    };

    struct KindId
    {
        uint32_t Value{ 0 };

        friend constexpr bool operator==(const KindId&, const KindId&) noexcept = default;
        friend constexpr auto operator<=>(const KindId&, const KindId&) noexcept = default;
    };

    struct RecipeId
    {
        uint32_t Value{ 0 };

        friend constexpr bool operator==(const RecipeId&, const RecipeId&) noexcept = default;
        friend constexpr auto operator<=>(const RecipeId&, const RecipeId&) noexcept = default;
    };

    struct RecipeIdHasher
    {
        size_t operator()(const RecipeId& id) const noexcept;
    };

    struct Slot
    {
        std::string_view Name;
        SlotUse Use{ SlotUse::Invalid };
        ArtifactKind Accepts{ ArtifactKind::Invalid };
    };

    struct Output
    {
        std::string_view Name;
        ArtifactKind Produces{ ArtifactKind::Invalid };
    };
}

namespace foundation::reflect
{
    template<>
    struct Describe<cc::Quality>
    {
        static constexpr std::string_view Name = "cc.Quality";
        static constexpr std::array<EnumCase<cc::Quality>, 4> Cases
        {
            EnumCase<cc::Quality>{ "Invalid", cc::Quality::Invalid },
            EnumCase<cc::Quality>{ "Preview", cc::Quality::Preview },
            EnumCase<cc::Quality>{ "Final", cc::Quality::Final },
            EnumCase<cc::Quality>{ "Any", cc::Quality::Any },
        };
    };
}

#endif // !DIAMOND_DOGS_CC_CONTENT_TYPES_HPP
