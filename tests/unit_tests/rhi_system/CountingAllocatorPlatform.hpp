#pragma once
#ifndef DIAMOND_DOGS_TEST_COUNTING_ALLOCATOR_PLATFORM_HPP
#define DIAMOND_DOGS_TEST_COUNTING_ALLOCATOR_PLATFORM_HPP
#include <cstddef>

namespace test_alloc::detail
{
    [[nodiscard]] void* AllocateAligned(std::size_t size, std::size_t alignment) noexcept;
    void FreeAligned(void* block) noexcept;
}

#endif // !DIAMOND_DOGS_TEST_COUNTING_ALLOCATOR_PLATFORM_HPP
