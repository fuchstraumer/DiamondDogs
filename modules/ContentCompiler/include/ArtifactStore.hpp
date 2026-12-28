#pragma once
#ifndef DIAMOND_DOGS_CC_ARTIFACT_STORE_HPP
#define DIAMOND_DOGS_CC_ARTIFACT_STORE_HPP
#include "ContentDiagnostic.hpp"
#include "ExecutorTypes.hpp"
#include "content/Key.hpp"
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace cc
{

struct StoredFile;

enum class StoreError : uint8_t
{
    Invalid = 0,
    Success,
    Missing,
    NotAResult,
    OtherVersion,
    Damaged,
    KeyCollision,
    CannotWrite,
    CannotDelete,
    InvalidName,
    NameTaken,
    NotEnoughDiskSpace,
};

[[nodiscard]] std::string_view ToString(StoreError error) noexcept;

template<typename T>
using StoreResult = std::expected<T, StoreError>;

inline constexpr uint64_t k_DefaultStoreBytes{ 64ull * 1024ull * 1024ull * 1024ull };
inline constexpr uint64_t k_DefaultFreeDiskBytes{ 10ull * 1024ull * 1024ull * 1024ull };

struct StoreOptions
{
    std::filesystem::path Folder;
    // Unnamed entries above this limit are evicted LRU; named entries are pinned and excluded.
    uint64_t MaxUnnamedBytes{ k_DefaultStoreBytes };
    // A write must leave this much of the disk free for everything else.
    uint64_t MinFreeDiskBytes{ k_DefaultFreeDiskBytes };
    // Human-readable provenance metadata (GPU, driver, app); stored in the file but not hashed or compared.
    std::string Origin;
};

struct StoreCounts
{
    int32_t Hits{ 0 };
    int32_t Misses{ 0 };
    int32_t Rejected{ 0 };
    int32_t Writes{ 0 };
    int32_t WriteFailures{ 0 };
    int32_t Deleted{ 0 };
};

struct StoredName
{
    std::string Name;
    foundation::content::RecipeKey Key;
};

// Referenced spans and artifacts must remain valid until Write() returns.
struct StoreEntry
{
    foundation::content::RecipeKey Key;
    std::span<const std::byte> Recipe;
    std::span<const Artifact* const> Outputs;
};

/** Persistent disk cache storing one <key>.ccresult file per recipe. All methods except Write() run on the owner
 * thread. */
class ArtifactStore
{
public:
    /** Opens or creates the cache directory, removes orphaned .part files, and trims unnamed entries to budget. */
    [[nodiscard]] static std::expected<std::unique_ptr<ArtifactStore>, Diagnostic> Open(StoreOptions options);
    // Executor retains a non-owning pointer to the store.
    ArtifactStore(const ArtifactStore&) = delete;
    ArtifactStore& operator=(const ArtifactStore&) = delete;
    ArtifactStore(ArtifactStore&&) = delete;
    ArtifactStore& operator=(ArtifactStore&&) = delete;

    /** Maps outputs from disk after verifying the header hash and recipe bytes; skips payload hashing (use Verify()). */
    [[nodiscard]] StoreResult<std::vector<Artifact>> Load(const foundation::content::RecipeKey& key,
                                                          std::span<const std::byte> recipe,
                                                          int32_t output_count);

    /** Checks that the disk has room for the entry above MinFreeDiskBytes. Deletes the oldest unnamed results if that
     * is enough to make the room, and otherwise deletes nothing and returns NotEnoughDiskSpace. */
    [[nodiscard]] StoreError MakeRoomFor(const StoreEntry& entry);
    /** Does the same for a disk with this much free space. */
    [[nodiscard]] StoreError MakeRoomFor(const StoreEntry& entry, uint64_t available_bytes);
    /** Writes an entry atomically to disk. Thread-safe; call FinishWrite() on the owner thread with the result. */
    [[nodiscard]] StoreError Write(const StoreEntry& entry) const;
    /** Records write metrics and last error, then trims unnamed entries without evicting key. */
    void FinishWrite(const foundation::content::RecipeKey& key, StoreError result);

    /** Reads the entire .ccresult file and verifies each output payload against its stored hash. */
    [[nodiscard]] StoreError Verify(const foundation::content::RecipeKey& key) const;

    /** Pins a stored result under an ASCII name (letters, digits, spaces, '-', '_') to exempt it from eviction. */
    [[nodiscard]] StoreError AddName(std::string_view name, const foundation::content::RecipeKey& key);
    /** Removes a pin name without deleting the underlying result file. */
    [[nodiscard]] StoreError RemoveName(std::string_view name);
    /** Lists all pinned names in alphabetical order, or returns Damaged if any name file cannot be read. */
    [[nodiscard]] StoreResult<std::vector<StoredName>> Names() const;

    [[nodiscard]] const StoreCounts& Counts() const noexcept;
    /** Returns the most recent write or delete failure; failed writes do not invalidate the in-memory result. */
    [[nodiscard]] const std::optional<Diagnostic>& LastProblem() const noexcept;

private:
    explicit ArtifactStore(StoreOptions options);

    [[nodiscard]] std::filesystem::path entryPath(const foundation::content::RecipeKey& key) const;
    [[nodiscard]] std::filesystem::path namePath(std::string_view name) const;
    void removeUnfinishedFiles() const;
    void deleteOverLimit(const foundation::content::RecipeKey& newest);
    // Oldest first. Reports a problem and returns nothing if a name file cannot be read.
    [[nodiscard]] std::optional<std::vector<StoredFile>> listUnnamed();
    // Returns the number of bytes that it freed, which can be fewer.
    uint64_t deleteOldest(std::span<const StoredFile> files, uint64_t bytes_to_free,
                          const foundation::content::RecipeKey& kept);
    void reportProblem(std::string message);

    StoreOptions options;
    StoreCounts counts;
    std::optional<Diagnostic> lastProblem;
};

}

#endif // !DIAMOND_DOGS_CC_ARTIFACT_STORE_HPP
