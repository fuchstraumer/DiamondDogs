#pragma once
#ifndef DIAMOND_DOGS_NOISE_LAB_FILE_BAR_HPP
#define DIAMOND_DOGS_NOISE_LAB_FILE_BAR_HPP
#include <cstdint>
#include <optional>
#include <string_view>

namespace noise_lab
{

enum class FileCommand : uint8_t;
struct Question;

/** Draws the name of the graph, a mark for unsaved changes, and the file buttons, into a window as high as the bar.
 * Returns the button that was pressed. */
[[nodiscard]] std::optional<FileCommand> DrawFileBar(std::string_view name, bool is_changed);

/** Returns the command of a shortcut that was pressed in this frame: Ctrl with N, O, S or Shift+S. */
[[nodiscard]] std::optional<FileCommand> PressedFileCommand();

/** Draws the question over the whole window. Returns the button that was pressed. */
[[nodiscard]] std::optional<int32_t> DrawQuestion(const Question& question);

}

#endif // !DIAMOND_DOGS_NOISE_LAB_FILE_BAR_HPP
