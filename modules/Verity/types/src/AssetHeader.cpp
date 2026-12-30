#include "verity/AssetHeader.hpp"
#include "verity/VerityIds.hpp"
#include <string>
#include <string_view>

namespace vy
{
std::string SanitizeSlug(std::string_view input)
{
    std::string slug;
    slug.reserve(input.size());
    bool lastWasDash = false;

    for (const char ch : input)
    {
        const bool isUpper = ch >= 'A' && ch <= 'Z';
        const bool isLower = ch >= 'a' && ch <= 'z';
        const bool isDigit = ch >= '0' && ch <= '9';

        if (isUpper)
        {
            slug.push_back(static_cast<char>(ch - 'A' + 'a'));
            lastWasDash = false;
        }
        else if (isLower || isDigit)
        {
            slug.push_back(ch);
            lastWasDash = false;
        }
        else if ((ch == ' ' || ch == '-' || ch == '_' || ch == '.' || ch == '/') && !slug.empty() &&
                 !lastWasDash)
        {
            slug.push_back('-');
            lastWasDash = true;
        }
    }

    while (!slug.empty() && slug.back() == '-')
    {
        slug.pop_back();
    }

    if (slug.empty())
    {
        return "asset";
    }

    return slug;
}

std::string MakeAssetFileName(std::string_view slug, const AssetId& id, std::string_view short_type)
{
    std::string fileName = SanitizeSlug(slug);
    fileName.push_back('.');
    fileName.append(id.ShortHex());
    fileName.push_back('.');
    fileName.append(short_type);
    fileName.append(".vy.json");
    return fileName;
}
} // namespace vy
