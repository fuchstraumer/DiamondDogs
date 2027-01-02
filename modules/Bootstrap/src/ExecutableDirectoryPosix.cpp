#include <filesystem>
#include <system_error>

namespace bootstrap::detail
{
    std::filesystem::path ExecutableDirectory()
    {
        std::error_code error;
        const std::filesystem::path executablePath = std::filesystem::read_symlink("/proc/self/exe", error);

        if (error)
        {
            return std::filesystem::path{};
        }

        return executablePath.parent_path();
    }
}
