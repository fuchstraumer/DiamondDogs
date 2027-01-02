#include "CountingAllocatorPlatform.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdlib>

namespace test_alloc::detail
{
    void* AllocateAligned(std::size_t size, std::size_t alignment) noexcept
    {
        const std::size_t adjustedAlignment = std::max(alignment, sizeof(void*));
        void* block = nullptr;

        if (::posix_memalign(&block, adjustedAlignment, size) != 0)
        {
            return nullptr;
        }

        return block;
    }

    void FreeAligned(void* block) noexcept
    {
        std::free(block);
    }
}
