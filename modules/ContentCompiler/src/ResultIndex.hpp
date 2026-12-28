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

/** The results that a store has on the disk, in the order of their last use, so that the store need not list its folder
 * after each write. foundation's LruCache has a fixed count of entries and evicts by itself. This has a sum of bytes, and
 * results with a name that must stay. */
class ResultIndex
{
public:
    /** Adds a result as the one that was used last, or replaces its size. */
    void Add(const foundation::content::RecipeKey& key, uint64_t bytes);
    /** Makes a result the one that was used last. Returns false if it is not in the index. */
    bool Touch(const foundation::content::RecipeKey& key);
    void Remove(const foundation::content::RecipeKey& key);
    [[nodiscard]] bool Contains(const foundation::content::RecipeKey& key) const;

    /** Replaces the keys that have a name. A key can be here before its result is. */
    void SetNamed(std::span<const foundation::content::RecipeKey> keys);
    [[nodiscard]] bool IsNamed(const foundation::content::RecipeKey& key) const;

    /** The sum over the results without a name. */
    [[nodiscard]] uint64_t UnnamedBytes() const noexcept;
    /** Oldest use first. An iterator stays valid when another result is removed. */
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
