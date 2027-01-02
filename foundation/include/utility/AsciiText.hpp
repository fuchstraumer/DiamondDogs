#pragma once
#ifndef FOUNDATION_UTILITY_ASCII_TEXT_HPP
#define FOUNDATION_UTILITY_ASCII_TEXT_HPP

#include <string_view>

namespace foundation
{
/** @brief Returns whether two strings are equal when ASCII letter case is ignored. */
[[nodiscard]] bool EqualsIgnoreCase(std::string_view left, std::string_view right) noexcept;
}

#endif // !FOUNDATION_UTILITY_ASCII_TEXT_HPP
