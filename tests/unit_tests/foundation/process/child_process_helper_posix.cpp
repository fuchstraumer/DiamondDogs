// POSIX helper executable started by test_child_process_posix.cpp.
#include "process/ChildProcess.hpp"
#include "process/CrashReport.hpp"
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <expected>
#include <filesystem>
#include <fstream>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

namespace
{
    constexpr int32_t k_UsageExitCode = 100;
    constexpr int32_t k_StartFailedExitCode = 101;
    constexpr int32_t k_AllocationRefusedExitCode = 102;
    constexpr size_t k_BlockBytes = size_t{ 1u } << 20u;
    constexpr size_t k_ChunkBytes = 64u * 1024u;
    constexpr int32_t k_ParentSleepSeconds = 60;
    constexpr const char* k_BeforeCrashText = "written before the crash";
    constexpr const char* k_ThrowText = "thrown and never caught";

    __attribute__((noinline)) void WriteThroughNull() noexcept
    {
        volatile int* target = nullptr;
        *target = 1;
    }

    [[nodiscard]] bool WriteAll(int fd, std::span<const char> bytes) noexcept;
    [[nodiscard]] int32_t Echo() noexcept;
    [[nodiscard]] int32_t ParseCount(std::string_view text) noexcept;
    [[nodiscard]] int32_t WriteStderrThenEcho(int32_t byte_count) noexcept;
    [[nodiscard]] int32_t WriteArguments(std::span<char*> arguments) noexcept;
    [[nodiscard]] int32_t WriteWorkingDirectory() noexcept;
    [[nodiscard]] int32_t StartGrandchildAndSleep(const char* pid_file, const char* own_path);
    [[nodiscard]] int32_t Allocate(int32_t megabytes) noexcept;
} // namespace

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        return k_UsageExitCode;
    }

    const std::string_view mode{ argv[1] };

    if (mode == "echo")
    {
        return Echo();
    }

    if (mode == "exit" && argc == 3)
    {
        return ParseCount(argv[2]);
    }

    if (mode == "stderr-then-echo" && argc == 3)
    {
        return WriteStderrThenEcho(ParseCount(argv[2]));
    }

    if (mode == "args")
    {
        return WriteArguments(std::span{ argv + 2, static_cast<size_t>(argc - 2) });
    }

    if (mode == "cwd")
    {
        return WriteWorkingDirectory();
    }

    if (mode == "sleep" && argc == 3)
    {
        ::sleep(static_cast<unsigned int>(ParseCount(argv[2])));
        return 0;
    }

    if (mode == "parent" && argc == 3)
    {
        return StartGrandchildAndSleep(argv[2], argv[0]);
    }

    if (mode == "allocate" && argc == 3)
    {
        return Allocate(ParseCount(argv[2]));
    }

    if (mode == "crash")
    {
        foundation::process::InstallCrashReport();
        std::printf("%s\n", k_BeforeCrashText);
        WriteThroughNull();
        return 0;
    }

    if (mode == "throw")
    {
        foundation::process::InstallCrashReport();
        throw std::runtime_error(k_ThrowText);
    }

    return k_UsageExitCode;
}

namespace
{
    bool WriteAll(int fd, std::span<const char> bytes) noexcept
    {
        size_t written = 0u;

        while (written < bytes.size())
        {
            const ssize_t accepted = ::write(fd, bytes.data() + written, bytes.size() - written);

            if (accepted < 0)
            {
                if (errno == EINTR)
                {
                    continue;
                }

                return false;
            }

            if (accepted == 0)
            {
                return false;
            }

            written += static_cast<size_t>(accepted);
        }

        return true;
    }

    int32_t Echo() noexcept
    {
        std::vector<char> chunk(k_ChunkBytes);

        while (true)
        {
            const ssize_t count = ::read(STDIN_FILENO, chunk.data(), chunk.size());

            if (count < 0)
            {
                if (errno == EINTR)
                {
                    continue;
                }

                break;
            }

            if (count == 0)
            {
                break;
            }

            if (!WriteAll(STDOUT_FILENO, std::span{ chunk.data(), static_cast<size_t>(count) }))
            {
                return 1;
            }
        }

        return 0;
    }

    int32_t ParseCount(std::string_view text) noexcept
    {
        int32_t value = 0;
        std::from_chars(text.data(), text.data() + text.size(), value);

        return value;
    }

    int32_t WriteStderrThenEcho(int32_t byte_count) noexcept
    {
        const std::vector<char> bytes(static_cast<size_t>(byte_count), 'e');

        if (!WriteAll(STDERR_FILENO, bytes))
        {
            return 1;
        }

        return Echo();
    }

    int32_t WriteArguments(std::span<char*> arguments) noexcept
    {
        std::string output;

        for (const char* argument : arguments)
        {
            output += argument;
            output += '\0';
        }

        return WriteAll(STDOUT_FILENO, output) ? 0 : 1;
    }

    int32_t WriteWorkingDirectory() noexcept
    {
        const std::string directory = std::filesystem::current_path().string();
        return WriteAll(STDOUT_FILENO, directory) ? 0 : 1;
    }

    int32_t StartGrandchildAndSleep(const char* pid_file, const char* own_path)
    {
        using foundation::process::ChildProcess;
        using foundation::process::ChildProcessDescription;
        using foundation::process::OutputMode;
        using foundation::process::StdinMode;

        const ChildProcessDescription description
        {
            .Program = std::filesystem::path{ own_path },
            .Arguments = { "sleep", std::to_string(k_ParentSleepSeconds) },
            .WorkingDirectory = {},
            .Stdin = StdinMode::Empty,
            .Stdout = OutputMode::Discard,
            .Stderr = OutputMode::Discard,
        };

        std::expected<ChildProcess, foundation::process::ProcessResult> grandchild = ChildProcess::Start(description);

        if (!grandchild)
        {
            return k_StartFailedExitCode;
        }

        const std::filesystem::path finalPath{ pid_file };
        const std::filesystem::path partialPath = std::filesystem::path{ finalPath }.concat(".partial");

        {
            std::ofstream file{ partialPath, std::ios::binary };
            file << grandchild->ProcessId();
        }

        std::filesystem::rename(partialPath, finalPath);
        ::sleep(static_cast<unsigned int>(k_ParentSleepSeconds));

        return 0;
    }

    int32_t Allocate(int32_t megabytes) noexcept
    {
        for (int32_t block = 0; block < megabytes; ++block)
        {
            void* mem = ::mmap(
                nullptr,
                k_BlockBytes,
                PROT_READ | PROT_WRITE,
                MAP_PRIVATE | MAP_ANONYMOUS,
                -1,
                0);

            if (mem == MAP_FAILED)
            {
                return k_AllocationRefusedExitCode;
            }

            // Touch each page so ru_maxrss reflects allocated memory.
            std::memset(mem, 1, k_BlockBytes);
        }

        return 0;
    }
} // namespace
