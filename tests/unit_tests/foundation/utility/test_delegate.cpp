#include <gtest/gtest.h>

#include "utility/Delegate.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <unordered_set>

namespace
{
    int32_t Add(int32_t left, int32_t right);
    int32_t Multiply(int32_t left, int32_t right);

    struct Accumulator
    {
        int32_t Total{ 0 };

        int32_t AddToTotal(int32_t value)
        {
            Total += value;
            return Total;
        }

        int32_t SubtractFromTotal(int32_t value)
        {
            Total -= value;
            return Total;
        }

        int32_t SumWith(int32_t value) const
        {
            return Total + value;
        }
    };

    int32_t Add(int32_t left, int32_t right)
    {
        return left + right;
    }

    int32_t Multiply(int32_t left, int32_t right)
    {
        return left * right;
    }
}

TEST(DelegateTest, DefaultConstructedDelegateIsEmpty)
{
    const Delegate<int32_t(int32_t, int32_t)> delegate;

    EXPECT_TRUE(delegate.Empty());
    EXPECT_FALSE(static_cast<bool>(delegate));
    EXPECT_TRUE(!delegate);
    EXPECT_TRUE(delegate == nullptr);
    EXPECT_FALSE(delegate != nullptr);
}

TEST(DelegateTest, BindsAndInvokesFreeFunction)
{
    const Delegate<int32_t(int32_t, int32_t)> delegate =
        Delegate<int32_t(int32_t, int32_t)>::Create<&Add>();

    EXPECT_FALSE(delegate.Empty());
    EXPECT_TRUE(static_cast<bool>(delegate));
    EXPECT_FALSE(!delegate);
    EXPECT_FALSE(delegate == nullptr);
    EXPECT_TRUE(delegate != nullptr);
    EXPECT_EQ(delegate(3, 7), 10);
}

TEST(DelegateTest, BindsAndInvokesMutableMemberFunction)
{
    Accumulator accumulator{ .Total = 5 };
    const Delegate<int32_t(int32_t)> delegate =
        Delegate<int32_t(int32_t)>::Create<Accumulator, &Accumulator::AddToTotal>(&accumulator);

    EXPECT_EQ(delegate(4), 9);
    EXPECT_EQ(accumulator.Total, 9);
    EXPECT_EQ(delegate(6), 15);
    EXPECT_EQ(accumulator.Total, 15);
}

TEST(DelegateTest, BindsAndInvokesConstMemberFunction)
{
    const Accumulator accumulator{ .Total = 12 };
    const Delegate<int32_t(int32_t)> delegate =
        Delegate<int32_t(int32_t)>::Create<Accumulator, &Accumulator::SumWith>(&accumulator);

    EXPECT_EQ(delegate(8), 20);
    EXPECT_EQ(accumulator.Total, 12);
}

TEST(DelegateTest, CopyMoveRebindAndReset)
{
    using BinaryOp = Delegate<int32_t(int32_t, int32_t)>;

    BinaryOp original = BinaryOp::Create<&Add>();
    BinaryOp copied(original);
    EXPECT_EQ(copied, original);
    EXPECT_EQ(copied(4, 5), 9);

    BinaryOp moved(std::move(copied));
    EXPECT_EQ(moved, original);
    EXPECT_EQ(moved(4, 5), 9);

    original = BinaryOp::Create<&Multiply>();
    EXPECT_EQ(original(4, 5), 20);
    EXPECT_NE(original, moved);

    BinaryOp reassigned;
    reassigned = original;
    EXPECT_EQ(reassigned(6, 7), 42);

    reassigned = BinaryOp{};
    EXPECT_TRUE(reassigned.Empty());
}

TEST(DelegateTest, EqualityAndHashDistinguishTargetAndMethod)
{
    using UnaryOp = Delegate<int32_t(int32_t)>;

    Accumulator first{ .Total = 1 };
    Accumulator second{ .Total = 2 };

    const UnaryOp emptyA;
    const UnaryOp emptyB;
    const UnaryOp firstAddA = UnaryOp::Create<Accumulator, &Accumulator::AddToTotal>(&first);
    const UnaryOp firstAddB = UnaryOp::Create<Accumulator, &Accumulator::AddToTotal>(&first);
    const UnaryOp firstSub = UnaryOp::Create<Accumulator, &Accumulator::SubtractFromTotal>(&first);
    const UnaryOp secondAdd = UnaryOp::Create<Accumulator, &Accumulator::AddToTotal>(&second);

    EXPECT_EQ(emptyA, emptyB);
    EXPECT_EQ(firstAddA, firstAddB);
    EXPECT_NE(firstAddA, firstSub);
    EXPECT_NE(firstAddA, secondAdd);
    EXPECT_NE(firstAddA, emptyA);

    EXPECT_EQ(firstAddA.hash(), firstAddB.hash());
    EXPECT_EQ(std::hash<UnaryOp>{}(firstAddA), firstAddA.hash());

    std::unordered_set<UnaryOp> set;
    set.insert(firstAddA);
    set.insert(firstAddB);
    set.insert(firstSub);
    set.insert(secondAdd);
    set.insert(emptyA);

    EXPECT_EQ(set.size(), 4u);
    EXPECT_TRUE(set.contains(firstAddA));
    EXPECT_TRUE(set.contains(firstSub));
    EXPECT_TRUE(set.contains(secondAdd));
    EXPECT_TRUE(set.contains(emptyA));
}
