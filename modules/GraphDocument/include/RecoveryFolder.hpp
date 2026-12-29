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

/** Work that a program left behind when it ended without a question, for example in a crash. */
struct LeftWork
{
    // The file in the recovery folder.
    std::filesystem::path File;
    // The file that the document belonged to. Empty if it was never saved.
    std::filesystem::path DocumentPath;
    std::string DocumentText;
    std::filesystem::file_time_type KeptAt;
};

/** Keeps a copy of a changed document in a folder of the user, until the document is saved. Each run of a program has a
 * file of its own there, so two windows do not disturb each other. Single-threaded. */
class RecoveryFolder
{
public:
    // The folder must exist. An empty path turns everything off.
    explicit RecoveryFolder(std::filesystem::path _folder);

    /** Keeps a changed document, at most once in an interval and not during a step, and deletes the copy of an unchanged
     * one. Call it once per frame with foundation::MonotonicNanoseconds(). Returns false if the copy could not be written;
     * a later call tries again. */
    [[nodiscard]] bool Tick(DocumentFile& file, const GraphDocument& document, int64_t now_nanoseconds);
    /** Keeps a changed document at once, also during a step. Call it when memory is low, and when the program must end. */
    [[nodiscard]] bool KeepNow(DocumentFile& file, const GraphDocument& document);
    /** Deletes the copy of this run. Call it when the author decided not to save. */
    void Forget();

    /** Returns the newest work of a run that has ended, or nothing. */
    [[nodiscard]] std::optional<LeftWork> FindLeftWork() const;
    void Delete(const LeftWork& work);

private:
    std::filesystem::path folder;
    // The file of this run.
    std::filesystem::path ownFile;
    std::optional<uint64_t> keptRevision;
    std::optional<int64_t> lastTry;
    bool hasOwnFile{ false };
};

}

#endif // !DIAMOND_DOGS_GRAPH_DOCUMENT_RECOVERY_FOLDER_HPP
