#include "RecoveryFolder.hpp"
#include "DocumentFile.hpp"
#include "DocumentJson.hpp"
#include "GraphDocument.hpp"
#include "TextFile.hpp"
#include "content/JsonWriter.hpp"
#include "process/ProcessIdentity.hpp"
#include <cstdint>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <charconv>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace graphdoc
{

namespace
{
    using foundation::process::ProcessIdentity;

    constexpr std::string_view k_RecoverySchema{ "graphdoc.Recovery" };
    constexpr std::string_view k_Extension{ ".recovery.json" };

    // "<process id>-<start time>.recovery.json"
    [[nodiscard]] std::string FileNameOf(const ProcessIdentity& process);
    [[nodiscard]] std::optional<ProcessIdentity> OwnerOf(std::string_view file_name) noexcept;
    [[nodiscard]] std::string WrapText(const std::filesystem::path& document_path, std::string_view document_text);
    [[nodiscard]] std::optional<LeftWork> ReadLeftWork(const std::filesystem::path& file);
}

RecoveryFolder::RecoveryFolder(std::filesystem::path _folder) :
    folder{ std::move(_folder) }
{
    if (!folder.empty())
    {
        ownFile = folder / FileNameOf(foundation::process::CurrentProcess());
    }
}

bool RecoveryFolder::Tick(DocumentFile& file, const GraphDocument& document, int64_t now_nanoseconds)
{
    if (!file.IsChanged(document))
    {
        Forget();

        return true;
    }

    const bool isTooSoon = lastTry.has_value() && now_nanoseconds - *lastTry < k_RecoveryIntervalNanoseconds;

    if (isTooSoon || document.IsStepOpen())
    {
        return true;
    }

    const bool isKept = keptRevision == document.Revision();

    if (isKept)
    {
        return true;
    }

    lastTry = now_nanoseconds;

    return KeepNow(file, document);
}

bool RecoveryFolder::KeepNow(DocumentFile& file, const GraphDocument& document)
{
    if (folder.empty() || !file.IsChanged(document) || keptRevision == document.Revision())
    {
        return true;
    }

    const std::expected<std::string, FileProblem> text = WriteDocumentJson(document);

    if (!text.has_value() || !cc::ReplaceTextFile(ownFile, WrapText(file.Path(), *text)))
    {
        isBroken = true;

        return false;
    }

    keptRevision = document.Revision();
    hasOwnFile = true;
    isBroken = false;

    return true;
}

void RecoveryFolder::Forget()
{
    keptRevision.reset();
    isBroken = false;

    if (hasOwnFile)
    {
        std::error_code error;
        std::filesystem::remove(ownFile, error);
        // Retry on the next call if an antivirus scanner briefly holds the file open.
        hasOwnFile = static_cast<bool>(error);
    }
}

bool RecoveryFolder::IsBroken() const noexcept
{
    return isBroken;
}

std::optional<LeftWork> RecoveryFolder::FindLeftWork() const
{
    std::optional<LeftWork> newest;

    if (folder.empty())
    {
        return newest;
    }

    std::error_code error;

    for (std::filesystem::directory_iterator entry{ folder, error }; !error && entry != std::filesystem::directory_iterator{};
         entry.increment(error))
    {
        // path::string() throws on some characters under Windows code pages
        const std::u8string name = entry->path().filename().u8string();
        const std::optional<ProcessIdentity> owner = OwnerOf({ reinterpret_cast<const char*>(name.data()), name.size() });

        if (!owner.has_value() || foundation::process::IsRunning(*owner))
        {
            continue;
        }

        std::optional<LeftWork> work = ReadLeftWork(entry->path());

        if (work.has_value() && (!newest.has_value() || work->KeptAt > newest->KeptAt))
        {
            newest = std::move(work);
        }
    }

    return newest;
}

void RecoveryFolder::Delete(const LeftWork& work)
{
    std::error_code ignored;
    std::filesystem::remove(work.File, ignored);
}

namespace
{
    std::string FileNameOf(const ProcessIdentity& process)
    {
        return std::format("{}-{}{}", process.Id, process.StartTime, k_Extension);
    }

    std::optional<ProcessIdentity> OwnerOf(std::string_view file_name) noexcept
    {
        ProcessIdentity owner;
        const char* const end = file_name.data() + file_name.size();
        const std::from_chars_result id = std::from_chars(file_name.data(), end, owner.Id);

        if (id.ec != std::errc{} || id.ptr == end || *id.ptr != '-')
        {
            return std::nullopt;
        }

        const std::from_chars_result time = std::from_chars(id.ptr + 1, end, owner.StartTime);

        if (time.ec != std::errc{} || std::string_view{ time.ptr, end } != k_Extension)
        {
            return std::nullopt;
        }

        return owner;
    }

    std::string WrapText(const std::filesystem::path& document_path, std::string_view document_text)
    {
        const std::u8string path = document_path.generic_u8string();
        foundation::content::JsonWriter writer{ foundation::content::JsonStyle::Compact };
        writer.String({ reinterpret_cast<const char*>(path.data()), path.size() });
        // no container is open, so this cannot fail
        const std::string quoted = *writer.Finish();

        // the document is JSON already, and stays readable like this
        return std::format("{{\n\"schema\": \"{}\",\n\"file\": {},\n\"document\": {}}}\n", k_RecoverySchema, quoted,
                           document_text);
    }

    std::optional<LeftWork> ReadLeftWork(const std::filesystem::path& file)
    {
        using nlohmann::json;

        const std::optional<std::string> text = cc::ReadTextFile(file);
        const json root = text.has_value() ? json::parse(*text, nullptr, false) : json{};

        if (!root.is_object() || root.value("schema", json{}) != json(k_RecoverySchema))
        {
            return std::nullopt;
        }

        const auto document = root.find("document");
        const auto path = root.find("file");
        const bool hasPath = path != root.end() && path->is_string();
        std::error_code error;
        const std::filesystem::file_time_type keptAt = std::filesystem::last_write_time(file, error);

        if (document == root.end() || !hasPath || error)
        {
            return std::nullopt;
        }

        const std::string& pathText = path->get_ref<const std::string&>();

        return LeftWork
        {
            .File = file,
            .DocumentPath = std::filesystem::path{ std::u8string{ pathText.begin(), pathText.end() } },
            .DocumentText = document->dump(),
            .KeptAt = keptAt,
        };
    }
}

}
