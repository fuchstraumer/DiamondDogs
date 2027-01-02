#include "process/ProcessIdentity.hpp"
#include <array>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <fcntl.h>
#include <string_view>
#include <unistd.h>

namespace
{
    constexpr size_t k_StatBufferBytes = 4096u;
    constexpr int32_t k_StartTimeFieldIndexAfterComm = 20; // field 22 (1-based) minus fields 1-2

    struct ProcStatInfo
    {
        char State{ '\0' };
        uint64_t StartTime{ 0u };
    };

    [[nodiscard]] bool ReadProcStat(const char* path, ProcStatInfo& out_info, int32_t& out_errno) noexcept;
} // namespace

namespace foundation::process
{
    ProcessIdentity CurrentProcess() noexcept
    {
        ProcStatInfo info{};
        int32_t errorCode = 0;

        if (!ReadProcStat("/proc/self/stat", info, errorCode))
        {
            return ProcessIdentity{ .Id = static_cast<uint32_t>(::getpid()), .StartTime = 0u };
        }

        return ProcessIdentity
        {
            .Id = static_cast<uint32_t>(::getpid()),
            .StartTime = info.StartTime,
        };
    }

    bool IsRunning(const ProcessIdentity& process) noexcept
    {
        if (process.Id == 0u || process.StartTime == 0u)
        {
            return false;
        }

        std::array<char, 64u> path{};
        std::snprintf(path.data(), path.size(), "/proc/%u/stat", process.Id);

        ProcStatInfo info{};
        int32_t errorCode = 0;

        if (!ReadProcStat(path.data(), info, errorCode))
        {
            return errorCode == EACCES || errorCode == EPERM;
        }

        if (info.State == 'Z' || info.State == 'X')
        {
            return false;
        }

        return info.StartTime == process.StartTime;
    }
}

namespace
{
    bool ReadProcStat(const char* path, ProcStatInfo& out_info, int32_t& out_errno) noexcept
    {
        const int fd = ::open(path, O_RDONLY | O_CLOEXEC);

        if (fd < 0)
        {
            out_errno = errno;
            return false;
        }

        std::array<char, k_StatBufferBytes> buffer{};
        size_t total = 0u;

        while (total < buffer.size())
        {
            const ssize_t readBytes = ::read(fd, buffer.data() + total, buffer.size() - total);

            if (readBytes <= 0)
            {
                break;
            }

            total += static_cast<size_t>(readBytes);
        }

        ::close(fd);

        if (total == 0u)
        {
            out_errno = EIO;
            return false;
        }

        const std::string_view text{ buffer.data(), total };
        const size_t commClose = text.rfind(')');

        if (commClose == std::string_view::npos || commClose + 2u >= text.size())
        {
            out_errno = EIO;
            return false;
        }

        size_t cursor = commClose + 2u;
        out_info.State = text[cursor];

        // Field 3 (state) is fieldIndex 1 after comm; advance to fieldIndex 20 (field 22: starttime).
        int32_t fieldIndex = 1;

        while (fieldIndex < k_StartTimeFieldIndexAfterComm)
        {
            const size_t nextSpace = text.find(' ', cursor);

            if (nextSpace == std::string_view::npos)
            {
                out_errno = EIO;
                return false;
            }

            cursor = nextSpace + 1u;
            ++fieldIndex;
        }

        const size_t tokenEnd = text.find(' ', cursor);
        const std::string_view startToken =
            (tokenEnd == std::string_view::npos) ? text.substr(cursor) : text.substr(cursor, tokenEnd - cursor);
        uint64_t startTime = 0u;
        const std::from_chars_result parsed =
            std::from_chars(startToken.data(), startToken.data() + startToken.size(), startTime);

        if (parsed.ec != std::errc{})
        {
            out_errno = EIO;
            return false;
        }

        out_info.StartTime = startTime;
        out_errno = 0;

        return true;
    }
} // namespace
