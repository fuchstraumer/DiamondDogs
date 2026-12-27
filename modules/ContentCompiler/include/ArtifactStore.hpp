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

enum class StoreError : uint8_t
{
    Invalid = 0,
    Success,
    // no file has this key, or it cannot be opened
    Missing,
    NotAResult,
    OtherVersion,
    Damaged,
    // the file has this key and was made from another recipe
    KeyCollision,
    CannotWrite,
    CannotDelete,
    InvalidName,
    // the name belongs to another result
    NameTaken,
};

[[nodiscard]] std::string_view ToString(StoreError error) noexcept;

template<typename T>
using StoreResult = std::expected<T, StoreError>;

inline constexpr uint64_t k_DefaultStoreBytes{ 64ull * 1024ull * 1024ull * 1024ull };

struct StoreOptions
{
    std::filesystem::path Folder;
    // Results that have no name are deleted above this, the ones that were not used for the longest time first. Named
    // results do not count.
    uint64_t MaxUnnamedBytes{ k_DefaultStoreBytes };
    // What made the results of this session: the card, the driver, the program. It is stored with each result for
    // people to read, and it is never compared.
    std::string Origin;
};

struct StoreCounts
{
    int32_t Hits{ 0 };
    int32_t Misses{ 0 };
    // a file with the right name that Load refused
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

// One finished recipe, for Write. Everything that it points to must live until Write returns.
struct StoreEntry
{
    foundation::content::RecipeKey Key;
    // RecipeTable::CanonicalBytes
    std::span<const std::byte> Recipe;
    // CpuBytes, in the order of the kind's outputs
    std::span<const Artifact* const> Outputs;
};

/** Finished results on disk: one file for each recipe, named by its key. The module README, section "The store on disk",
 * explains the file and the rules. Every member function except Write belongs to one thread. */
class ArtifactStore
{
public:
    /** Creates the folder, removes what a crashed write left, and deletes down to the limit. */
    [[nodiscard]] static std::expected<std::unique_ptr<ArtifactStore>, Diagnostic> Open(StoreOptions options);
    // an executor holds the address
    ArtifactStore(const ArtifactStore&) = delete;
    ArtifactStore& operator=(const ArtifactStore&) = delete;
    ArtifactStore(ArtifactStore&&) = delete;
    ArtifactStore& operator=(ArtifactStore&&) = delete;

    /** Returns the outputs of a recipe, mapped from its file. Checks everything but the contents of the outputs, which
     * Verify checks, because that reads the whole file. */
    [[nodiscard]] StoreResult<std::vector<Artifact>> Load(const foundation::content::RecipeKey& key,
                                                          std::span<const std::byte> recipe,
                                                          int32_t output_count);

    /** Writes one result, and returns after it is on the disk. Any thread, also for several results at once. Call
     * FinishWrite with the return value on the store's thread. */
    [[nodiscard]] StoreError Write(const StoreEntry& entry) const;
    /** Counts the write, keeps a failure for LastProblem, and deletes down to the limit. Never deletes `key`. */
    void FinishWrite(const foundation::content::RecipeKey& key, StoreError result);

    /** Reads a whole result and compares each output with the hash that was stored with it. */
    [[nodiscard]] StoreError Verify(const foundation::content::RecipeKey& key) const;

    /** Gives a stored result a name, so that it is never deleted. A name is letters, digits, spaces, '-' and '_'. */
    [[nodiscard]] StoreError AddName(std::string_view name, const foundation::content::RecipeKey& key);
    /** Removes the name only. The result can then be deleted like any other. */
    [[nodiscard]] StoreError RemoveName(std::string_view name);
    /** Returns every name in alphabetical order, or Damaged when one of them cannot be read. */
    [[nodiscard]] StoreResult<std::vector<StoredName>> Names() const;

    [[nodiscard]] const StoreCounts& Counts() const noexcept;
    /** Returns the last write or delete that went wrong. A result that cannot be stored is still shown. */
    [[nodiscard]] const std::optional<Diagnostic>& LastProblem() const noexcept;

private:
    explicit ArtifactStore(StoreOptions options);

    [[nodiscard]] std::filesystem::path entryPath(const foundation::content::RecipeKey& key) const;
    [[nodiscard]] std::filesystem::path namePath(std::string_view name) const;
    void removeUnfinishedFiles() const;
    void deleteOverLimit(const foundation::content::RecipeKey& newest);
    void reportProblem(std::string message);

    StoreOptions options;
    StoreCounts counts;
    std::optional<Diagnostic> lastProblem;
};

}

#endif // !DIAMOND_DOGS_CC_ARTIFACT_STORE_HPP
