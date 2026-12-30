#include "system/OsRandom.hpp"

#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <span>

#if defined(__linux__)
#include <sys/random.h>
#include <sys/types.h>
#endif

namespace foundation::system
{

void FillRandomBytes(std::span<std::byte> out) noexcept
{
    if (out.empty())
    {
        return;
    }

#if defined(__linux__)
    size_t offset = 0;

    while (offset < out.size())
    {
        const ssize_t readCount = ::getrandom(out.data() + offset, out.size() - offset, 0);

        if (readCount < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }

            std::abort();
        }

        offset += static_cast<size_t>(readCount);
    }
#else
    ::arc4random_buf(out.data(), out.size());
#endif
}

} // namespace foundation::system
