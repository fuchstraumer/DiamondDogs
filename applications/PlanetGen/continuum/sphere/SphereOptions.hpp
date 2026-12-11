#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_OPTIONS_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_OPTIONS_HPP

#include "SphereTypes.hpp"
#include <span>

namespace continuum::sphere
{
    [[nodiscard]] RunOptions DefaultRunOptions();
    [[nodiscard]] bool ParseOptions(std::span<char* const> arguments, RunOptions& out_options);
}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_OPTIONS_HPP
