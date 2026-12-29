#include "TextFile.hpp"
#include "MoveIntoPlace.hpp"
#include "WriteWholeFile.hpp"
#include <array>
#include <fstream>
#include <ios>
#include <iterator>
#include <span>
#include <system_error>

namespace cc
{

bool ReplaceTextFile(const std::filesystem::path& path, std::string_view text)
{
    // always the same name, so a file that a crash left is replaced by the next save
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

    // an ifstream opens a folder on some platforms
    if (!std::filesystem::is_regular_file(path, error))
    {
        return std::nullopt;
    }

    std::ifstream file{ path, std::ios::binary };
    std::string text{ std::istreambuf_iterator<char>{ file }, std::istreambuf_iterator<char>{} };

    if (file.bad() || !file.is_open())
    {
        return std::nullopt;
    }

    return text;
}

}
