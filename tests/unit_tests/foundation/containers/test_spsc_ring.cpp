#include <gtest/gtest.h>

#include "containers/SpscRing.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <thread>

namespace containers
{

namespace
{
    // wider than one register store, so a slot that is read too early shows a torn value
    struct WideItem
    {
        uint64_t Sequence;
        uint64_t Inverse;
        uint64_t Mixed;
    };

    [[nodiscard]] WideItem MakeItem(uint64_t sequence) noexcept;
    [[nodiscard]] bool IsItem(const WideItem& item, uint64_t sequence) noexcept;
}

TEST(SpscRing, KeepsOrderAcrossTheWrap)
{
    SpscRing<int32_t, 8> ring;
    int32_t nextPush = 0;
    int32_t nextPop = 0;

    // three in and three out moves the start of the ring through every slot
    for (int32_t round = 0; round < 50; ++round)
    {
        for (int32_t i = 0; i < 3; ++i)
        {
            ASSERT_TRUE(ring.TryPush(nextPush++));
        }

        for (int32_t i = 0; i < 3; ++i)
        {
            ASSERT_EQ(ring.TryPop(), std::optional<int32_t>{ nextPop++ });
        }

        ASSERT_FALSE(ring.TryPop().has_value());
    }
}

TEST(SpscRing, RefusesWhenFullAndKeepsItsItems)
{
    SpscRing<int32_t, 4> ring;

    for (int32_t i = 0; i < 4; ++i)
    {
        EXPECT_TRUE(ring.TryPush(i));
    }

    EXPECT_FALSE(ring.TryPush(100));
    EXPECT_EQ(ring.TryPop(), std::optional<int32_t>{ 0 });
    EXPECT_TRUE(ring.TryPush(4));
    EXPECT_FALSE(ring.TryPush(101));

    for (int32_t i = 1; i < 5; ++i)
    {
        EXPECT_EQ(ring.TryPop(), std::optional<int32_t>{ i });
    }

    EXPECT_FALSE(ring.TryPop().has_value());
}

TEST(SpscRing, TwoThreadsPassEveryItemOnceAndInOrder)
{
    constexpr uint64_t k_ItemCount = 10'000'000u;
    // small, so that both the full and the empty case happen often
    const auto ring = std::make_unique<SpscRing<WideItem, 64>>();
    uint64_t refusedPushes = 0u;

    const auto produce = [&ring, &refusedPushes]()
    {
        for (uint64_t sequence = 0u; sequence < k_ItemCount; ++sequence)
        {
            while (!ring->TryPush(MakeItem(sequence)))
            {
                ++refusedPushes;
                std::this_thread::yield();
            }
        }
    };

    std::thread producer{ produce };
    uint64_t wrongItems = 0u;
    uint64_t emptyPops = 0u;

    for (uint64_t sequence = 0u; sequence < k_ItemCount;)
    {
        const std::optional<WideItem> item = ring->TryPop();

        if (!item.has_value())
        {
            ++emptyPops;
            std::this_thread::yield();
            continue;
        }

        wrongItems += IsItem(*item, sequence) ? 0u : 1u;
        ++sequence;
    }

    producer.join();
    EXPECT_EQ(wrongItems, 0u);
    EXPECT_FALSE(ring->TryPop().has_value());
    RecordProperty("RefusedPushes", std::to_string(refusedPushes));
    RecordProperty("EmptyPops", std::to_string(emptyPops));
    // a run that never met a full and an empty ring proves little
    EXPECT_GT(refusedPushes, 0u);
    EXPECT_GT(emptyPops, 0u);
}

namespace
{
    WideItem MakeItem(uint64_t sequence) noexcept
    {
        return WideItem{ .Sequence = sequence, .Inverse = ~sequence, .Mixed = sequence * 0x9E3779B97F4A7C15u };
    }

    bool IsItem(const WideItem& item, uint64_t sequence) noexcept
    {
        const WideItem expected = MakeItem(sequence);
        return item.Sequence == expected.Sequence && item.Inverse == expected.Inverse && item.Mixed == expected.Mixed;
    }
}

}
