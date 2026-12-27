#pragma once
#ifndef DIAMOND_DOGS_CC_OPEN_SOURCE_FILE_HPP
#define DIAMOND_DOGS_CC_OPEN_SOURCE_FILE_HPP
#include "SourceTable.hpp"
#include <filesystem>
#include <optional>

namespace cc::detail
{
    // Maps (OpenSourceFileMapped.cpp) or copies (OpenSourceFileRead.cpp) the whole file; nullopt if missing/empty.
    [[nodiscard]] std::optional<SourceBytes> OpenSourceFile(const std::filesystem::path& path);
}

#endif // !DIAMOND_DOGS_CC_OPEN_SOURCE_FILE_HPP
