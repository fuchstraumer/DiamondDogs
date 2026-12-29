#include "UiText.hpp"
#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>

namespace
{
    [[nodiscard]] bool IsUpper(char letter) noexcept;
    [[nodiscard]] bool IsLower(char letter) noexcept;
    [[nodiscard]] bool IsDigit(char letter) noexcept;
    // "F2", "UV", and "X" keep their capitals.
    [[nodiscard]] bool IsSymbol(std::string_view word) noexcept;
}

namespace dd::ui
{
    std::string LabelFromName(std::string_view name)
    {
        if (name.contains(' '))
        {
            return std::string{ name };
        }

        std::string label;
        label.reserve(name.size() + 4);
        size_t index = 0;

        while (index < name.size())
        {
            if (name[index] == '_')
            {
                ++index;
                continue;
            }

            const size_t wordStart = index;
            ++index;

            while (index < name.size() && name[index] != '_')
            {
                const char previous = name[index - 1];
                const char letter = name[index];
                const bool endsWord = IsLower(previous) || IsDigit(previous);
                const bool isBeforeLower = index + 1 < name.size() && IsLower(name[index + 1]);

                if (IsUpper(letter) && (endsWord || (IsUpper(previous) && isBeforeLower)))
                {
                    break;
                }

                ++index;
            }

            const std::string_view word = name.substr(wordStart, index - wordStart);

            if (!label.empty())
            {
                label += ' ';

                if (IsUpper(word.front()) && !IsSymbol(word))
                {
                    label += static_cast<char>(word.front() - 'A' + 'a');
                    label.append(word.substr(1));
                    continue;
                }
            }

            label.append(word);
        }

        return label;
    }
}

namespace
{
    bool IsUpper(char letter) noexcept
    {
        return letter >= 'A' && letter <= 'Z';
    }

    bool IsLower(char letter) noexcept
    {
        return letter >= 'a' && letter <= 'z';
    }

    bool IsDigit(char letter) noexcept
    {
        return letter >= '0' && letter <= '9';
    }

    bool IsSymbol(std::string_view word) noexcept
    {
        return std::ranges::none_of(word, IsLower);
    }
}
