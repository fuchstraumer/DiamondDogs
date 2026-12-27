#include "MoveIntoPlace.hpp"
#include <filesystem>
#include <system_error>

namespace cc::detail
{

bool MoveIntoPlace(const std::filesystem::path& unfinished, const std::filesystem::path& target)
{
    std::error_code error;
    std::filesystem::rename(unfinished, target, error);

    if (error)
    {
        std::error_code ignored;
        std::filesystem::remove(unfinished, ignored);
    }

    return !error;
}

}
