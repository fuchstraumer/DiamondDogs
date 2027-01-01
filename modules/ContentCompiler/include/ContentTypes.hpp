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

    // Controls when a consumer with a GPU input starts. Submitted (default) starts once the GPU has the work
    // (readers synchronize on the GPU); Recorded starts in the same Tick for kinds sharing a GpuBatch.
    enum class GpuInputUse : uint8_t
    {
        Invalid = 0,
        Submitted,
        Recorded,
    };

    // Controls which parts of GpuIdentity are hashed into the recipe key. Different GPU models never share keys;
    // CardAndDriver (default for GPU kinds) also invalidates keys across driver updates.
    enum class GpuUse : uint8_t
    {
        Invalid = 0,
        NoGpu,
        CardAndDriver,
        // For long simulations where a driver change yields a different valid result rather than a more correct one.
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

    // Generational handle into RecipeTable (Value 0 is invalid). Reused slots increment Generation so stale IDs fail.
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

    // The tag of a cc.Tool output, and of the slot that takes it.
    inline constexpr std::string_view k_ToolPayload{ "Tool" };

    // For a kind that starts an outside program. A crash and a timeout both count as a crash. MaxCrashes of them within
    // CrashWindowSeconds break the kind: its rows fail without a start until Executor::ResetBrokenKind().
    struct ChildProcessRules
    {
        // For one child. Each kind must state it: only the kind knows how long its work can take.
        int32_t TimeoutSeconds{ 0 };
        int32_t MaxCrashes{ 3 };
        int32_t CrashWindowSeconds{ 600 };
    };

    struct Slot
    {
        std::string_view Name;
        SlotUse Use{ SlotUse::Invalid };
        ArtifactKind Accepts{ ArtifactKind::Invalid };
        // Hierarchical payload tag from general layout to semantic quantity (e.g., "Field2D/HeightM"). Empty is unchecked.
        std::string_view Payload{};
    };

    struct Output
    {
        std::string_view Name;
        ArtifactKind Produces{ ArtifactKind::Invalid };
        std::string_view Payload{};
    };

    // Returns true if tags match or one is a whole-segment prefix of the other (e.g., "Field2D" fits "Field2D/HeightM",
    // while "Field2D/TempC" does not). Empty tags match anything.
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
