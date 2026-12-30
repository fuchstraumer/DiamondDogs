#include "TextFile.hpp"
#include "io/TextFile.hpp"
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace cc
{

bool ReplaceTextFile(const std::filesystem::path& path, std::string_view text)
{
    return foundation::io::ReplaceTextFile(path, text);
}

std::optional<std::string> ReadTextFile(const std::filesystem::path& path)
{
    return foundation::io::ReadTextFile(path);
}

}