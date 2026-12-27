#pragma once
#ifndef DIAMOND_DOGS_CC_OPEN_SOURCE_FILE_HPP
#define DIAMOND_DOGS_CC_OPEN_SOURCE_FILE_HPP
#include "SourceTable.hpp"
#include <filesystem>
#include <optional>

namespace cc::detail
{
    // Returns the bytes of a whole file, or nothing when the file is missing, empty or cannot be opened. One source
    // file per platform defines it: OpenSourceFileMapped.cpp maps the file, OpenSourceFileRead.cpp reads a copy.
    [[nodiscard]] std::optional<SourceBytes> OpenSourceFile(const std::filesystem::path& path);
}

#endif // !DIAMOND_DOGS_CC_OPEN_SOURCE_FILE_HPP
