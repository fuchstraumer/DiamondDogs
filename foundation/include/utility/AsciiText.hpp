#pragma once
#ifndef FOUNDATION_UTILITY_ASCII_TEXT_HPP
#define FOUNDATION_UTILITY_ASCII_TEXT_HPP

#include <string_view>

namespace foundation
{
/** @brief Returns whether two strings are equal when ASCII letter case is ignored. */
[[nodiscard]] bool EqualsIgnoreCase(std::string_view left, std::string_view right) noexcept;

/** @brief Returns @p text with leading and trailing spaces, tabs, carriage returns, and line feeds removed. */
[[nodiscard]] std::string_view TrimWhitespace(std::string_view text) noexcept;
}

#endif // !FOUNDATION_UTILITY_ASCII_TEXT_HPP
