#pragma once
#ifndef DIAMOND_DOGS_CC_CONTENT_TYPES_HPP
#define DIAMOND_DOGS_CC_CONTENT_TYPES_HPP

#include <compare>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace cc
{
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

#endif // !DIAMOND_DOGS_CC_CONTENT_TYPES_HPP
