#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include "process/ProcessIdentity.hpp"
#include <cstdint>

namespace
{
    // Returns 0 if the process has no times that we can read.
    [[nodiscard]] uint64_t StartTimeOf(HANDLE process) noexcept;
}

namespace foundation::process
{
    ProcessIdentity CurrentProcess() noexcept
    {
        return ProcessIdentity{ .Id = GetCurrentProcessId(), .StartTime = StartTimeOf(GetCurrentProcess()) };
    }

    bool IsRunning(const ProcessIdentity& process) noexcept
    {
        if (process.Id == 0u || process.StartTime == 0u)
        {
            return false;
        }

        const HANDLE handle = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process.Id);

        if (handle == nullptr)
        {
            return GetLastError() == ERROR_ACCESS_DENIED;
        }

        // An ended process keeps its PID while any handle to it remains open.
        const bool hasEnded = WaitForSingleObject(handle, 0u) == WAIT_OBJECT_0;
        const bool isSameRun = StartTimeOf(handle) == process.StartTime;
        CloseHandle(handle);

        return !hasEnded && isSameRun;
    }
}

namespace
{
    uint64_t StartTimeOf(HANDLE process) noexcept
    {
        FILETIME created{};
        FILETIME exited{};
        FILETIME kernel{};
        FILETIME user{};

        if (GetProcessTimes(process, &created, &exited, &kernel, &user) == FALSE)
        {
            return 0u;
        }

        return (uint64_t{ created.dwHighDateTime } << 32u) | created.dwLowDateTime;
    }
}
