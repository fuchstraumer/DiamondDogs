#include "ToolTable.hpp"
#include "content/RecipeKey.hpp"
#include <algorithm>
#include <format>
#include <span>
#include <string_view>
#include <system_error>
#include <utility>

namespace
{
    // Relative, and inside the folder of the tool.
    [[nodiscard]] bool IsInsideFolder(const std::filesystem::path& file);
    [[nodiscard]] std::filesystem::path PathOf(std::string_view utf8);
    [[nodiscard]] cc::Diagnostic MakeProblem(std::string message);
}

namespace cc
{
    std::expected<foundation::content::BlobKey, Diagnostic> ToolTable::Add(const ToolDescription& tool)
    {
        // The program is first, and the order of the other files has no meaning.
        std::vector<std::string> names = tool.OtherFiles;
        std::ranges::sort(names);
        names.insert(names.begin(), tool.Program);
        std::string manifest;

        for (const std::string& name : names)
        {
            if (!IsInsideFolder(PathOf(name)))
            {
                return std::unexpected(MakeProblem(
                    std::format("the file \"{}\" of a tool is not a relative path inside its folder", name)));
            }

            if (std::ranges::count(names, name) > 1)
            {
                return std::unexpected(MakeProblem(std::format("the tool lists the file \"{}\" twice", name)));
            }

            const std::expected<foundation::content::BlobKey, Diagnostic> contents =
                files.Add(tool.Folder / PathOf(name));

            if (!contents.has_value())
            {
                return std::unexpected(MakeProblem(contents.error().Message));
            }

            // No file name contains a zero byte or a line end.
            manifest += name;
            manifest += '\0';
            manifest += foundation::content::ToHex(*contents);
            manifest += '\n';
        }

        const foundation::content::BlobKey key = foundation::content::HashBlob(std::as_bytes(std::span{ manifest }));

        // A child runs in another working directory, so the path must be absolute.
        std::error_code error;
        std::filesystem::path program = std::filesystem::absolute(tool.Folder / PathOf(tool.Program), error);

        if (error)
        {
            return std::unexpected(MakeProblem(std::format("the path of the tool \"{}\" is not valid", tool.Program)));
        }

        programs.try_emplace(key, std::move(program));

        return key;
    }

    const std::filesystem::path* ToolTable::FindProgram(const foundation::content::BlobKey& tool) const
    {
        const auto found = programs.find(tool);

        return found == programs.end() ? nullptr : &found->second;
    }
}

namespace
{
    bool IsInsideFolder(const std::filesystem::path& file)
    {
        return !file.empty() && !file.has_root_path() && std::ranges::find(file, "..") == file.end();
    }

    std::filesystem::path PathOf(std::string_view utf8)
    {
        return std::filesystem::path{ std::u8string{ utf8.begin(), utf8.end() } };
    }

    cc::Diagnostic MakeProblem(std::string message)
    {
        return cc::Diagnostic
        {
            .Level = cc::Severity::Error,
            .Code = cc::DiagnosticCode::ToolNotReadable,
            .Message = std::move(message),
        };
    }
}
