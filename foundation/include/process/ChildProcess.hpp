#pragma once
#ifndef DIAMOND_DOGS_FOUNDATION_PROCESS_CHILD_PROCESS_HPP
#define DIAMOND_DOGS_FOUNDATION_PROCESS_CHILD_PROCESS_HPP
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace foundation::process
{
    enum class ProcessResult : uint8_t
    {
        Invalid = 0,
        Success = 1,
        InvalidDescription,
        ProgramNotFound,
        StartFailed,
        PipeFailed,
        JobFailed,
        StdinNotPiped,
        StdinClosed,
        AlreadyWaited,
    };

    [[nodiscard]] std::string_view ToString(ProcessResult result) noexcept;

    enum class StdinMode : uint8_t
    {
        Invalid = 0,
        Pipe,
        Empty,
    };

    enum class OutputMode : uint8_t
    {
        Invalid = 0,
        Capture,
        Discard,
        Inherit,
    };

    /** The size of the stdin pipe's buffer. The system default is a few KiB, which makes a writer of large frames
     *  wait on the child for every few KiB. */
    inline constexpr uint32_t k_StdinPipeBytes = 1u << 20u;
    /** The most bytes that one captured stream keeps. The reader drops the bytes after this, and sets Truncated. */
    inline constexpr size_t k_MaxCapturedBytes = size_t{ 4u } << 20u;

    struct ChildProcessDescription
    {
        /** The full path of the program. Start does not search PATH: use FindOnPath first. */
        std::filesystem::path Program;
        std::vector<std::string> Arguments;
        /** Empty means the parent's working directory. */
        std::filesystem::path WorkingDirectory;
        StdinMode Stdin{ StdinMode::Invalid };
        OutputMode Stdout{ OutputMode::Invalid };
        OutputMode Stderr{ OutputMode::Invalid };
        /** The most memory that the child and every process that it starts may allocate together. An allocation above it
         *  fails inside the child. 0 means no limit. */
        uint64_t MaxMemoryBytes{ 0 };
        /** A child that crashes or misses a DLL ends at once, with no dialog and no Windows Error Reporting. Also turns
         *  off the critical-error dialogs of this process, for good. */
        bool SuppressErrorDialogs{ false };
    };

    struct CapturedOutput
    {
        /** The bytes as the child wrote them, with no text conversion. */
        std::string Bytes;
        bool Truncated{ false };
    };

    struct ChildExit
    {
        int32_t ExitCode{ 0 };
        bool Terminated{ false };
        /** The system ended the child because of a fault: an access violation, an abort, a missing DLL. */
        bool Crashed{ false };
        /** The most memory that the child and every process that it started had allocated at one time. After a refused
         *  allocation, it can be a little above MaxMemoryBytes. */
        uint64_t PeakMemoryBytes{ 0 };
        CapturedOutput Stdout;
        CapturedOutput Stderr;
    };

    /** A child process that runs from Start until Wait. Each captured stream has its own reader thread, so a child
     *  that fills stderr cannot block a parent that fills stdin. The child is in a job object that kills it when the
     *  last handle to the job closes, so a crash of the parent ends the child too.
     *
     *  Call every member from one thread, except Terminate. The destructor closes stdin and waits for the child. It
     *  never kills the child, because a killed muxer leaves an unplayable file. */
    class ChildProcess
    {
    public:
        [[nodiscard]] static std::expected<ChildProcess, ProcessResult> Start(const ChildProcessDescription& description);

        ChildProcess(const ChildProcess&) = delete;
        ChildProcess& operator=(const ChildProcess&) = delete;
        ChildProcess(ChildProcess&& other) noexcept;
        ChildProcess& operator=(ChildProcess&& other) noexcept;
        ~ChildProcess();

        [[nodiscard]] uint32_t ProcessId() const noexcept;
        /** @brief Blocks until the pipe accepts every byte. Returns StdinClosed when the child closed its stdin or
         *  exited. */
        [[nodiscard]] ProcessResult WriteStdin(std::span<const std::byte> bytes);
        /** @brief Sends end of file to the child. Does nothing when stdin is not piped or is closed. */
        void CloseStdin() noexcept;
        /** @brief Blocks until the child exits, at most for the timeout. Returns true if the child has exited. Call Wait
         *  after it to get the exit. */
        [[nodiscard]] bool ExitsWithin(std::chrono::milliseconds timeout) const noexcept;
        /** @brief Closes stdin, waits for the child to exit, and joins the readers. Works once. */
        [[nodiscard]] std::expected<ChildExit, ProcessResult> Wait();
        /** @brief Kills the child and every process that it started. Safe to call from another thread while this
         *  thread waits or writes, so that a watchdog can end a child that hangs. Wait still returns the exit. */
        void Terminate() noexcept;

    private:
        struct State;

        explicit ChildProcess(std::unique_ptr<State> state) noexcept;

        void waitAndDiscard() noexcept;

        std::unique_ptr<State> state;
    };

    /** @brief Returns the full path of the first file named program_name in a PATH directory. Adds ".exe" on Windows
     *  when the name has no extension. Does not search the working directory. */
    [[nodiscard]] std::expected<std::filesystem::path, ProcessResult> FindOnPath(std::string_view program_name);
}

#endif // !DIAMOND_DOGS_FOUNDATION_PROCESS_CHILD_PROCESS_HPP
