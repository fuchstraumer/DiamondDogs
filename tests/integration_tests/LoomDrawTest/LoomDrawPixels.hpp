#pragma once
#ifndef DIAMOND_DOGS_LOOM_DRAW_PIXELS_TEST_HPP
#define DIAMOND_DOGS_LOOM_DRAW_PIXELS_TEST_HPP
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

// The CPU model of LoomDrawPasses' frame, as RGBA bytes of a square image of `size` pixels
namespace loom_draw
{
    // One pixel, or nothing for a pixel too near an edge to call. Row 0 is the top (NDC y = +1).
    [[nodiscard]] std::optional<std::array<int32_t, 4u>> ExpectedLit(int32_t x, int32_t y, int32_t size) noexcept;
    // The output's Clear fallback
    [[nodiscard]] std::optional<std::array<int32_t, 4u>> ExpectedFallback(int32_t x, int32_t y, int32_t size) noexcept;

    // Compares each pixel that `expected` calls, within one code value. Prints the first few misses. Returns the failures.
    [[nodiscard]] int32_t CheckPixels(std::span<const std::byte> bytes, int32_t size, std::string_view name,
                                      std::optional<std::array<int32_t, 4u>> (*expected)(int32_t, int32_t, int32_t));
}

#endif // !DIAMOND_DOGS_LOOM_DRAW_PIXELS_TEST_HPP
