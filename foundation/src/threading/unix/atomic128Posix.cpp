#include "threading/atomic128.hpp"
#include <atomic>
#include <bit>
#include <cstdint>
#include <type_traits>
#include <utility>

namespace
{
    __extension__ using U128 = unsigned __int128;
    using AliasU128 [[gnu::may_alias]] = U128;
    static_assert(sizeof(CasData128) == sizeof(U128));
    static_assert(alignof(CasData128) == 16u);
    static_assert(std::is_trivially_copyable_v<CasData128>);

    [[nodiscard]] bool CompareExchange16B(CasData128& target, CasData128& expected, CasData128 desired) noexcept;
} // namespace

atomic128::atomic128(atomic128&& other) noexcept :
    data{ std::move(other.data) }
{
}

atomic128& atomic128::operator=(atomic128&& other) noexcept
{
    if (this != &other)
    {
        data = std::move(other.data);
    }

    return *this;
}

CasData128 atomic128::load() const noexcept
{
    return load(std::memory_order_seq_cst);
}

CasData128 atomic128::load(const std::memory_order order) const noexcept
{
    (void)order;
    CasData128 expected{ 0u, 0u };
    const CasData128 desired{ 0u, 0u };

    // On failure (and on match, since desired == expected), expected contains the current 128-bit value.
    (void)CompareExchange16B(data, expected, desired);

    return expected;
}

CasData128 atomic128::exchange(const CasData128 value, const std::memory_order order) noexcept
{
    CasData128 result{ value };

    while (!compare_exchange_strong(result, value, order))
    {
    }

    return result;
}

CasData128 atomic128::exchange(const CasData128 value) noexcept
{
    return exchange(value, std::memory_order_seq_cst);
}

bool atomic128::compare_exchange_strong(CasData128& expected,
                                        CasData128 desired,
                                        const std::memory_order order) noexcept
{
    (void)order;
    CasData128 expectedTemp{ expected };
    const bool succeeded = CompareExchange16B(data, expectedTemp, desired);

    if (!succeeded)
    {
        expected = expectedTemp;
    }

    return succeeded;
}

bool atomic128::compare_exchange_weak(CasData128& expected, CasData128 desired) noexcept
{
    return compare_exchange_strong(expected, desired);
}

void atomic128::store(const CasData128 value) noexcept
{
    (void)exchange(value, std::memory_order_seq_cst);
}

void atomic128::store(const CasData128 value, const std::memory_order order) noexcept
{
    (void)exchange(value, order);
}

namespace
{
    bool CompareExchange16B(CasData128& target, CasData128& expected, CasData128 desired) noexcept
    {
        // GCC/libstdc++ routes 16-byte std::atomic and __atomic_* through libatomic even with -mcx16,
        // whereas __sync_val_compare_and_swap on 128-bit integers emits lock cmpxchg16b directly.
        const U128 expectedBits = std::bit_cast<U128>(expected);
        const U128 desiredBits = std::bit_cast<U128>(desired);
        const U128 previousBits = __sync_val_compare_and_swap(
            reinterpret_cast<AliasU128*>(&target), expectedBits, desiredBits);

        if (previousBits == expectedBits)
        {
            return true;
        }

        expected = std::bit_cast<CasData128>(previousBits);
        return false;
    }
} // namespace
