#pragma once
#ifndef DIAMOND_DOGS_VERITY_SESSION_JOURNAL_HPP
#define DIAMOND_DOGS_VERITY_SESSION_JOURNAL_HPP
#include "io/AppendFile.hpp"
#include "verity/Proposal.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityResult.hpp"
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace vy
{
struct JournalAssetImage
{
    AssetId Id{};
    std::string LogicalPath;
    std::string DiskPath;
    std::string CanonicalJson;
};

struct JournalPreState
{
    AssetId Id{};
    std::string DiskPath;
    bool Existed{ false };
    BlobDigest FileHash{};
};

struct JournalRecord
{
    Revision CommittedRevision{};
    ProposerId Proposer;
    std::string Description;
    std::vector<ProposalOp> Ops;
    bool HasPreState{ false };
    std::vector<JournalPreState> PreAssets;
    bool HasPostState{ false };
    std::vector<JournalAssetImage> PostAssets;
    std::vector<AssetId> DeletedAssets;
};

struct JournalResult
{
    VerityCode Code{ VerityCode::Invalid };
    std::string Message;

    [[nodiscard]] constexpr bool Succeeded() const noexcept
    {
        return Code == VerityCode::Success;
    }
};

struct JournalReplayResult
{
    VerityCode Code{ VerityCode::Invalid };
    std::vector<JournalRecord> Records;
    int32_t DiscardedTailLines{ 0 };
    std::vector<VerityDiagnostic> Diagnostics;

    [[nodiscard]] constexpr bool Succeeded() const noexcept
    {
        return Code == VerityCode::Success;
    }
};

/** @brief Append-only BLAKE3-verified JSON Lines journal of committed proposals. */
class SessionJournal
{
public:
    SessionJournal() noexcept = default;
    ~SessionJournal() noexcept;

    SessionJournal(const SessionJournal&) = delete;
    SessionJournal& operator=(const SessionJournal&) = delete;

    /** @brief Opens or creates `<journal_dir>/<session_name>.vyj` for appending. */
    [[nodiscard]] JournalResult Open(const std::filesystem::path& journal_dir, std::string_view session_name);

    /** @brief Closes the underlying journal file handle. Idempotent. */
    void Close() noexcept;

    /** @brief Returns true when a journal file is currently open. */
    [[nodiscard]] bool IsOpen() const noexcept;

    /** @brief Returns the path of the open journal file. */
    [[nodiscard]] const std::filesystem::path& FilePath() const noexcept;

    /** @brief Serializes a committed record, appends one line, and flushes it to disk. */
    [[nodiscard]] JournalResult Append(Revision rev,
                                       const ProposerId& proposer,
                                       std::string_view description,
                                       std::span<const ProposalOp> ops);

    /** @brief Serializes a committed record with post-commit asset images, appends one line, and flushes it to disk. */
    [[nodiscard]] JournalResult Append(Revision rev,
                                       const ProposerId& proposer,
                                       std::string_view description,
                                       std::span<const ProposalOp> ops,
                                       std::span<const JournalAssetImage> post_assets,
                                       std::span<const AssetId> deleted_assets);

    /** @brief Serializes a committed record with pre-commit and post-commit asset states, appends one line, and flushes it to disk. */
    [[nodiscard]] JournalResult Append(Revision rev,
                                       const ProposerId& proposer,
                                       std::string_view description,
                                       std::span<const ProposalOp> ops,
                                       std::span<const JournalPreState> pre_assets,
                                       std::span<const JournalAssetImage> post_assets,
                                       std::span<const AssetId> deleted_assets);

    /** @brief Truncates the open journal file to zero bytes and flushes it. */
    [[nodiscard]] JournalResult Truncate();

    /** @brief Replays all `*.vyj` files in `journal_dir` sorted lexicographically by filename. */
    [[nodiscard]] static JournalReplayResult ReadAll(const std::filesystem::path& journal_dir);

    /** @brief Removes all `*.vyj` files from `journal_dir`. */
    [[nodiscard]] static JournalResult ClearDirectory(const std::filesystem::path& journal_dir);

private:
    [[nodiscard]] JournalResult appendRecord(Revision rev,
                                             const ProposerId& proposer,
                                             std::string_view description,
                                             std::span<const ProposalOp> ops,
                                             bool has_pre_state,
                                             std::span<const JournalPreState> pre_assets,
                                             bool has_post_state,
                                             std::span<const JournalAssetImage> post_assets,
                                             std::span<const AssetId> deleted_assets);

    foundation::io::AppendFile file;
};
} // namespace vy

#endif // !DIAMOND_DOGS_VERITY_SESSION_JOURNAL_HPP
