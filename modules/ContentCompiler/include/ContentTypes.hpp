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
        // Assigned to recipes whose kind declares QualityUse::Ignored; never requested by callers.
        Any,
    };

    // Defaults to InKey so kinds never accidentally share quality-dependent results across Preview and Final.
    enum class QualityUse : uint8_t
    {
        Invalid = 0,
        InKey,
        // Shares one recipe across qualities; calling Context::Level() asserts.
        Ignored,
    };

    // Defaults to RunsToEnd; opt in to StopsEarly to poll Context::StopRequested() and return KindStatus::Stopped.
    enum class StopUse : uint8_t
    {
        Invalid = 0,
        RunsToEnd,
        StopsEarly,
    };

    // Defaults to MemoryOnly; Disk requires all outputs to be CpuBytes and demands bumping Kind::Version on changes.
    enum class StoreUse : uint8_t
    {
        Invalid = 0,
        MemoryOnly,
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
