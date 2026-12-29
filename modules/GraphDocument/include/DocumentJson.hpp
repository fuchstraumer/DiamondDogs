#pragma once
#ifndef DIAMOND_DOGS_GRAPH_DOCUMENT_DOCUMENT_JSON_HPP
#define DIAMOND_DOGS_GRAPH_DOCUMENT_DOCUMENT_JSON_HPP
#include "GraphDocument.hpp"
#include "GraphDocumentTypes.hpp"
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cc
{
    class KindRegistry;
}

namespace graphdoc
{

inline constexpr std::string_view k_DocumentSchema{ "graphdoc.GraphDocument" };
inline constexpr int64_t k_DocumentVersion{ 1 };

enum class FileProblemKind : uint8_t
{
    Invalid = 0,
    // The text is not JSON, or it is a file of another program.
    NotADocument,
    NewerVersion,
    // A member is missing, unknown, there twice, or of the wrong type.
    Malformed,
    UnknownKind,
    BadNodeId,
    // A parameter or a setting has a value that its type does not take.
    BadValue,
    RefusedWire,
    NotReadable,
    NotWritten,
};

[[nodiscard]] std::string_view ToString(FileProblemKind kind) noexcept;

struct FileProblem
{
    FileProblemKind Kind{ FileProblemKind::Invalid };
    // Invalid if the problem does not belong to one node.
    NodeId Node;
    // A complete sentence for the author.
    std::string Message;
};

struct DocumentRead
{
    // Empty if the file as a whole is not usable. Otherwise everything that could be read.
    std::optional<GraphDocument> Document;
    // Each problem is something of the file that Document does not have.
    std::vector<FileProblem> Problems;
};

/** Returns the text of the document: nodes by id, each one with its wires in the order of its slots. Two documents with
 * the same content have the same text, whatever edits made them. Fails only for a parameter with text that is not UTF-8. */
[[nodiscard]] std::expected<std::string, FileProblem> WriteDocumentJson(const GraphDocument& document);

/** Reads what WriteDocumentJson() wrote. A damaged part is left out and reported, and the rest is read. defaults are the
 * settings of a new document; its Value is empty for a document without settings. */
[[nodiscard]] DocumentRead ReadDocumentJson(std::string_view json_text, const cc::KindRegistry& registry,
                                            const GraphSettings& defaults);

/** Returns an empty document. settings.Value may be empty. */
[[nodiscard]] GraphDocument MakeDocument(const cc::KindRegistry& registry, const GraphSettings& settings);

}

#endif // !DIAMOND_DOGS_GRAPH_DOCUMENT_DOCUMENT_JSON_HPP
