#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_EROSION_OPTIONS_HPP
#define DIAMOND_DOGS_PLANET_GEN_EROSION_OPTIONS_HPP
#include "ErosionTypes.hpp"
#include <span>

namespace planet::erosion
{
    [[nodiscard]] RunOptions DefaultOptions() noexcept;
    [[nodiscard]] bool ParseOptions(std::span<char* const> arguments, RunOptions& out_options);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_OPTIONS_HPP
