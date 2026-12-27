#pragma once
#ifndef DIAMOND_DOGS_CC_MOVE_INTO_PLACE_HPP
#define DIAMOND_DOGS_CC_MOVE_INTO_PLACE_HPP
#include <filesystem>

namespace cc::detail
{

/** Renames unfinished to target, over an existing file. The target is always the old file or the whole new one. Deletes
 * unfinished on failure. */
[[nodiscard]] bool MoveIntoPlace(const std::filesystem::path& unfinished, const std::filesystem::path& target);

}

#endif // !DIAMOND_DOGS_CC_MOVE_INTO_PLACE_HPP
