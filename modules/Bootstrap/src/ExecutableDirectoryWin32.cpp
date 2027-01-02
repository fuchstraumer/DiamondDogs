#include <array>
#include <filesystem>
#include <string_view>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

namespace bootstrap::detail
{
    std::filesystem::path ExecutableDirectory()
    {
        std::array<wchar_t, 32768> modulePath{};
        const DWORD length = GetModuleFileNameW(nullptr, modulePath.data(), static_cast<DWORD>(modulePath.size()));

        if (length == 0u)
        {
            return std::filesystem::path{};
        }

        const std::wstring_view path{ modulePath.data(), length };

        return std::filesystem::path{ path }.parent_path();
    }
}
