#include "DocumentFile.hpp"
#include "DocumentJson.hpp"
#include "GraphDocument.hpp"
#include "KindRegistry.hpp"
#include "TextFile.hpp"
#include <cassert>
#include <expected>
#include <utility>

namespace graphdoc
{

namespace
{
    // Empty if the document has no text form. Such a document always counts as changed.
    [[nodiscard]] std::string TextOf(const GraphDocument& document);
}

DocumentFile::DocumentFile(const cc::KindRegistry& _registry, GraphSettings _defaults, const GraphDocument& document) :
    registry{ &_registry },
    defaults{ std::move(_defaults) }
{
    markSaved(document, TextOf(document));
}

void DocumentFile::MarkUnchanged(const GraphDocument& document)
{
    assert(path.empty() && "a document with a file is unchanged after a save");

    markSaved(document, TextOf(document));
}

void DocumentFile::New(GraphDocument& document)
{
    document.ReplaceWith(MakeDocument(*registry, defaults));
    path.clear();
    diskText.reset();
    markSaved(document, TextOf(document));
}

OpenOutcome DocumentFile::Open(GraphDocument& document, const std::filesystem::path& file_path)
{
    std::optional<std::string> text = cc::ReadTextFile(file_path);

    if (!text.has_value())
    {
        FileProblem unreadable{ .Kind = FileProblemKind::NotReadable, .Node = {}, .Message = "The file cannot be read." };

        return OpenOutcome{ .IsOpen = false, .Problems = { std::move(unreadable) } };
    }

    DocumentRead read = ReadDocumentJson(*text, *registry, defaults);

    if (!read.Document.has_value())
    {
        return OpenOutcome{ .IsOpen = false, .Problems = std::move(read.Problems) };
    }

    document.ReplaceWith(std::move(*read.Document));
    path.clear();
    diskText.reset();

    if (read.Problems.empty())
    {
        path = file_path;
        diskText = std::move(text);
    }

    markSaved(document, TextOf(document));

    return OpenOutcome{ .IsOpen = true, .Problems = std::move(read.Problems) };
}

OpenOutcome DocumentFile::Restore(GraphDocument& document, std::string_view text, const std::filesystem::path& file_path)
{
    DocumentRead read = ReadDocumentJson(text, *registry, defaults);

    if (!read.Document.has_value())
    {
        return OpenOutcome{ .IsOpen = false, .Problems = std::move(read.Problems) };
    }

    document.ReplaceWith(std::move(*read.Document));
    path = read.Problems.empty() ? file_path : std::filesystem::path{};
    diskText = path.empty() ? std::nullopt : cc::ReadTextFile(path);
    savedText.clear();
    checkedRevision.reset();

    return OpenOutcome{ .IsOpen = true, .Problems = std::move(read.Problems) };
}

SaveOutcome DocumentFile::Save(const GraphDocument& document, const std::filesystem::path& file_path, Overwrite overwrite)
{
    std::expected<std::string, FileProblem> text = WriteDocumentJson(document);

    if (!text.has_value())
    {
        return SaveOutcome{ .Result = SaveResult::Failed, .Message = std::move(text.error().Message) };
    }

    const std::optional<std::string> onDisk = cc::ReadTextFile(file_path);
    const bool isOwnText = file_path == path && onDisk == diskText;

    if (onDisk.has_value() && !isOwnText && overwrite != Overwrite::Always)
    {
        return SaveOutcome{ .Result = SaveResult::ChangedOnDisk, .Message = {} };
    }

    const bool isWritten = onDisk.has_value() && isOwnText && *text == savedText;

    if (!isWritten)
    {
        if (!cc::ReplaceTextFile(file_path, *text))
        {
            return SaveOutcome
            {
                .Result = SaveResult::Failed,
                .Message = "The folder does not exist or is read-only, the disk is full, or another program has the file open.",
            };
        }

        diskText = *text;
    }

    path = file_path;
    markSaved(document, std::move(*text));

    return SaveOutcome{ .Result = SaveResult::Success, .Message = {} };
}

const std::filesystem::path& DocumentFile::Path() const noexcept
{
    return path;
}

bool DocumentFile::IsChanged(const GraphDocument& document)
{
    if (checkedRevision == document.Revision())
    {
        return isChanged;
    }

    // the text of a drag in progress would be made again in each frame
    if (document.IsStepOpen())
    {
        return true;
    }

    isChanged = savedText.empty() || TextOf(document) != savedText;
    checkedRevision = document.Revision();

    return isChanged;
}

void DocumentFile::markSaved(const GraphDocument& document, std::string text)
{
    savedText = std::move(text);
    checkedRevision = document.Revision();
    isChanged = savedText.empty();
}

namespace
{
    std::string TextOf(const GraphDocument& document)
    {
        std::expected<std::string, FileProblem> text = WriteDocumentJson(document);

        return text.has_value() ? std::move(*text) : std::string{};
    }
}

}
