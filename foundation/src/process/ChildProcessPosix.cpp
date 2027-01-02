#include "process/ChildProcess.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <fcntl.h>
#include <filesystem>
#include <memory>
#include <poll.h>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <system_error>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace
{
    using foundation::process::CapturedOutput;
    using foundation::process::ChildProcessDescription;
    using foundation::process::OutputMode;
    using foundation::process::ProcessResult;
    using foundation::process::StdinMode;

    constexpr size_t k_ReadChunkBytes = 64u * 1024u;
    constexpr int32_t k_ChildExecErrorExitCode = 127;
    constexpr uint64_t k_BytesPerKibibyte = 1024u;

    class OwnedFd
    {
    public:
        OwnedFd() noexcept = default;
        explicit OwnedFd(int fd) noexcept;
        OwnedFd(const OwnedFd&) = delete;
        OwnedFd& operator=(const OwnedFd&) = delete;
        OwnedFd(OwnedFd&& other) noexcept;
        OwnedFd& operator=(OwnedFd&& other) noexcept;
        ~OwnedFd();

        [[nodiscard]] int Get() const noexcept;
        [[nodiscard]] bool IsOpen() const noexcept;
        int Release() noexcept;
        void Close() noexcept;

    private:
        int fd{ -1 };
    };

    struct StandardFds
    {
        OwnedFd ChildStdin;
        OwnedFd ChildStdout;
        OwnedFd ChildStderr;
        OwnedFd ParentStdin;
        OwnedFd ParentStdout;
        OwnedFd ParentStderr;
    };

    [[nodiscard]] bool IsValidDescription(const ChildProcessDescription& description) noexcept;
    void IgnoreSigpipeOnce() noexcept;
    [[nodiscard]] ProcessResult MakeStdin(StdinMode mode, StandardFds& fds) noexcept;
    [[nodiscard]] ProcessResult MakeOutput(OutputMode mode, int parent_fd, OwnedFd& child_end, OwnedFd& parent_end) noexcept;
    [[nodiscard]] int OpenPidFd(pid_t pid) noexcept;
    [[nodiscard]] bool IsCrashSignal(int signal_number) noexcept;
    void ReadUntilEnd(int fd, CapturedOutput* output) noexcept;
    void WriteExecErrorAndExit(int error_pipe_write, int error_code) noexcept;
} // namespace

namespace foundation::process
{
    struct ChildProcess::State
    {
        pid_t Pid{ -1 };
        OwnedFd PidFd;
        OwnedFd StdinWrite;
        OwnedFd StdoutRead;
        OwnedFd StderrRead;
        std::thread StdoutReader;
        std::thread StderrReader;
        ChildExit Exit;
        bool StdinPiped{ false };
        bool Waited{ false };
        std::atomic<bool> TerminateCalled{ false };
        std::atomic<bool> ReapingStarted{ false };
        std::atomic<int32_t> ActiveTerminates{ 0 };
    };

    std::string_view ToString(ProcessResult result) noexcept
    {
        switch (result)
        {
        case ProcessResult::Invalid:
            return "Invalid";
        case ProcessResult::Success:
            return "Success";
        case ProcessResult::InvalidDescription:
            return "InvalidDescription";
        case ProcessResult::ProgramNotFound:
            return "ProgramNotFound";
        case ProcessResult::StartFailed:
            return "StartFailed";
        case ProcessResult::PipeFailed:
            return "PipeFailed";
        case ProcessResult::JobFailed:
            return "JobFailed";
        case ProcessResult::StdinNotPiped:
            return "StdinNotPiped";
        case ProcessResult::StdinClosed:
            return "StdinClosed";
        case ProcessResult::AlreadyWaited:
            return "AlreadyWaited";
        }

        return "Invalid";
    }

    std::expected<ChildProcess, ProcessResult> ChildProcess::Start(const ChildProcessDescription& description)
    {
        if (!IsValidDescription(description))
        {
            return std::unexpected(ProcessResult::InvalidDescription);
        }

        IgnoreSigpipeOnce();

        std::error_code fileError;

        if (!std::filesystem::is_regular_file(description.Program, fileError))
        {
            return std::unexpected(ProcessResult::ProgramNotFound);
        }

        StandardFds fds{};
        const ProcessResult stdinResult = MakeStdin(description.Stdin, fds);
        const ProcessResult stdoutResult = MakeOutput(description.Stdout, STDOUT_FILENO, fds.ChildStdout, fds.ParentStdout);
        const ProcessResult stderrResult = MakeOutput(description.Stderr, STDERR_FILENO, fds.ChildStderr, fds.ParentStderr);

        if (stdinResult != ProcessResult::Success ||
            stdoutResult != ProcessResult::Success ||
            stderrResult != ProcessResult::Success)
        {
            return std::unexpected(ProcessResult::PipeFailed);
        }

        int errorPipeRaw[2]{ -1, -1 };

        if (::pipe2(errorPipeRaw, O_CLOEXEC) != 0)
        {
            return std::unexpected(ProcessResult::PipeFailed);
        }

        OwnedFd errorRead{ errorPipeRaw[0] };
        OwnedFd errorWrite{ errorPipeRaw[1] };

        const std::string programString = description.Program.string();
        const std::string workingDirString = description.WorkingDirectory.string();
        std::vector<char*> argv;
        argv.reserve(description.Arguments.size() + 2u);
        argv.push_back(const_cast<char*>(programString.c_str()));

        for (const std::string& arg : description.Arguments)
        {
            argv.push_back(const_cast<char*>(arg.c_str()));
        }

        argv.push_back(nullptr);

        const pid_t parentPid = ::getpid();
        const pid_t childPid = ::fork();

        if (childPid < 0)
        {
            return std::unexpected(ProcessResult::StartFailed);
        }

        if (childPid == 0)
        {
            // Restore SIGPIPE default in the child so children behave normally.
            ::signal(SIGPIPE, SIG_DFL);

            // Place child in its own process group so Terminate kills its entire subtree.
            if (::setpgid(0, 0) != 0)
            {
                WriteExecErrorAndExit(errorWrite.Get(), errno);
            }

            // Kill this child if the direct parent dies unexpectedly.
            ::prctl(PR_SET_PDEATHSIG, SIGKILL);

            if (::getppid() != parentPid)
            {
                ::_exit(137);
            }

            if (description.MaxMemoryBytes > 0u)
            {
                struct rlimit limit{};
                limit.rlim_cur = static_cast<rlim_t>(description.MaxMemoryBytes);
                limit.rlim_max = static_cast<rlim_t>(description.MaxMemoryBytes);

                if (::setrlimit(RLIMIT_AS, &limit) != 0)
                {
                    WriteExecErrorAndExit(errorWrite.Get(), errno);
                }
            }

            if (!workingDirString.empty() && ::chdir(workingDirString.c_str()) != 0)
            {
                WriteExecErrorAndExit(errorWrite.Get(), errno);
            }

            // dup2 clears O_CLOEXEC on STDIN/STDOUT/STDERR; source pipe fds close on exec via O_CLOEXEC.
            if (::dup2(fds.ChildStdin.Get(), STDIN_FILENO) < 0 ||
                ::dup2(fds.ChildStdout.Get(), STDOUT_FILENO) < 0 ||
                ::dup2(fds.ChildStderr.Get(), STDERR_FILENO) < 0)
            {
                WriteExecErrorAndExit(errorWrite.Get(), errno);
            }

            ::execv(programString.c_str(), argv.data());
            WriteExecErrorAndExit(errorWrite.Get(), errno);
        }

        // Best-effort setpgid in parent to close the fork/setpgid race before Terminate runs.
        (void)::setpgid(childPid, childPid);

        // Close child ends and error-pipe write end in parent so EOF and exec-status arrive immediately.
        fds.ChildStdin.Close();
        fds.ChildStdout.Close();
        fds.ChildStderr.Close();
        errorWrite.Close();

        int execError = 0;
        ssize_t statusBytes = 0;

        do
        {
            statusBytes = ::read(errorRead.Get(), &execError, sizeof(execError));
        } while (statusBytes < 0 && errno == EINTR);

        errorRead.Close();

        if (statusBytes == static_cast<ssize_t>(sizeof(execError)))
        {
            int ignoredStatus = 0;
            (void)::waitpid(childPid, &ignoredStatus, 0);
            const bool missing = (execError == ENOENT || execError == ENOTDIR);

            return std::unexpected(missing ? ProcessResult::ProgramNotFound : ProcessResult::StartFailed);
        }

        std::unique_ptr<State> state = std::make_unique<State>();
        state->Pid = childPid;
        state->PidFd = OwnedFd{ OpenPidFd(childPid) };
        state->StdinWrite = std::move(fds.ParentStdin);
        state->StdoutRead = std::move(fds.ParentStdout);
        state->StderrRead = std::move(fds.ParentStderr);
        state->StdinPiped = description.Stdin == StdinMode::Pipe;

        if (state->StdoutRead.IsOpen())
        {
            state->StdoutReader = std::thread{ ReadUntilEnd, state->StdoutRead.Get(), &state->Exit.Stdout };
        }

        if (state->StderrRead.IsOpen())
        {
            state->StderrReader = std::thread{ ReadUntilEnd, state->StderrRead.Get(), &state->Exit.Stderr };
        }

        return ChildProcess{ std::move(state) };
    }

    ChildProcess::ChildProcess(ChildProcess&& other) noexcept :
        state{ std::move(other.state) }
    {
    }

    ChildProcess& ChildProcess::operator=(ChildProcess&& other) noexcept
    {
        if (this != &other)
        {
            waitAndDiscard();
            state = std::move(other.state);
        }

        return *this;
    }

    ChildProcess::~ChildProcess()
    {
        waitAndDiscard();
    }

    uint32_t ChildProcess::ProcessId() const noexcept
    {
        return (state && state->Pid > 0) ? static_cast<uint32_t>(state->Pid) : 0u;
    }

    ProcessResult ChildProcess::WriteStdin(std::span<const std::byte> bytes)
    {
        if (!state || !state->StdinPiped)
        {
            return ProcessResult::StdinNotPiped;
        }

        size_t written = 0u;

        while (written < bytes.size())
        {
            if (!state->StdinWrite.IsOpen())
            {
                return ProcessResult::StdinClosed;
            }

            const ssize_t accepted = ::write(
                state->StdinWrite.Get(),
                bytes.data() + written,
                bytes.size() - written);

            if (accepted < 0)
            {
                if (errno == EINTR)
                {
                    continue;
                }

                state->StdinWrite.Close();
                return ProcessResult::StdinClosed;
            }

            if (accepted == 0)
            {
                state->StdinWrite.Close();
                return ProcessResult::StdinClosed;
            }

            written += static_cast<size_t>(accepted);
        }

        return ProcessResult::Success;
    }

    void ChildProcess::CloseStdin() noexcept
    {
        if (state)
        {
            state->StdinWrite.Close();
        }
    }

    bool ChildProcess::ExitsWithin(std::chrono::milliseconds timeout) const noexcept
    {
        if (!state || state->Waited || state->Pid <= 0)
        {
            return true;
        }

        if (state->PidFd.IsOpen())
        {
            struct pollfd descriptor{};
            descriptor.fd = state->PidFd.Get();
            descriptor.events = POLLIN;
            const auto end = std::chrono::steady_clock::now() + timeout;

            while (true)
            {
                const auto remaining = end - std::chrono::steady_clock::now();
                const int64_t remainingMs = std::chrono::duration_cast<std::chrono::milliseconds>(remaining).count();
                const int pollMs = (remainingMs > 0) ? static_cast<int>(remainingMs) : 0;
                const int ready = ::poll(&descriptor, 1u, pollMs);

                if (ready > 0)
                {
                    return true;
                }

                if (ready == 0)
                {
                    return false;
                }

                if (errno != EINTR)
                {
                    return false;
                }
            }
        }

        const auto end = std::chrono::steady_clock::now() + timeout;

        while (true)
        {
            siginfo_t info{};
            const int res = ::waitid(P_PID, static_cast<id_t>(state->Pid), &info, WEXITED | WNOHANG | WNOWAIT);

            if (res == 0 && info.si_pid == state->Pid)
            {
                return true;
            }

            if (std::chrono::steady_clock::now() >= end)
            {
                return false;
            }

            std::this_thread::sleep_for(std::chrono::milliseconds{ 5 });
        }
    }

    std::expected<ChildExit, ProcessResult> ChildProcess::Wait()
    {
        if (!state || state->Waited)
        {
            return std::unexpected(ProcessResult::AlreadyWaited);
        }

        CloseStdin();

        // Wait on pidfd first (if available) without reaping so concurrent Terminate cannot hit a reused PID.
        if (state->PidFd.IsOpen())
        {
            struct pollfd descriptor{};
            descriptor.fd = state->PidFd.Get();
            descriptor.events = POLLIN;

            while (::poll(&descriptor, 1u, -1) < 0 && errno == EINTR)
            {
            }
        }

        state->ReapingStarted.store(true, std::memory_order_release);

        while (state->ActiveTerminates.load(std::memory_order_acquire) > 0)
        {
            std::this_thread::yield();
        }

        int status = 0;
        struct rusage usage{};
        pid_t reapedPid = -1;

        do
        {
            reapedPid = ::wait4(state->Pid, &status, 0, &usage);
        } while (reapedPid < 0 && errno == EINTR);

        state->PidFd.Close();

        if (state->StdoutReader.joinable())
        {
            state->StdoutReader.join();
        }

        if (state->StderrReader.joinable())
        {
            state->StderrReader.join();
        }

        state->StdoutRead.Close();
        state->StderrRead.Close();
        state->Waited = true;

        ChildExit exit = std::move(state->Exit);

        if (reapedPid == state->Pid)
        {
            if (WIFEXITED(status))
            {
                exit.ExitCode = WEXITSTATUS(status);
                exit.Crashed = false;
                exit.Terminated = false;
            }
            else if (WIFSIGNALED(status))
            {
                const int signalNumber = WTERMSIG(status);
                exit.ExitCode = 128 + signalNumber;
                exit.Terminated = state->TerminateCalled.load(std::memory_order_acquire) && signalNumber == SIGKILL;
                exit.Crashed = !exit.Terminated && IsCrashSignal(signalNumber);
            }

            if (usage.ru_maxrss > 0)
            {
                exit.PeakMemoryBytes = static_cast<uint64_t>(usage.ru_maxrss) * k_BytesPerKibibyte;
            }
        }

        return exit;
    }

    void ChildProcess::Terminate() noexcept
    {
        if (!state || state->Pid <= 0)
        {
            return;
        }

        state->TerminateCalled.store(true, std::memory_order_release);
        state->ActiveTerminates.fetch_add(1, std::memory_order_acq_rel);

        if (!state->ReapingStarted.load(std::memory_order_acquire))
        {
            ::kill(-state->Pid, SIGKILL);
        }

        state->ActiveTerminates.fetch_sub(1, std::memory_order_release);
    }

    ChildProcess::ChildProcess(std::unique_ptr<State> state) noexcept :
        state{ std::move(state) }
    {
    }

    void ChildProcess::waitAndDiscard() noexcept
    {
        if (state && !state->Waited)
        {
            (void)Wait();
        }
    }

    std::expected<std::filesystem::path, ProcessResult> FindOnPath(std::string_view program_name)
    {
        const char* pathEnv = std::getenv("PATH");

        if (pathEnv == nullptr || pathEnv[0] == '\0' || program_name.empty())
        {
            return std::unexpected(ProcessResult::ProgramNotFound);
        }

        const std::string_view pathList{ pathEnv };

        for (const auto entry : pathList | std::views::split(':'))
        {
            const std::string_view directory{ entry.begin(), entry.end() };

            if (directory.empty())
            {
                continue;
            }

            const std::filesystem::path candidate = std::filesystem::path{ directory } / program_name;
            std::error_code fileError;

            if (std::filesystem::is_regular_file(candidate, fileError) && ::access(candidate.c_str(), X_OK) == 0)
            {
                return candidate;
            }
        }

        return std::unexpected(ProcessResult::ProgramNotFound);
    }
}

namespace
{
    OwnedFd::OwnedFd(int fd) noexcept :
        fd{ fd }
    {
    }

    OwnedFd::OwnedFd(OwnedFd&& other) noexcept :
        fd{ std::exchange(other.fd, -1) }
    {
    }

    OwnedFd& OwnedFd::operator=(OwnedFd&& other) noexcept
    {
        if (this != &other)
        {
            Close();
            fd = std::exchange(other.fd, -1);
        }

        return *this;
    }

    OwnedFd::~OwnedFd()
    {
        Close();
    }

    int OwnedFd::Get() const noexcept
    {
        return fd;
    }

    bool OwnedFd::IsOpen() const noexcept
    {
        return fd >= 0;
    }

    int OwnedFd::Release() noexcept
    {
        return std::exchange(fd, -1);
    }

    void OwnedFd::Close() noexcept
    {
        if (fd >= 0)
        {
            ::close(fd);
            fd = -1;
        }
    }

    bool IsValidDescription(const ChildProcessDescription& description) noexcept
    {
        return !description.Program.empty() &&
               description.Stdin != StdinMode::Invalid &&
               description.Stdout != OutputMode::Invalid &&
               description.Stderr != OutputMode::Invalid;
    }

    void IgnoreSigpipeOnce() noexcept
    {
        static std::atomic<int32_t> state{ 0 };

        if (state.load(std::memory_order_acquire) == 2)
        {
            return;
        }

        int32_t expected = 0;

        if (state.compare_exchange_strong(expected, 1, std::memory_order_acq_rel))
        {
            struct sigaction current{};

            if (::sigaction(SIGPIPE, nullptr, &current) == 0 && current.sa_handler == SIG_DFL)
            {
                struct sigaction ignore{};
                ignore.sa_handler = SIG_IGN;
                sigemptyset(&ignore.sa_mask);
                ::sigaction(SIGPIPE, &ignore, nullptr);
            }

            state.store(2, std::memory_order_release);
            return;
        }

        while (state.load(std::memory_order_acquire) == 1)
        {
            std::this_thread::yield();
        }
    }

    ProcessResult MakeStdin(StdinMode mode, StandardFds& fds) noexcept
    {
        if (mode == StdinMode::Empty)
        {
            fds.ChildStdin = OwnedFd{ ::open("/dev/null", O_RDONLY | O_CLOEXEC) };
            return fds.ChildStdin.IsOpen() ? ProcessResult::Success : ProcessResult::PipeFailed;
        }

        int pipeFds[2]{ -1, -1 };

        if (::pipe2(pipeFds, O_CLOEXEC) != 0)
        {
            return ProcessResult::PipeFailed;
        }

        fds.ChildStdin = OwnedFd{ pipeFds[0] };
        fds.ParentStdin = OwnedFd{ pipeFds[1] };
        // Best-effort resize to match Windows stdin buffer; kernel caps unprivileged callers at pipe-max-size.
        [[maybe_unused]] const int ignored = ::fcntl(pipeFds[1], F_SETPIPE_SZ, static_cast<int>(foundation::process::k_StdinPipeBytes));

        return ProcessResult::Success;
    }

    ProcessResult MakeOutput(OutputMode mode, int parent_fd, OwnedFd& child_end, OwnedFd& parent_end) noexcept
    {
        if (mode == OutputMode::Capture)
        {
            int pipeFds[2]{ -1, -1 };

            if (::pipe2(pipeFds, O_CLOEXEC) != 0)
            {
                return ProcessResult::PipeFailed;
            }

            parent_end = OwnedFd{ pipeFds[0] };
            child_end = OwnedFd{ pipeFds[1] };

            return ProcessResult::Success;
        }

        if (mode == OutputMode::Inherit)
        {
            const int copy = ::fcntl(parent_fd, F_DUPFD_CLOEXEC, 0);

            if (copy >= 0)
            {
                child_end = OwnedFd{ copy };
                return ProcessResult::Success;
            }
        }

        child_end = OwnedFd{ ::open("/dev/null", O_WRONLY | O_CLOEXEC) };
        return child_end.IsOpen() ? ProcessResult::Success : ProcessResult::PipeFailed;
    }

    int OpenPidFd(pid_t pid) noexcept
    {
#ifdef SYS_pidfd_open
        return static_cast<int>(::syscall(SYS_pidfd_open, pid, 0u));
#else
        (void)pid;
        return -1;
#endif
    }

    bool IsCrashSignal(int signal_number) noexcept
    {
        switch (signal_number)
        {
        case SIGSEGV:
        case SIGABRT:
        case SIGFPE:
        case SIGILL:
        case SIGBUS:
        case SIGTRAP:
            return true;
        default:
            return false;
        }
    }

    void ReadUntilEnd(int fd, CapturedOutput* output) noexcept
    {
        std::array<char, k_ReadChunkBytes> chunk{};

        while (true)
        {
            const ssize_t count = ::read(fd, chunk.data(), chunk.size());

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

            const size_t room = foundation::process::k_MaxCapturedBytes - output->Bytes.size();
            const size_t kept = std::min(static_cast<size_t>(count), room);
            output->Bytes.append(chunk.data(), kept);

            if (kept < static_cast<size_t>(count))
            {
                output->Truncated = true;
            }
        }
    }

    void WriteExecErrorAndExit(int error_pipe_write, int error_code) noexcept
    {
        [[maybe_unused]] const ssize_t ignored = ::write(error_pipe_write, &error_code, sizeof(error_code));
        ::_exit(k_ChildExecErrorExitCode);
    }
} // namespace
