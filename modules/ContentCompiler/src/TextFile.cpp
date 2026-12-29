#include "TextFile.hpp"
#include "MoveIntoPlace.hpp"
#include "WriteWholeFile.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>

namespace cc
{

bool ReplaceTextFile(const std::filesystem::path& path, std::string_view text)
{
    // Reuse a fixed temporary name so a file left behind by a crash is overwritten on the next save.
    std::filesystem::path unfinished = path;
    unfinished += ".part";
    const std::array parts{ detail::FilePart{ .Offset = 0, .Bytes = std::as_bytes(std::span{ text }) } };

    if (detail::WriteWholeFile(unfinished, text.size(), parts) && detail::MoveIntoPlace(unfinished, path))
    {
        return true;
    }

    std::error_code ignored;
    std::filesystem::remove(unfinished, ignored);

    return false;
}

std::optional<std::string> ReadTextFile(const std::filesystem::path& path)
{
    std::error_code error;

    // Guard against directories, which std::ifstream can open on some platforms.
    if (!std::filesystem::is_regular_file(path, error))
    {
        return std::nullopt;
    }

    const std::uintmax_t fileSize = std::filesystem::file_size(path, error);

    if (error)
    {
        return std::nullopt;
    }

    std::ifstream file{ path, std::ios::binary };

    if (!file.is_open())
    {
        return std::nullopt;
    }

    std::string text(static_cast<size_t>(fileSize), '\0');

    if (fileSize > 0u)
    {
        file.read(text.data(), static_cast<std::streamsize>(fileSize));

        if (file.bad() || (!file && !file.eof()))
        {
            return std::nullopt;
        }

        text.resize(static_cast<size_t>(file.gcount()));
    }

    return text;
}

}
