#include "system/MemoryInfo.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <fcntl.h>
#include <optional>
#include <string_view>
#include <unistd.h>

namespace
{
    constexpr uint64_t k_BytesPerKibibyte = 1024u;
    constexpr size_t k_ProcReadBufferBytes = 16384u;

    [[nodiscard]] bool ReadProcFile(const char* path, std::array<char, k_ProcReadBufferBytes>& buffer, size_t& out_length) noexcept;
    [[nodiscard]] std::optional<uint64_t> ParseProcKibValue(std::string_view text, std::string_view key) noexcept;
} // namespace

namespace foundation::system
{

std::optional<SystemMemory> QuerySystemMemory() noexcept
{
    std::array<char, k_ProcReadBufferBytes> buffer{};
    size_t length = 0u;

    if (!ReadProcFile("/proc/meminfo", buffer, length))
    {
        return std::nullopt;
    }

    const std::string_view text{ buffer.data(), length };
    const std::optional<uint64_t> memTotal = ParseProcKibValue(text, "MemTotal:");
    const std::optional<uint64_t> memAvailable = ParseProcKibValue(text, "MemAvailable:");

    if (!memTotal.has_value() || !memAvailable.has_value())
    {
        return std::nullopt;
    }

    const uint64_t swapTotal = ParseProcKibValue(text, "SwapTotal:").value_or(0u);
    const uint64_t swapFree = ParseProcKibValue(text, "SwapFree:").value_or(0u);
    const uint64_t commitLimit = *memTotal + swapTotal;
    const uint64_t availableCommit = std::min(*memAvailable + swapFree, commitLimit);

    return SystemMemory
    {
        .TotalRamBytes = *memTotal,
        .AvailableRamBytes = *memAvailable,
        .CommitLimitBytes = commitLimit,
        .AvailableCommitBytes = availableCommit,
    };
}

std::optional<ProcessMemory> QueryProcessMemory() noexcept
{
    std::array<char, k_ProcReadBufferBytes> buffer{};
    size_t length = 0u;

    if (!ReadProcFile("/proc/self/status", buffer, length))
    {
        return std::nullopt;
    }

    const std::string_view text{ buffer.data(), length };
    const std::optional<uint64_t> resident = ParseProcKibValue(text, "VmRSS:");
    const std::optional<uint64_t> committed = ParseProcKibValue(text, "VmSize:");
    const std::optional<uint64_t> peakCommitted = ParseProcKibValue(text, "VmPeak:");

    if (!resident.has_value() || !committed.has_value() || !peakCommitted.has_value())
    {
        return std::nullopt;
    }

    return ProcessMemory
    {
        .ResidentBytes = *resident,
        .CommittedBytes = *committed,
        .PeakCommittedBytes = *peakCommitted,
    };
}

}

namespace
{
    bool ReadProcFile(const char* path, std::array<char, k_ProcReadBufferBytes>& buffer, size_t& out_length) noexcept
    {
        const int fd = ::open(path, O_RDONLY | O_CLOEXEC);

        if (fd < 0)
        {
            return false;
        }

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
        out_length = total;

        return total > 0u;
    }

    std::optional<uint64_t> ParseProcKibValue(std::string_view text, std::string_view key) noexcept
    {
        size_t lineStart = 0u;

        while (lineStart < text.size())
        {
            const size_t lineEnd = text.find('\n', lineStart);
            const std::string_view line =
                (lineEnd == std::string_view::npos) ? text.substr(lineStart) : text.substr(lineStart, lineEnd - lineStart);

            if (line.starts_with(key))
            {
                size_t pos = key.size();

                while (pos < line.size() && (line[pos] == ' ' || line[pos] == '\t'))
                {
                    ++pos;
                }

                uint64_t kibValue = 0u;
                const char* begin = line.data() + pos;
                const char* end = line.data() + line.size();
                const std::from_chars_result parsed = std::from_chars(begin, end, kibValue);

                if (parsed.ec != std::errc{})
                {
                    return std::nullopt;
                }

                return kibValue * k_BytesPerKibibyte;
            }

            if (lineEnd == std::string_view::npos)
            {
                break;
            }

            lineStart = lineEnd + 1u;
        }

        return std::nullopt;
    }
} // namespace
