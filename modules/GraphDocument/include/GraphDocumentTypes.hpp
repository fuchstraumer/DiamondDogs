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

// Identifies a node for the life of its document. An id is never used again, and an undo brings back the same id.
struct NodeId
{
    uint32_t Value{ 0 };

    [[nodiscard]] constexpr bool IsValid() const noexcept
    {
        return Value != 0;
    }

    friend constexpr auto operator<=>(const NodeId&, const NodeId&) noexcept = default;
};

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

// In a document, the names point into the kind registry. A slot has one wire at most.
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
    // The output and the slot take different kinds of artifact, for example bytes and a GPU image.
    ArtifactsDiffer,
    // The payload tags do not fit, for example a temperature on a height slot.
    PayloadsDiffer,
    WouldMakeCycle,
    NoSuchWire,
    WrongParamsType,
};

[[nodiscard]] std::string_view ToString(EditResult result) noexcept;

}

#endif // !DIAMOND_DOGS_GRAPH_DOCUMENT_TYPES_HPP
