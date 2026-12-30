#include "ResultIndex.hpp"
#include "content/Key.hpp"
#include <cstdint>
#include <iterator>
#include <list>
#include <span>
#include <unordered_set>

namespace cc
{

using foundation::content::RecipeKey;

void ResultIndex::Add(const RecipeKey& key, uint64_t bytes)
{
    Remove(key);
    results.push_back(IndexedResult{ key, bytes });
    byKey.emplace(key, std::prev(results.end()));

    if (!IsNamed(key))
    {
        unnamedBytes += bytes;
    }
}

bool ResultIndex::Touch(const RecipeKey& key)
{
    const auto found = byKey.find(key);

    if (found == byKey.end())
    {
        return false;
    }

    results.splice(results.end(), results, found->second);

    return true;
}

void ResultIndex::Remove(const RecipeKey& key)
{
    const auto found = byKey.find(key);

    if (found == byKey.end())
    {
        return;
    }

    if (!IsNamed(key))
    {
        unnamedBytes -= found->second->Bytes;
    }

    results.erase(found->second);
    byKey.erase(found);
}

bool ResultIndex::Contains(const RecipeKey& key) const
{
    return byKey.contains(key);
}

void ResultIndex::SetNamed(std::span<const RecipeKey> keys)
{
    const auto bytesOf = [this](const RecipeKey& key)
    {
        const auto found = byKey.find(key);

        return found != byKey.end() ? found->second->Bytes : 0;
    };

    for (const RecipeKey& key : named)
    {
        unnamedBytes += bytesOf(key);
    }

    named = std::unordered_set<RecipeKey, KeyHasher>(keys.begin(), keys.end());

    for (const RecipeKey& key : named)
    {
        unnamedBytes -= bytesOf(key);
    }
}

bool ResultIndex::IsNamed(const RecipeKey& key) const
{
    return named.contains(key);
}

uint64_t ResultIndex::UnnamedBytes() const noexcept
{
    return unnamedBytes;
}

const std::list<IndexedResult>& ResultIndex::Results() const noexcept
{
    return results;
}

}
