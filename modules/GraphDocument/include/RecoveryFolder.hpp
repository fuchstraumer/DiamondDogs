#pragma once
#ifndef DIAMOND_DOGS_GRAPH_DOCUMENT_RECOVERY_FOLDER_HPP
#define DIAMOND_DOGS_GRAPH_DOCUMENT_RECOVERY_FOLDER_HPP
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace graphdoc
{

class DocumentFile;
class GraphDocument;

inline constexpr int64_t k_RecoveryIntervalNanoseconds{ 1'000'000'000 };

/** Unsaved graph recovered from a previous session that terminated without closing cleanly. */
struct LeftWork
{
    // Recovery file path on disk.
    std::filesystem::path File;
    // Original document path, or empty if the document was never saved.
    std::filesystem::path DocumentPath;
    std::string DocumentText;
    std::filesystem::file_time_type KeptAt;
};

/** Autosaves crash-recovery copies of unsaved documents in a user folder. Each process writes to its own file so
 * multiple instances do not interfere. Single-threaded. */
class RecoveryFolder
{
public:
    // The folder must exist. An empty path disables crash recovery.
    explicit RecoveryFolder(std::filesystem::path _folder);

    /** Writes a recovery copy at most once per interval (never mid-step), and removes the copy when the document is
     * clean. Call once per frame with foundation::MonotonicNanoseconds(). Returns false on write failure. */
    [[nodiscard]] bool Tick(DocumentFile& file, const GraphDocument& document, int64_t now_nanoseconds);
    /** Writes a recovery copy immediately, even mid-step. Call on memory pressure or abnormal exit. */
    [[nodiscard]] bool KeepNow(DocumentFile& file, const GraphDocument& document);
    /** Removes this process's recovery file (e.g., when changes are saved or discarded). */
    void Forget();

    /** Returns true if the most recent recovery write failed and unsaved changes remain unprotected. */
    [[nodiscard]] bool IsBroken() const noexcept;

    /** Returns the newest recovery file from an exited process, or nullopt if none exist. */
    [[nodiscard]] std::optional<LeftWork> FindLeftWork() const;
    void Delete(const LeftWork& work);

private:
    std::filesystem::path folder;
    // Recovery file for the current process.
    std::filesystem::path ownFile;
    std::optional<uint64_t> keptRevision;
    std::optional<int64_t> lastTry;
    bool hasOwnFile{ false };
    bool isBroken{ false };
};

}

#endif // !DIAMOND_DOGS_GRAPH_DOCUMENT_RECOVERY_FOLDER_HPP
