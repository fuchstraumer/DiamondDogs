#include "system/OsRandom.hpp"

#include <cstddef>
#include <cstdlib>
#include <limits>
#include <span>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>

namespace foundation::system
{

void FillRandomBytes(std::span<std::byte> out) noexcept
{
    size_t offset = 0;
    const size_t maxChunk = static_cast<size_t>(std::numeric_limits<ULONG>::max());

    while (offset < out.size())
    {
        const size_t remaining = out.size() - offset;
        const size_t chunk = remaining < maxChunk ? remaining : maxChunk;
        const NTSTATUS status = BCryptGenRandom(nullptr,
                                                reinterpret_cast<PUCHAR>(out.data() + offset),
                                                static_cast<ULONG>(chunk),
                                                BCRYPT_USE_SYSTEM_PREFERRED_RNG);

        if (status != 0)
        {
            std::abort();
        }

        offset += chunk;
    }
}

} // namespace foundation::system
