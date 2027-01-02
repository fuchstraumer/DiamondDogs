#include "utility/AsciiText.hpp"

#include <cstddef>
#include <string_view>

namespace
{
    [[nodiscard]] unsigned char FoldAsciiLower(char ch) noexcept;
}

namespace foundation
{
bool EqualsIgnoreCase(std::string_view left, std::string_view right) noexcept
{
    if (left.size() != right.size())
    {
        return false;
    }

    for (size_t index = 0u; index < left.size(); ++index)
    {
        if (FoldAsciiLower(left[index]) != FoldAsciiLower(right[index]))
        {
            return false;
        }
    }

    return true;
}

std::string_view TrimWhitespace(std::string_view text) noexcept
{
    constexpr std::string_view k_Whitespace = " \t\r\n";
    const size_t first = text.find_first_not_of(k_Whitespace);

    if (first == std::string_view::npos)
    {
        return {};
    }

    const size_t last = text.find_last_not_of(k_Whitespace);

    return text.substr(first, last - first + 1u);
}
}

namespace
{
    unsigned char FoldAsciiLower(char ch) noexcept
    {
        const unsigned char code = static_cast<unsigned char>(ch);

        if (code >= static_cast<unsigned char>('A') && code <= static_cast<unsigned char>('Z'))
        {
            return static_cast<unsigned char>(code + static_cast<unsigned char>('a' - 'A'));
        }

        return code;
    }
}
