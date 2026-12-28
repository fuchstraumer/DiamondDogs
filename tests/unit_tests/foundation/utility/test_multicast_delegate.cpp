#include <gtest/gtest.h>

#include "utility/MulticastDelegate.hpp"

#include <cstdint>
#include <vector>

namespace
{
    struct Recorder
    {
        std::vector<int32_t>* Order{ nullptr };
        int32_t Id{ 0 };
        int32_t LastValue{ 0 };

        void Record(int32_t value)
        {
            LastValue = value;
            Order->push_back(Id);
        }
    };

    int32_t g_FreeCallCount = 0;

    void FreeListener(int32_t value)
    {
        g_FreeCallCount += value;
    }
}

TEST(MulticastDelegateTest, DefaultConstructedIsEmptyAndSafeToBroadcast)
{
    const MulticastDelegate<void(int32_t)> multicast;

    EXPECT_TRUE(multicast.Empty());
    EXPECT_EQ(multicast.Size(), 0u);
    EXPECT_TRUE(multicast == nullptr);
    EXPECT_FALSE(multicast != nullptr);

    multicast(42);
}

TEST(MulticastDelegateTest, IgnoresEmptyDelegateWhenAdding)
{
    MulticastDelegate<void(int32_t)> multicast;
    const Delegate<void(int32_t)> emptyDelegate;

    multicast += emptyDelegate;

    EXPECT_TRUE(multicast.Empty());
    EXPECT_EQ(multicast.Size(), 0u);
}

TEST(MulticastDelegateTest, BroadcastsInRegistrationOrderWithArguments)
{
    g_FreeCallCount = 0;
    std::vector<int32_t> order;
    Recorder first{ .Order = &order, .Id = 1 };
    Recorder second{ .Order = &order, .Id = 2 };

    MulticastDelegate<void(int32_t)> multicast;
    multicast += Delegate<void(int32_t)>::Create<Recorder, &Recorder::Record>(&first);
    multicast += Delegate<void(int32_t)>::Create<&FreeListener>();
    multicast += Delegate<void(int32_t)>::Create<Recorder, &Recorder::Record>(&second);

    EXPECT_FALSE(multicast.Empty());
    EXPECT_EQ(multicast.Size(), 3u);
    EXPECT_FALSE(multicast == nullptr);
    EXPECT_TRUE(multicast != nullptr);

    multicast(7);

    ASSERT_EQ(order.size(), 2u);
    EXPECT_EQ(order[0], 1);
    EXPECT_EQ(order[1], 2);
    EXPECT_EQ(first.LastValue, 7);
    EXPECT_EQ(second.LastValue, 7);
    EXPECT_EQ(g_FreeCallCount, 7);
}

TEST(MulticastDelegateTest, ChainedAdditionAndRepeatedBroadcast)
{
    std::vector<int32_t> order;
    Recorder first{ .Order = &order, .Id = 10 };
    Recorder second{ .Order = &order, .Id = 20 };

    MulticastDelegate<void(int32_t)> multicast;
    (multicast += Delegate<void(int32_t)>::Create<Recorder, &Recorder::Record>(&first))
        += Delegate<void(int32_t)>::Create<Recorder, &Recorder::Record>(&second);

    EXPECT_EQ(multicast.Size(), 2u);

    multicast(3);
    multicast(9);

    ASSERT_EQ(order.size(), 4u);
    EXPECT_EQ(order[0], 10);
    EXPECT_EQ(order[1], 20);
    EXPECT_EQ(order[2], 10);
    EXPECT_EQ(order[3], 20);
    EXPECT_EQ(first.LastValue, 9);
    EXPECT_EQ(second.LastValue, 9);
}
