#pragma once
#ifndef DIAMOND_DOGS_GRAPH_DOCUMENT_DOCUMENT_FILE_HPP
#define DIAMOND_DOGS_GRAPH_DOCUMENT_DOCUMENT_FILE_HPP
#include "DocumentJson.hpp"
#include "GraphDocumentTypes.hpp"
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace graphdoc
{

class GraphDocument;

enum class SaveResult : uint8_t
{
    Invalid = 0,
    Success = 1,
    // Another program changed the file after this one read or wrote it. Nothing was written.
    ChangedOnDisk,
    Failed,
};

enum class Overwrite : uint8_t
{
    Invalid = 0,
    // Refuses to replace a file that another program changed.
    OnlyOwnText,
    Always,
};

struct SaveOutcome
{
    SaveResult Result{ SaveResult::Invalid };
    // Set for Failed.
    std::string Message;
};

struct OpenOutcome
{
    // False if the document is unchanged because the file is not usable.
    bool IsOpen{ false };
    std::vector<FileProblem> Problems;
};

/** The file that belongs to a document. It knows what is on the disk, so it can tell if the document differs from it.
 * Single-threaded. */
class DocumentFile
{
public:
    /** Starts with a document that has no file. Its content now counts as saved. */
    DocumentFile(const cc::KindRegistry& _registry, GraphSettings _defaults, const GraphDocument& document);

    /** Takes the current content for the saved one. Only for a document without a file. */
    void MarkUnchanged(const GraphDocument& document);
    /** Empties the document. An undo cannot revert this. */
    void New(GraphDocument& document);
    /** Replaces the document with the file. After a file with problems, Path() is empty, so a save cannot replace the only
     * complete copy without a question. The document must not have an open step, here and in Restore(). */
    [[nodiscard]] OpenOutcome Open(GraphDocument& document, const std::filesystem::path& file_path);
    /** Replaces the document with a text that was kept for a crash. It counts as changed until the next save. file_path is
     * the file that the text belonged to, or empty. */
    [[nodiscard]] OpenOutcome Restore(GraphDocument& document, std::string_view text, const std::filesystem::path& file_path);
    /** Writes the document. The file is always the old one or the whole new one. After a success, Path() is file_path. An
     * unchanged document is not written again, so its file keeps its date. */
    [[nodiscard]] SaveOutcome Save(const GraphDocument& document, const std::filesystem::path& file_path, Overwrite overwrite);

    // Empty for a document that was never saved.
    [[nodiscard]] const std::filesystem::path& Path() const noexcept;
    /** Returns whether the text of the document differs from the saved one, so an undo back to it counts as unchanged. A
     * document with an open step counts as changed. Costs nothing if the document has the same Revision() as last time. */
    [[nodiscard]] bool IsChanged(const GraphDocument& document);

private:
    void markSaved(const GraphDocument& document, std::string text);

    const cc::KindRegistry* registry{ nullptr };
    GraphSettings defaults;
    std::filesystem::path path;
    // The bytes of the file as this program last read or wrote them. Git can have changed its line ends.
    std::optional<std::string> diskText;
    // The text of the document when it was last equal to the file. Empty after Restore().
    std::string savedText;
    std::optional<uint64_t> checkedRevision;
    bool isChanged{ false };
};

}

#endif // !DIAMOND_DOGS_GRAPH_DOCUMENT_DOCUMENT_FILE_HPP
