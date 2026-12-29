#pragma once
#ifndef DIAMOND_DOGS_EDITOR_UI_UI_TEXT_HPP
#define DIAMOND_DOGS_EDITOR_UI_UI_TEXT_HPP
#include <string>
#include <string_view>

namespace dd::ui
{
    /** @brief Returns the text that the author sees for the name of a field, a case or a kind, in sentence case:
     *  "OctaveCount" is "Octave count", "OriginX" is "Origin X" and "F2MinusF1" is "F2 minus F1". Text that has spaces
     *  is returned unchanged. */
    [[nodiscard]] std::string LabelFromName(std::string_view name);
}

#endif // !DIAMOND_DOGS_EDITOR_UI_UI_TEXT_HPP
