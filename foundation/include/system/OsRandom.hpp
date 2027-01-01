#pragma once
#ifndef DIAMOND_DOGS_FOUNDATION_SYSTEM_OS_RANDOM_HPP
#define DIAMOND_DOGS_FOUNDATION_SYSTEM_OS_RANDOM_HPP
#include <cstddef>
#include <span>

namespace foundation::system
{

/** @brief Fills the output span with cryptographically strong random bytes from the operating system. Aborts the
 *  process if the operating system random source fails. */
void FillRandomBytes(std::span<std::byte> out) noexcept;

} // namespace foundation::system

#endif // !DIAMOND_DOGS_FOUNDATION_SYSTEM_OS_RANDOM_HPP
