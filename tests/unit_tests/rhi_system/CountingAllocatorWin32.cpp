#include "CountingAllocatorPlatform.hpp"
#include <cstddef>
#include <malloc.h>

namespace test_alloc::detail
{
    void* AllocateAligned(std::size_t size, std::size_t alignment) noexcept
    {
        return _aligned_malloc(size, alignment);
    }

    void FreeAligned(void* block) noexcept
    {
        _aligned_free(block);
    }
}
