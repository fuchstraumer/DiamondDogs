#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_OPTIONS_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_OPTIONS_HPP

#include "SphereTypes.hpp"
#include "io/MappedFile.hpp"
#include <cstdint>
#include <span>

namespace continuum::sphere
{
    enum class ParseOptionsResult : uint8_t
    {
        Invalid = 0,
        Success = 1,
        HelpRequested = 2,
        Error = 3,
    };

    [[nodiscard]] RunOptions DefaultRunOptions();
    [[nodiscard]] foundation::io::MappedFile::StorageIntent StorageOfFiles(const RunOptions& options) noexcept;
    [[nodiscard]] ParseOptionsResult ParseOptions(std::span<char* const> arguments, RunOptions& out_options);
}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_OPTIONS_HPP
