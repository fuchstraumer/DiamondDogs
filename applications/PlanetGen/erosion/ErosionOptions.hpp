#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_EROSION_OPTIONS_HPP
#define DIAMOND_DOGS_PLANET_GEN_EROSION_OPTIONS_HPP
#include "ErosionTypes.hpp"
#include <cstdint>
#include <span>

namespace planet::erosion
{
    enum class ParseOptionsResult : uint8_t
    {
        Invalid = 0,
        Success = 1,
        HelpRequested = 2,
        Error = 3,
    };

    [[nodiscard]] RunOptions DefaultOptions() noexcept;
    [[nodiscard]] ParseOptionsResult ParseOptions(std::span<char* const> arguments, RunOptions& out_options);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_OPTIONS_HPP
