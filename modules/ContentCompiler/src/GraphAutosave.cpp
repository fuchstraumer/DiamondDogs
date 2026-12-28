#include "GraphAutosave.hpp"
#include "ContentDiagnostic.hpp"
#include "GraphJson.hpp"
#include "MoveIntoPlace.hpp"
#include "WriteWholeFile.hpp"
#include <array>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace cc
{

std::vector<Diagnostic> SaveGraphFile(const std::filesystem::path& path, const GraphFile& file)
{
    const std::expected<std::string, std::vector<Diagnostic>> text = WriteGraphJson(file);

    if (!text.has_value())
    {
        return text.error();
    }

    // always the same name, so a file that a crash left is replaced by the next save
    std::filesystem::path unfinished = path;
    unfinished += ".part";
    const std::array parts{ detail::FilePart{ .Offset = 0, .Bytes = std::as_bytes(std::span{ *text }) } };

    if (detail::WriteWholeFile(unfinished, text->size(), parts) && detail::MoveIntoPlace(unfinished, path))
    {
        return {};
    }

    std::error_code ignored;
    std::filesystem::remove(unfinished, ignored);
    // path::string() throws on some characters under Windows code pages
    const std::u8string pathText = path.generic_u8string();

    return
    {
        Diagnostic
        {
            .Level = Severity::Error,
            .Code = DiagnosticCode::GraphNotSaved,
            .Message = std::format("the graph was not saved to \"{}\": the folder does not exist or is not writable, the "
                                   "disk is full, or another program has the file open",
                                   std::string{ pathText.begin(), pathText.end() }),
        },
    };
}

GraphAutosave::GraphAutosave(std::filesystem::path path, int64_t interval_nanoseconds) :
    path{ std::move(path) },
    interval{ interval_nanoseconds }
{
}

void GraphAutosave::MarkChanged() noexcept
{
    isChanged = true;
}

std::vector<Diagnostic> GraphAutosave::Tick(const GraphFile& file, int64_t now_nanoseconds)
{
    const bool isTooSoon = lastTry.has_value() && now_nanoseconds - *lastTry < interval;

    if (!isChanged || isTooSoon)
    {
        return {};
    }

    lastTry = now_nanoseconds;

    return SaveNow(file);
}

std::vector<Diagnostic> GraphAutosave::SaveNow(const GraphFile& file)
{
    if (!isChanged)
    {
        return {};
    }

    std::vector<Diagnostic> problems = SaveGraphFile(path, file);
    isChanged = !problems.empty();

    return problems;
}

bool GraphAutosave::HasUnsavedChanges() const noexcept
{
    return isChanged;
}

}
