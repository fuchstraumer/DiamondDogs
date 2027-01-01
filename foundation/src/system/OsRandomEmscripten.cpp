#include "system/OsRandom.hpp"

#include <cstddef>
#include <cstdlib>
#include <span>

namespace foundation::system
{

void FillRandomBytes(std::span<std::byte> out) noexcept
{
    if (out.empty())
    {
        return;
    }

    ::arc4random_buf(out.data(), out.size());
}

} // namespace foundation::system
