#include "UiText.hpp"
#include <algorithm>
#include <cstddef>
#include <vector>

namespace
{
    [[nodiscard]] bool IsUpper(char letter) noexcept;
    [[nodiscard]] bool IsLower(char letter) noexcept;
    [[nodiscard]] bool IsDigit(char letter) noexcept;
    // "F2", "UV" and "X" keep their capitals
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

        std::vector<std::string> words(1);

        for (size_t index = 0; index < name.size(); ++index)
        {
            const char letter = name[index];

            if (letter == '_')
            {
                words.emplace_back();
                continue;
            }

            const char previous = index > 0 ? name[index - 1] : '\0';
            const bool endsAWord = IsLower(previous) || IsDigit(previous);
            const bool isBeforeLower = index + 1 < name.size() && IsLower(name[index + 1]);

            if (IsUpper(letter) && (endsAWord || (IsUpper(previous) && isBeforeLower)))
            {
                words.emplace_back();
            }

            words.back() += letter;
        }

        std::string label;

        for (std::string& word : words)
        {
            if (word.empty())
            {
                continue;
            }

            if (!label.empty())
            {
                label += ' ';

                if (IsUpper(word.front()) && !IsSymbol(word))
                {
                    word.front() = static_cast<char>(word.front() - 'A' + 'a');
                }
            }

            label += word;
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
