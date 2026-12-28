#pragma once
#ifndef DIAMOND_DOGS_CC_GRAPH_AUTOSAVE_HPP
#define DIAMOND_DOGS_CC_GRAPH_AUTOSAVE_HPP
#include "ContentDiagnostic.hpp"
#include <cstdint>
#include <filesystem>
#include <optional>
#include <vector>

namespace cc
{

struct GraphFile;

inline constexpr int64_t k_DefaultAutosaveNanoseconds{ 1'000'000'000 };

/** Writes the graph as JSON and flushes it to the disk. The file at this path is always the old one or the whole new
 * one, also after a crash. Empty return means success. Source files are stored as relative paths, so the file belongs in
 * the folder that the graph was read from. */
[[nodiscard]] std::vector<Diagnostic> SaveGraphFile(const std::filesystem::path& path, const GraphFile& file);

/** Saves a graph soon after each edit, and at most once in an interval, so that a slider does not write on each frame.
 * Single-threaded. */
class GraphAutosave
{
public:
    GraphAutosave(std::filesystem::path path, int64_t interval_nanoseconds);

    /** Call this after each edit. */
    void MarkChanged() noexcept;
    /** Saves a changed graph if the interval since the last try has passed. Call it once per frame with
     * foundation::MonotonicNanoseconds(). After a failed save the graph stays changed, and a later call tries again. */
    [[nodiscard]] std::vector<Diagnostic> Tick(const GraphFile& file, int64_t now_nanoseconds);
    /** Saves a changed graph at once. Call it before the app exits, and when CheckMemory() reports pressure. */
    [[nodiscard]] std::vector<Diagnostic> SaveNow(const GraphFile& file);

    [[nodiscard]] bool HasUnsavedChanges() const noexcept;

private:
    std::filesystem::path path;
    int64_t interval{ 0 };
    std::optional<int64_t> lastTry;
    bool isChanged{ false };
};

}

#endif // !DIAMOND_DOGS_CC_GRAPH_AUTOSAVE_HPP
