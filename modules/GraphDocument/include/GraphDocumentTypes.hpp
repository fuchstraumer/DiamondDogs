#pragma once
#ifndef DIAMOND_DOGS_GRAPH_DOCUMENT_TYPES_HPP
#define DIAMOND_DOGS_GRAPH_DOCUMENT_TYPES_HPP
#include "ContentTypes.hpp"
#include "ParamsBox.hpp"
#include <compare>
#include <cstdint>
#include <string_view>

namespace graphdoc
{

// Stable node identifier for the lifetime of a document. IDs are never reused; undo restores the original ID.
struct NodeId
{
    uint32_t Value{ 0 };

    [[nodiscard]] constexpr bool IsValid() const noexcept
    {
        return Value != 0;
    }

    friend constexpr auto operator<=>(const NodeId&, const NodeId&) noexcept = default;
};

// The largest id that RestoreNode() takes, so that new nodes still have ids after it.
inline constexpr uint32_t k_MaxRestoredId{ 1'000'000'000u };

struct CanvasPosition
{
    float X{ 0.0f };
    float Y{ 0.0f };

    friend constexpr bool operator==(const CanvasPosition&, const CanvasPosition&) noexcept = default;
};

struct DocumentNode
{
    NodeId Id;
    cc::KindId Kind;
    cc::ParamsBox Params;
    CanvasPosition Position;
};

/** Values that belong to the whole graph and not to one node, for example the area that every source node covers. The
 * document does not know what they mean: Apply() returns the parameters of a node with the settings written into them.
 * It must be a pure function, and return the parameters unchanged for a kind that does not use the settings. */
struct GraphSettings
{
    cc::ParamsBox Value;
    cc::ParamsBox (*Apply)(const cc::ParamsBox& node_params, const cc::ParamsBox& settings){ nullptr };
    // The field of the parameters that Apply() replaces, or empty. A node's own value of it has no effect, so a file does
    // not store it.
    std::string_view ReplacedField;
};

// Output and Slot point into the frozen KindRegistry. Each input slot holds at most one wire.
struct Wire
{
    NodeId From;
    std::string_view Output;
    NodeId To;
    std::string_view Slot;

    friend constexpr bool operator==(const Wire&, const Wire&) noexcept = default;
};

enum class EditResult : uint8_t
{
    Invalid = 0,
    Success = 1,
    UnknownKind,
    UnknownNode,
    UnknownOutput,
    UnknownSlot,
    // Output and slot expect different artifact kinds (for example, CpuBytes vs. GpuImage).
    ArtifactsDiffer,
    // Payload tags are incompatible (for example, temperature wired into a height slot).
    PayloadsDiffer,
    WouldMakeCycle,
    NoSuchWire,
    WrongParamsType,
    // RestoreNode() got an id that is 0, too large, or in use.
    IdNotFree,
};

[[nodiscard]] std::string_view ToString(EditResult result) noexcept;

/** Returns whether a slot takes this output: Success, ArtifactsDiffer or PayloadsDiffer. A menu uses it for a kind that
 * has no node yet. */
[[nodiscard]] EditResult CheckFit(const cc::Output& output, const cc::Slot& slot) noexcept;

}

#endif // !DIAMOND_DOGS_GRAPH_DOCUMENT_TYPES_HPP
