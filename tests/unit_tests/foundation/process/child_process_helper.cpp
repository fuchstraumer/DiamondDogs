// The child that test_child_process.cpp starts. Its first argument selects a mode:
//   echo                    copies stdin to stdout until end of file
//   exit <code>             exits with <code>
//   stderr-then-echo <n>    writes <n> bytes to stderr, then runs echo
//   args <a>...             writes each argument to stdout, each one followed by a zero byte
//   cwd                     writes its working directory to stdout
//   sleep <seconds>         sleeps, then exits 0
//   parent <pid file>       starts "sleep 60" as its own child, writes that child's process id to <pid file>, then
//                           sleeps 60 seconds
//   allocate <megabytes>    allocates that much memory in small blocks, then exits 0, or 102 if a block was refused
//   allocate-both <megabytes>  runs allocate, then starts "allocate <megabytes>" as its own child while it keeps its
//                           memory, and exits with that child's exit code
//   crash                   installs the crash report, writes a line to stdout through the C runtime (no flush), then
//                           writes through a null pointer
//   throw                   installs the crash report, then throws a std::runtime_error that nothing catches
// It reads and writes the raw standard handles, so that the C runtime does not translate line ends.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include "process/ChildProcess.hpp"
#include "process/CrashReport.hpp"
#include <array>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <expected>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    constexpr int32_t k_UsageExitCode = 100;
    constexpr int32_t k_StartFailedExitCode = 101;
    constexpr int32_t k_AllocationRefusedExitCode = 102;
    constexpr size_t k_BlockBytes = size_t{ 1 } << 20;
    constexpr DWORD k_ChunkBytes = 64u * 1024u;
    constexpr int32_t k_ParentSleepSeconds = 60;
    constexpr const char* k_BeforeCrashText = "written before the crash";
    constexpr const char* k_ThrowText = "thrown and never caught";

    // noinline, so that the report's stack shows this frame by name
    __declspec(noinline) void WriteThroughNull() noexcept
    {
        volatile int* target = nullptr;
        *target = 1;
    }

    [[nodiscard]] bool WriteAll(HANDLE handle, std::span<const char> bytes) noexcept;
    [[nodiscard]] int32_t Echo() noexcept;
    [[nodiscard]] int32_t ParseCount(std::string_view text) noexcept;
    [[nodiscard]] int32_t WriteStderrThenEcho(int32_t byte_count) noexcept;
    [[nodiscard]] int32_t WriteArguments(std::span<char*> arguments) noexcept;
    [[nodiscard]] int32_t WriteWorkingDirectory() noexcept;
    [[nodiscard]] int32_t StartGrandchildAndSleep(const char* pid_file, const char* own_path);
    [[nodiscard]] int32_t Allocate(int32_t megabytes) noexcept;
    [[nodiscard]] int32_t AllocateHereAndInAGrandchild(const char* megabytes, const char* own_path);
}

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
        Sleep(static_cast<DWORD>(ParseCount(argv[2])) * 1000u);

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

    if (mode == "allocate-both" && argc == 3)
    {
        return AllocateHereAndInAGrandchild(argv[2], argv[0]);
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
    bool WriteAll(HANDLE handle, std::span<const char> bytes) noexcept
    {
        size_t written = 0;

        while (written < bytes.size())
        {
            DWORD accepted = 0;

            if (!WriteFile(handle, bytes.data() + written, static_cast<DWORD>(bytes.size() - written), &accepted, nullptr))
            {
                return false;
            }

            written += accepted;
        }

        return true;
    }

    int32_t Echo() noexcept
    {
        const HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
        const HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
        std::vector<char> chunk(k_ChunkBytes);

        while (true)
        {
            DWORD count = 0;

            if (!ReadFile(input, chunk.data(), k_ChunkBytes, &count, nullptr) || count == 0)
            {
                break;
            }

            if (!WriteAll(output, std::span{ chunk.data(), count }))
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

        if (!WriteAll(GetStdHandle(STD_ERROR_HANDLE), bytes))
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

        return WriteAll(GetStdHandle(STD_OUTPUT_HANDLE), output) ? 0 : 1;
    }

    int32_t WriteWorkingDirectory() noexcept
    {
        const std::u8string directory = std::filesystem::current_path().u8string();
        const std::span<const char> bytes{ reinterpret_cast<const char*>(directory.data()), directory.size() };

        return WriteAll(GetStdHandle(STD_OUTPUT_HANDLE), bytes) ? 0 : 1;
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

        // written to a temporary name and renamed, so that the test never reads half a number
        const std::filesystem::path finalPath{ pid_file };
        const std::filesystem::path partialPath = std::filesystem::path{ finalPath }.concat(".partial");

        {
            std::ofstream file{ partialPath, std::ios::binary };
            file << grandchild->ProcessId();
        }

        std::filesystem::rename(partialPath, finalPath);
        Sleep(static_cast<DWORD>(k_ParentSleepSeconds) * 1000u);

        // the test kills this process before here; if it does not, the destructor waits for the grandchild
        return 0;
    }

    int32_t Allocate(int32_t megabytes) noexcept
    {
        // the process exits with the blocks, so nothing frees them
        for (int32_t block = 0; block < megabytes; ++block)
        {
            if (VirtualAlloc(nullptr, k_BlockBytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) == nullptr)
            {
                return k_AllocationRefusedExitCode;
            }
        }

        return 0;
    }

    int32_t AllocateHereAndInAGrandchild(const char* megabytes, const char* own_path)
    {
        using foundation::process::ChildExit;
        using foundation::process::ChildProcess;
        using foundation::process::ChildProcessDescription;
        using foundation::process::OutputMode;
        using foundation::process::ProcessResult;
        using foundation::process::StdinMode;

        const int32_t own = Allocate(ParseCount(megabytes));

        if (own != 0)
        {
            return own;
        }

        const ChildProcessDescription description
        {
            .Program = std::filesystem::path{ own_path },
            .Arguments = { "allocate", megabytes },
            .WorkingDirectory = {},
            .Stdin = StdinMode::Empty,
            .Stdout = OutputMode::Discard,
            .Stderr = OutputMode::Discard,
        };
        std::expected<ChildProcess, ProcessResult> grandchild = ChildProcess::Start(description);

        if (!grandchild)
        {
            return k_StartFailedExitCode;
        }

        const std::expected<ChildExit, ProcessResult> exit = grandchild->Wait();

        return exit ? exit->ExitCode : k_StartFailedExitCode;
    }
}
