#include "verity/AssetPath.hpp"
#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace vy::detail
{
bool EndsWithVyJson(std::string_view path) noexcept
{
    constexpr std::string_view k_Suffix = ".vy.json";
    return path.size() > k_Suffix.size() && path.ends_with(k_Suffix);
}

bool IsHexString(std::string_view text) noexcept
{
    for (const char ch : text)
    {
        const bool isDigit = ch >= '0' && ch <= '9';
        const bool isLower = ch >= 'a' && ch <= 'f';
        const bool isUpper = ch >= 'A' && ch <= 'F';

        if (!isDigit && !isLower && !isUpper)
        {
            return false;
        }
    }

    return !text.empty();
}

std::string NormalizeSlashes(const std::filesystem::path& path)
{
    return path.generic_string();
}

ParsedAssetFilePath ComputeLogicalPathAndSlug(std::string_view relative_path)
{
    std::string_view withoutExt = relative_path;

    if (EndsWithVyJson(withoutExt))
    {
        withoutExt.remove_suffix(8);
    }

    const size_t slashPos = withoutExt.rfind('/');
    const std::string_view dirPart = slashPos == std::string_view::npos ? std::string_view{}
                                                                        : withoutExt.substr(0, slashPos + 1);
    const std::string_view fileStem = slashPos == std::string_view::npos
                                          ? withoutExt
                                          : withoutExt.substr(slashPos + 1);

    // Strip ".<6hex>.<short_type>" when present so "foam-texture.3f9a1c.noise" becomes "foam-texture".
    std::string_view slug = fileStem;
    const size_t lastDot = fileStem.rfind('.');

    if (lastDot != std::string_view::npos && lastDot > 0)
    {
        const std::string_view beforeShortType = fileStem.substr(0, lastDot);
        const size_t secondLastDot = beforeShortType.rfind('.');

        if (secondLastDot != std::string_view::npos && secondLastDot > 0)
        {
            const std::string_view shortIdPart = beforeShortType.substr(secondLastDot + 1);

            if (shortIdPart.size() == 6 && IsHexString(shortIdPart))
            {
                slug = beforeShortType.substr(0, secondLastDot);
            }
        }
    }

    std::string logicalPath;
    logicalPath.reserve(dirPart.size() + slug.size());
    logicalPath.append(dirPart);
    logicalPath.append(slug);

    return ParsedAssetFilePath
    {
        .LogicalPath = std::move(logicalPath),
        .Slug = std::string{ slug },
    };
}

std::vector<std::filesystem::path> CollectAssetFiles(const std::filesystem::path& assets_root)
{
    std::vector<std::filesystem::path> files;
    std::error_code rootEc;

    if (!std::filesystem::is_directory(assets_root, rootEc) || rootEc)
    {
        return files;
    }

    const std::filesystem::recursive_directory_iterator endIter;
    std::error_code iterEc;

    // skip_permission_denied ignores unreadable folders; any other error still ends the scan.
    for (std::filesystem::recursive_directory_iterator iter{
             assets_root,
             std::filesystem::directory_options::skip_permission_denied,
             iterEc,
         };
         !iterEc && iter != endIter;
         iter.increment(iterEc))
    {
        std::error_code entryEc;

        if (!iter->is_regular_file(entryEc) || entryEc)
        {
            continue;
        }

        const std::string fileName = iter->path().filename().string();

        if (EndsWithVyJson(fileName))
        {
            files.push_back(iter->path());
        }
    }

    std::ranges::sort(files,
                      [](const std::filesystem::path& left, const std::filesystem::path& right)
                      {
                          return NormalizeSlashes(left) < NormalizeSlashes(right);
                      });

    return files;
}

bool TryParseObjectKey(std::string_view key, uint64_t& out_object_num) noexcept
{
    if (key.empty())
    {
        return false;
    }

    uint64_t value = 0u;
    const char* const begin = key.data();
    const char* const end = begin + key.size();
    const std::from_chars_result result = std::from_chars(begin, end, value);

    if (result.ec != std::errc{} || result.ptr != end || value == 0u)
    {
        return false;
    }

    out_object_num = value;
    return true;
}
} // namespace vy::detail
