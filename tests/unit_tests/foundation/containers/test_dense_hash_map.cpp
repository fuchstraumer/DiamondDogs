#include <gtest/gtest.h>

#include "LifetimeTracked.hpp"
#include "containers/DenseHashMap.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace containers
{

namespace
{
    struct ConstantHash
    {
        std::size_t operator()(int32_t key) const noexcept
        {
            (void)key;
            return 0x12345678u;
        }
    };

    struct TransparentStringHash
    {
        using is_transparent = void;

        std::size_t operator()(std::string_view key) const noexcept
        {
            return std::hash<std::string_view>{}(key);
        }

        std::size_t operator()(const std::string& key) const noexcept
        {
            return std::hash<std::string_view>{}(key);
        }
    };

    struct TransparentStringEqual
    {
        using is_transparent = void;

        bool operator()(std::string_view left, std::string_view right) const noexcept
        {
            return left == right;
        }
    };
}

TEST(DenseHashMapTest, EmptyStateAndClearAndRehashZero)
{
    foundation::DenseHashMap<int32_t, int32_t> map;

    EXPECT_TRUE(map.empty());
    EXPECT_EQ(map.size(), 0u);
    EXPECT_EQ(map.bucket_count(), 0u);
    EXPECT_FLOAT_EQ(map.load_factor(), 0.0f);
    EXPECT_FLOAT_EQ(map.max_load_factor(), 0.8f);
    EXPECT_EQ(map.begin(), map.end());
    EXPECT_EQ(map.find(1), map.end());
    EXPECT_FALSE(map.contains(1));
    EXPECT_EQ(map.count(1), 0u);
    EXPECT_EQ(map.erase(1), 0u);

    map.insert({ 1, 10 });
    const std::size_t bucketsAfterInsert = map.bucket_count();
    EXPECT_GE(bucketsAfterInsert, 8u);

    map.clear();
    EXPECT_TRUE(map.empty());
    EXPECT_EQ(map.size(), 0u);
    EXPECT_EQ(map.bucket_count(), bucketsAfterInsert);
    EXPECT_FALSE(map.contains(1));

    map.rehash(0);
    EXPECT_EQ(map.bucket_count(), 0u);

    map.insert({ 2, 20 });
    EXPECT_EQ(map.at(2), 20);
}

TEST(DenseHashMapTest, InsertEmplaceTryEmplaceInsertOrAssignAndSubscript)
{
    foundation::DenseHashMap<int32_t, std::string> map;

    const auto [insertedIt, wasInserted] = map.insert({ 1, "one" });
    EXPECT_TRUE(wasInserted);
    EXPECT_EQ(insertedIt->second, "one");

    const auto [dupIt, dupInserted] = map.insert({ 1, "ignored" });
    EXPECT_FALSE(dupInserted);
    EXPECT_EQ(dupIt->second, "one");

    const auto [emplaceNewIt, emplaceNew] = map.emplace(2, "two");
    EXPECT_TRUE(emplaceNew);
    EXPECT_EQ(emplaceNewIt->second, "two");

    const auto [emplaceDupIt, emplaceDup] = map.emplace(2, "ignored");
    EXPECT_FALSE(emplaceDup);
    EXPECT_EQ(emplaceDupIt->second, "two");

    std::string movedValue = "three-value";
    const auto [tryDupIt, tryDup] = map.try_emplace(2, std::move(movedValue));
    EXPECT_FALSE(tryDup);
    EXPECT_EQ(tryDupIt->second, "two");
    EXPECT_EQ(movedValue, "three-value");

    const auto [tryNewIt, tryNew] = map.try_emplace(3, std::move(movedValue));
    EXPECT_TRUE(tryNew);
    EXPECT_EQ(tryNewIt->second, "three-value");

    const auto [assignNewIt, assignNew] = map.insert_or_assign(4, "four");
    EXPECT_TRUE(assignNew);
    EXPECT_EQ(assignNewIt->second, "four");

    const auto [assignOldIt, assignOld] = map.insert_or_assign(4, "FOUR");
    EXPECT_FALSE(assignOld);
    EXPECT_EQ(assignOldIt->second, "FOUR");

    EXPECT_EQ(map[5], "");
    map[5] = "five";
    EXPECT_EQ(map.at(5), "five");
    EXPECT_EQ(std::as_const(map).at(5), "five");
    EXPECT_EQ(map.size(), 5u);
}

TEST(DenseHashMapTest, EraseRelocatesLastEntryAndHandlesHeavyChurn)
{
    foundation::DenseHashMap<int32_t, int32_t> map;

    for (int32_t key = 0; key < 6; ++key)
    {
        map.insert({ key, key * 10 });
    }

    auto second = map.find(1);
    ASSERT_NE(second, map.end());
    auto afterErase = map.erase(second);
    ASSERT_NE(afterErase, map.end());
    EXPECT_EQ(afterErase->first, 5);
    EXPECT_EQ(afterErase->second, 50);
    EXPECT_FALSE(map.contains(1));
    EXPECT_EQ(map.size(), 5u);

    const std::size_t removedCount = erase_if(
        map,
        [](const std::pair<int32_t, int32_t>& entry)
        {
            return (entry.first % 2) == 0;
        });
    EXPECT_EQ(removedCount, 3u);
    EXPECT_EQ(map.size(), 2u);
    EXPECT_TRUE(map.contains(3));
    EXPECT_TRUE(map.contains(5));

    foundation::DenseHashMap<int32_t, int32_t> churn;
    std::unordered_map<int32_t, int32_t> reference;

    for (int32_t round = 0; round < 5; ++round)
    {
        const int32_t base = round * 100;

        for (int32_t index = 0; index < 120; ++index)
        {
            churn.insert_or_assign(base + index, index);
            reference.insert_or_assign(base + index, index);
        }

        for (int32_t index = 0; index < 90; ++index)
        {
            const int32_t key = base + index;
            EXPECT_EQ(churn.erase(key), reference.erase(key));
        }

        EXPECT_EQ(churn.size(), reference.size());
    }

    for (const auto& [key, value] : reference)
    {
        const auto match = churn.find(key);
        ASSERT_NE(match, churn.end());
        EXPECT_EQ(match->second, value);
    }
}

TEST(DenseHashMapTest, RehashGrowthAndReserveMaintainLoadFactorAndEntries)
{
    foundation::DenseHashMap<int32_t, int32_t> map;
    constexpr int32_t k_EntryCount = 512;

    for (int32_t key = 0; key < k_EntryCount; ++key)
    {
        map.emplace(key, key * 3 + 1);
        ASSERT_LE(map.load_factor(), map.max_load_factor());
    }

    EXPECT_EQ(map.size(), static_cast<std::size_t>(k_EntryCount));

    for (int32_t key = 0; key < k_EntryCount; ++key)
    {
        ASSERT_TRUE(map.contains(key));
        EXPECT_EQ(map.at(key), key * 3 + 1);
    }

    std::vector<bool> seen(static_cast<std::size_t>(k_EntryCount), false);

    for (const auto& [key, value] : map)
    {
        ASSERT_GE(key, 0);
        ASSERT_LT(key, k_EntryCount);
        EXPECT_FALSE(seen[static_cast<std::size_t>(key)]);
        seen[static_cast<std::size_t>(key)] = true;
        EXPECT_EQ(value, key * 3 + 1);
    }

    map.reserve(2048);
    EXPECT_GE(map.bucket_count(), 2560u);
    EXPECT_EQ(map.size(), static_cast<std::size_t>(k_EntryCount));

    map.rehash(4096);
    EXPECT_EQ(map.bucket_count(), 4096u);
    EXPECT_EQ(map.at(k_EntryCount - 1), (k_EntryCount - 1) * 3 + 1);
}

TEST(DenseHashMapTest, MoveOnlyValuesAndLifetimeTrackingBalance)
{
    foundation::DenseHashMap<int32_t, std::unique_ptr<int32_t>> uniqueMap;
    uniqueMap.emplace(1, std::make_unique<int32_t>(11));
    uniqueMap.try_emplace(2, std::make_unique<int32_t>(22));
    uniqueMap.insert_or_assign(1, std::make_unique<int32_t>(111));

    ASSERT_TRUE(uniqueMap.contains(1));
    EXPECT_EQ(*uniqueMap.at(1), 111);
    EXPECT_EQ(*uniqueMap.at(2), 22);
    EXPECT_EQ(uniqueMap.erase(2), 1u);
    EXPECT_EQ(uniqueMap.size(), 1u);

    LifetimeTracked::ResetCounters();

    {
        foundation::DenseHashMap<int32_t, LifetimeTracked> tracked;

        for (int32_t key = 0; key < 64; ++key)
        {
            tracked.try_emplace(key, key);
            EXPECT_EQ(LifetimeTracked::Live, static_cast<int64_t>(tracked.size()));
            EXPECT_EQ(LifetimeTracked::Faults, 0);
        }

        tracked.emplace(10, 999);
        EXPECT_EQ(LifetimeTracked::Live, static_cast<int64_t>(tracked.size()));
        EXPECT_EQ(LifetimeTracked::Faults, 0);

        for (int32_t key = 0; key < 64; key += 2)
        {
            EXPECT_EQ(tracked.erase(key), 1u);
            EXPECT_EQ(LifetimeTracked::Live, static_cast<int64_t>(tracked.size()));
            EXPECT_EQ(LifetimeTracked::Faults, 0);
        }

        tracked.clear();
        EXPECT_EQ(LifetimeTracked::Live, 0);
        EXPECT_EQ(LifetimeTracked::Faults, 0);
    }

    EXPECT_EQ(LifetimeTracked::Live, 0);
    EXPECT_EQ(LifetimeTracked::Faults, 0);
}

TEST(DenseHashMapTest, CustomCollisionHasherAndTransparentLookup)
{
    foundation::DenseHashMap<int32_t, int32_t, ConstantHash> colliding;

    for (int32_t key = 0; key < 40; ++key)
    {
        colliding.insert({ key, key * 2 });
    }

    for (int32_t key = 0; key < 40; key += 3)
    {
        EXPECT_EQ(colliding.erase(key), 1u);
    }

    for (int32_t key = 0; key < 40; ++key)
    {
        if ((key % 3) == 0)
        {
            EXPECT_FALSE(colliding.contains(key));
        }
        else
        {
            ASSERT_TRUE(colliding.contains(key));
            EXPECT_EQ(colliding.at(key), key * 2);
        }
    }

    using StringMap = foundation::DenseHashMap<std::string, int32_t, TransparentStringHash, TransparentStringEqual>;
    StringMap strings;
    strings.emplace("alpha", 1);
    strings.emplace("beta", 2);

    const std::string_view alphaView = "alpha";
    EXPECT_TRUE(strings.contains(alphaView));
    EXPECT_EQ(strings.count(alphaView), 1u);
    EXPECT_EQ(strings.find(alphaView)->second, 1);
    EXPECT_EQ(strings.erase(alphaView), 1u);
    EXPECT_FALSE(strings.contains(alphaView));
}

TEST(DenseHashMapTest, CopyMoveSwapAndEquality)
{
    foundation::DenseHashMap<int32_t, int32_t> source
    {
        { 1, 10 },
        { 2, 20 },
        { 3, 30 },
    };

    foundation::DenseHashMap<int32_t, int32_t> copy(source);
    EXPECT_EQ(copy, source);

    copy.insert_or_assign(2, 200);
    EXPECT_NE(copy, source);
    EXPECT_EQ(source.at(2), 20);

    foundation::DenseHashMap<int32_t, int32_t> moved(std::move(source));
    EXPECT_EQ(moved.size(), 3u);
    EXPECT_TRUE(source.empty());
    EXPECT_EQ(source.bucket_count(), 0u);

    source.insert({ 9, 90 });
    EXPECT_EQ(source.at(9), 90);

    swap(source, moved);
    EXPECT_EQ(moved.size(), 1u);
    EXPECT_EQ(moved.at(9), 90);
    EXPECT_EQ(source.size(), 3u);
    EXPECT_EQ(source.at(3), 30);

    moved = copy;
    EXPECT_EQ(moved, copy);
}

}
