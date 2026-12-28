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

    // When a run may start whose input is still being made on the GPU. Submitted is the default: the GPU has the work,
    // and a reader waits for it on the GPU. Recorded is for kinds that record into the GpuBatch of their inputs.
    enum class GpuInputUse : uint8_t
    {
        Invalid = 0,
        Submitted,
        Recorded,
    };

    // What a result owes to the GPU, and so which part of the GpuIdentity is in its recipe key. Another card never shares
    // a result. The default for a kind that touches the GPU is CardAndDriver: a new driver makes the result again.
    enum class GpuUse : uint8_t
    {
        Invalid = 0,
        NoGpu,
        CardAndDriver,
        // For a result that a new driver would make different, but not more correct: a long simulation, for example.
        CardOnly,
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

    // Generational handle into RecipeTable. Value 0 is invalid. A slot is used again after its recipe was freed, and then
    // has another generation, so an old id never finds the new recipe.
    struct RecipeId
    {
        uint32_t Value{ 0 };
        uint32_t Generation{ 0 };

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
        // What the bytes are, from general to exact: "Field2D/HeightM". Empty means unchecked. See PayloadsFit().
        std::string_view Payload{};
    };

    struct Output
    {
        std::string_view Name;
        ArtifactKind Produces{ ArtifactKind::Invalid };
        std::string_view Payload{};
    };

    // Returns true if the tags are equal, or if one is the start of the other in whole parts. So a tag that says less
    // fits, in both directions: "Field2D" fits "Field2D/HeightM", and "Field2D/TempC" does not.
    [[nodiscard]] constexpr bool PayloadsFit(std::string_view produced, std::string_view accepted) noexcept
    {
        const std::string_view shorter = produced.size() < accepted.size() ? produced : accepted;
        const std::string_view longer = produced.size() < accepted.size() ? accepted : produced;

        if (shorter.empty())
        {
            return true;
        }

        return longer.starts_with(shorter) && (longer.size() == shorter.size() || longer[shorter.size()] == '/');
    }
}

#endif // !DIAMOND_DOGS_CC_CONTENT_TYPES_HPP
