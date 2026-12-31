// The outside program that test_tools.cpp starts. Its first argument selects a mode:
//   mark <in> <out>   copies the file, and adds the character that the DLL returns
//   exit <code>       writes a line to stderr, then exits with <code>
//   crash             writes a line to stderr, then writes through a null pointer
//   hang              sleeps for a minute
//   flood <bytes>     writes that many bytes to stdout
//   print             writes one line to stdout
//   allocate <MB>     allocates that much memory, and crashes when it is refused
//   orphan            starts "hang" with the same stdout, and exits 0 at once
//   list <out>        writes the names of the files in the working directory
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

extern "C" __declspec(dllimport) char ToolHelperMark();

namespace
{
    constexpr DWORD k_HangMilliseconds = 60'000;

    int32_t Mark(const char* input, const char* output);
    int32_t List(const char* output);
    int32_t StartOrphan();
    void Crash();
}

int main(int argc, char** argv)
{
    const std::string_view mode{ argc > 1 ? argv[1] : "" };

    if (mode == "mark" && argc == 4)
    {
        return Mark(argv[2], argv[3]);
    }

    if (mode == "exit" && argc == 3)
    {
        std::fputs("the helper gives up\n", stderr);
        return std::atoi(argv[2]);
    }

    if (mode == "crash")
    {
        std::fputs("the helper is about to crash\n", stderr);
        std::fflush(stderr);
        Crash();
    }

    if (mode == "hang")
    {
        Sleep(k_HangMilliseconds);
        return 0;
    }

    if (mode == "flood" && argc == 3)
    {
        const std::string text(static_cast<size_t>(std::atoi(argv[2])), 'x');
        std::fwrite(text.data(), 1, text.size(), stdout);
        return 0;
    }

    if (mode == "print")
    {
        std::fputs("printed", stdout);
        return 0;
    }

    if (mode == "allocate" && argc == 3)
    {
        if (VirtualAlloc(nullptr, static_cast<size_t>(std::atoi(argv[2])) << 20u, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) == nullptr)
        {
            Crash();
        }

        return 0;
    }

    if (mode == "orphan")
    {
        return StartOrphan();
    }

    if (mode == "list" && argc == 3)
    {
        return List(argv[2]);
    }

    return 100;
}

namespace
{
    int32_t Mark(const char* input, const char* output)
    {
        std::ifstream source{ input, std::ios::binary };

        if (!source.is_open())
        {
            return 1;
        }

        std::string text{ std::istreambuf_iterator<char>{ source }, {} };
        text += ToolHelperMark();
        std::ofstream{ output, std::ios::binary } << text;

        return 0;
    }

    int32_t List(const char* output)
    {
        std::string names;

        for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator{ "." })
        {
            names += entry.path().filename().string() + ";";
        }

        std::ofstream{ output, std::ios::binary } << names;

        return 0;
    }

    int32_t StartOrphan()
    {
        std::array<char, MAX_PATH> path{};
        GetModuleFileNameA(nullptr, path.data(), MAX_PATH);
        std::string commandLine = "\"" + std::string{ path.data() } + "\" hang";
        STARTUPINFOA startup{};
        startup.cb = sizeof(startup);
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
        startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
        PROCESS_INFORMATION created{};

        return CreateProcessA(nullptr, commandLine.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup, &created) ? 0 : 1;
    }

    void Crash()
    {
        volatile int* target = nullptr;
        *target = 1;
    }
}
