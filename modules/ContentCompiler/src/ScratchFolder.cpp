#include "ScratchFolder.hpp"
#include "process/ProcessIdentity.hpp"
#include <charconv>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace
{
    using foundation::process::ProcessIdentity;

    constexpr std::string_view k_Prefix{ "cc-run-" };

    [[nodiscard]] std::string FolderNameOf(const ProcessIdentity& process);
    // Returns nothing for a folder that we did not make.
    [[nodiscard]] std::optional<ProcessIdentity> OwnerOf(const std::filesystem::path& folder);
    void DeleteFoldersOfEndedProcesses(const std::filesystem::path& parent);
}

namespace cc
{
    std::expected<std::unique_ptr<ScratchFolder>, Diagnostic> ScratchFolder::Open(const std::filesystem::path& parent)
    {
        std::error_code error;
        // A child gets the path as its working directory, so it must not depend on ours.
        const std::filesystem::path absoluteParent = std::filesystem::absolute(parent, error);
        const std::filesystem::path folder = absoluteParent / FolderNameOf(foundation::process::CurrentProcess());
        std::filesystem::create_directories(folder, error);

        if (error)
        {
            return std::unexpected(Diagnostic
            {
                .Level = Severity::Error,
                .Code = DiagnosticCode::ToolFailed,
                .Message = std::format("the scratch folder for outside programs cannot be made: {}", error.message()),
            });
        }

        DeleteFoldersOfEndedProcesses(absoluteParent);

        return std::unique_ptr<ScratchFolder>{ new ScratchFolder{ folder } };
    }

    ScratchFolder::ScratchFolder(std::filesystem::path _folder) :
        folder{ std::move(_folder) }
    {
    }

    ScratchFolder::~ScratchFolder()
    {
        std::error_code ignored;
        std::filesystem::remove_all(folder, ignored);
    }

    std::filesystem::path ScratchFolder::NextRunFolder()
    {
        ++runCount;

        return folder / std::to_string(runCount);
    }
}

namespace
{
    std::string FolderNameOf(const ProcessIdentity& process)
    {
        return std::format("{}{}-{}", k_Prefix, process.Id, process.StartTime);
    }

    std::optional<ProcessIdentity> OwnerOf(const std::filesystem::path& folder)
    {
        const std::u8string name = folder.filename().u8string();
        const std::string_view text{ reinterpret_cast<const char*>(name.data()), name.size() };

        if (!text.starts_with(k_Prefix))
        {
            return std::nullopt;
        }

        ProcessIdentity process;
        const char* const end = text.data() + text.size();
        const std::from_chars_result id = std::from_chars(text.data() + k_Prefix.size(), end, process.Id);

        if (id.ec != std::errc{} || id.ptr == end)
        {
            return std::nullopt;
        }

        const std::from_chars_result time = std::from_chars(id.ptr + 1, end, process.StartTime);

        // The name must come out the same, so that a folder of somebody else with a similar name stays.
        return time.ec == std::errc{} && FolderNameOf(process) == text ? std::optional{ process } : std::nullopt;
    }

    void DeleteFoldersOfEndedProcesses(const std::filesystem::path& parent)
    {
        std::error_code error;

        std::filesystem::directory_iterator entry{ parent, error };

        for (const std::filesystem::directory_iterator end; !error && entry != end; entry.increment(error))
        {
            const std::optional<ProcessIdentity> owner = OwnerOf(entry->path());

            if (owner.has_value() && !foundation::process::IsRunning(*owner))
            {
                std::error_code ignored;
                std::filesystem::remove_all(entry->path(), ignored);
            }
        }
    }
}
