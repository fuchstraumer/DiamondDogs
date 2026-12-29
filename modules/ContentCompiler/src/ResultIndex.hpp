#pragma once
#ifndef DIAMOND_DOGS_CC_RESULT_INDEX_HPP
#define DIAMOND_DOGS_CC_RESULT_INDEX_HPP
#include "content/Key.hpp"
#include <cstdint>
#include <list>
#include <span>
#include <unordered_map>
#include <unordered_set>

namespace cc
{

struct IndexedResult
{
    foundation::content::RecipeKey Key;
    uint64_t Bytes{ 0 };
};

/** In-memory LRU index of cached .ccresult files on disk so ArtifactStore avoids rescanning its folder per write.
 * foundation::LruCache enforces a fixed entry count and self-evicts; this tracks unnamed byte totals and pinned keys. */
class ResultIndex
{
public:
    /** Inserts a key as most-recently-used or updates its on-disk byte size. */
    void Add(const foundation::content::RecipeKey& key, uint64_t bytes);
    /** Promotes key to most-recently-used; returns false if absent. */
    bool Touch(const foundation::content::RecipeKey& key);
    void Remove(const foundation::content::RecipeKey& key);
    [[nodiscard]] bool Contains(const foundation::content::RecipeKey& key) const;

    /** Replaces the pinned-key set; keys may be registered before their result files exist. */
    void SetNamed(std::span<const foundation::content::RecipeKey> keys);
    [[nodiscard]] bool IsNamed(const foundation::content::RecipeKey& key) const;

    /** Total on-disk bytes across all unnamed entries. */
    [[nodiscard]] uint64_t UnnamedBytes() const noexcept;
    /** Entries ordered oldest-first; iterators remain valid across removals of other entries. */
    [[nodiscard]] const std::list<IndexedResult>& Results() const noexcept;

private:
    using KeyHasher = foundation::content::KeyHasher<foundation::content::RecipeTag>;

    std::list<IndexedResult> results;
    std::unordered_map<foundation::content::RecipeKey, std::list<IndexedResult>::iterator, KeyHasher> byKey;
    std::unordered_set<foundation::content::RecipeKey, KeyHasher> named;
    uint64_t unnamedBytes{ 0 };
};

}

#endif // !DIAMOND_DOGS_CC_RESULT_INDEX_HPP
