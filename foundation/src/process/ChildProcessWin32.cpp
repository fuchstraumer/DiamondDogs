#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include "process/ChildProcess.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace
{
    using foundation::process::CapturedOutput;
    using foundation::process::ChildProcessDescription;
    using foundation::process::OutputMode;
    using foundation::process::ProcessResult;
    using foundation::process::StdinMode;

    constexpr DWORD k_OutputPipeBytes = 64u * 1024u;
    constexpr DWORD k_ReadChunkBytes = 64u * 1024u;
    constexpr size_t k_MaxWriteChunkBytes = size_t{ 1u } << 30u;
    constexpr UINT k_TerminatedExitCode = 255u;

    /** Closes its handle when it goes out of scope. Win32 uses both null and INVALID_HANDLE_VALUE as "no handle", so
     *  this stores null for both. */
    class OwnedHandle
    {
    public:
        OwnedHandle() noexcept = default;
        explicit OwnedHandle(HANDLE handle) noexcept;
        OwnedHandle(const OwnedHandle&) = delete;
        OwnedHandle& operator=(const OwnedHandle&) = delete;
        OwnedHandle(OwnedHandle&& other) noexcept;
        OwnedHandle& operator=(OwnedHandle&& other) noexcept;
        ~OwnedHandle();

        [[nodiscard]] HANDLE Get() const noexcept;
        [[nodiscard]] bool IsOpen() const noexcept;
        void Close() noexcept;

    private:
        HANDLE handle{ nullptr };
    };

    /** The child's three standard handles, and the parent's ends of the pipes. */
    struct StandardHandles
    {
        OwnedHandle ChildStdin;
        OwnedHandle ChildStdout;
        OwnedHandle ChildStderr;
        OwnedHandle ParentStdin;
        OwnedHandle ParentStdout;
        OwnedHandle ParentStderr;
    };

    [[nodiscard]] bool IsValidDescription(const ChildProcessDescription& description) noexcept;
    [[nodiscard]] std::wstring Widen(std::string_view text);
    [[nodiscard]] std::wstring BuildCommandLine(const std::filesystem::path& program, std::span<const std::string> arguments);
    void AppendQuotedArgument(std::wstring& command_line, std::wstring_view argument);
    [[nodiscard]] OwnedHandle OpenInheritableNullDevice(DWORD access) noexcept;
    [[nodiscard]] ProcessResult MakeStdin(StdinMode mode, StandardHandles& handles) noexcept;
    [[nodiscard]] ProcessResult MakeOutput(OutputMode mode, DWORD standard_handle, OwnedHandle& child_end, OwnedHandle& parent_end) noexcept;
    [[nodiscard]] OwnedHandle CreateKillOnCloseJob(const ChildProcessDescription& description) noexcept;
    [[nodiscard]] bool IsCrashExitCode(DWORD exit_code) noexcept;
    [[nodiscard]] uint64_t PeakMemoryOf(HANDLE job) noexcept;
    [[nodiscard]] bool UsesParentConsole(const ChildProcessDescription& description) noexcept;
    void ReadUntilEnd(HANDLE pipe, CapturedOutput* output) noexcept;
}

namespace foundation::process
{
    /** Each reader thread writes only its own CapturedOutput in Exit, and Wait reads it only after the join, so the
     *  buffers need no lock. Job does not change between Start and the destructor, which makes Terminate safe from
     *  another thread. */
    struct ChildProcess::State
    {
        OwnedHandle Process;
        OwnedHandle Job;
        OwnedHandle StdinWrite;
        OwnedHandle StdoutRead;
        OwnedHandle StderrRead;
        std::thread StdoutReader;
        std::thread StderrReader;
        ChildExit Exit;
        uint32_t Id{ 0 };
        bool StdinPiped{ false };
        bool Waited{ false };
        std::atomic<bool> TerminateCalled{ false };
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

        std::error_code fileError;

        if (!std::filesystem::is_regular_file(description.Program, fileError))
        {
            return std::unexpected(ProcessResult::ProgramNotFound);
        }

        StandardHandles handles{};
        const ProcessResult stdinResult = MakeStdin(description.Stdin, handles);
        const ProcessResult stdoutResult = MakeOutput(description.Stdout, STD_OUTPUT_HANDLE, handles.ChildStdout, handles.ParentStdout);
        const ProcessResult stderrResult = MakeOutput(description.Stderr, STD_ERROR_HANDLE, handles.ChildStderr, handles.ParentStderr);

        if (stdinResult != ProcessResult::Success || stdoutResult != ProcessResult::Success || stderrResult != ProcessResult::Success)
        {
            return std::unexpected(ProcessResult::PipeFailed);
        }

        OwnedHandle job = CreateKillOnCloseJob(description);

        if (!job.IsOpen())
        {
            return std::unexpected(ProcessResult::JobFailed);
        }

        // the child inherits these three handles and no others, so that a child started on another thread at the same
        // time cannot keep our pipes open (a pipe that another process keeps open never reports end of file)
        std::array<HANDLE, 3> inherited
        {
            handles.ChildStdin.Get(),
            handles.ChildStdout.Get(),
            handles.ChildStderr.Get(),
        };

        SIZE_T attributeBytes = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &attributeBytes);
        std::vector<std::byte> attributeStorage(attributeBytes);
        const LPPROC_THREAD_ATTRIBUTE_LIST attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributeStorage.data());

        if (!InitializeProcThreadAttributeList(attributes, 1, 0, &attributeBytes))
        {
            return std::unexpected(ProcessResult::StartFailed);
        }

        const BOOL listSet = UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited.data(),
                                                       sizeof(inherited), nullptr, nullptr);

        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdInput = handles.ChildStdin.Get();
        startup.StartupInfo.hStdOutput = handles.ChildStdout.Get();
        startup.StartupInfo.hStdError = handles.ChildStderr.Get();
        startup.lpAttributeList = attributes;

        std::wstring commandLine = BuildCommandLine(description.Program, description.Arguments);
        const wchar_t* workingDirectory = description.WorkingDirectory.empty() ? nullptr : description.WorkingDirectory.c_str();

        // a child with no inherited stream gets no console, so that a windowed parent does not flash one open
        DWORD flags = EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED;

        if (!UsesParentConsole(description))
        {
            flags |= CREATE_NO_WINDOW;
        }

        // The child inherits the error mode of the process, and not the one of the thread. Without this, a missing DLL opens
        // a dialog, and the child hangs behind it. We do not restore the mode: another thread can start a child now.
        if (description.SuppressErrorDialogs)
        {
            SetErrorMode(GetErrorMode() | SEM_FAILCRITICALERRORS);
        }

        PROCESS_INFORMATION created{};
        const BOOL started = listSet && CreateProcessW(description.Program.c_str(), commandLine.data(), nullptr, nullptr, TRUE, flags,
                                                       nullptr, workingDirectory, &startup.StartupInfo, &created);
        const DWORD startError = GetLastError();
        DeleteProcThreadAttributeList(attributes);

        if (!started)
        {
            const bool missing = startError == ERROR_FILE_NOT_FOUND || startError == ERROR_PATH_NOT_FOUND;

            return std::unexpected(missing ? ProcessResult::ProgramNotFound : ProcessResult::StartFailed);
        }

        OwnedHandle process{ created.hProcess };
        OwnedHandle thread{ created.hThread };

        // the child starts suspended so that it is in the job before it can start a process of its own
        if (!AssignProcessToJobObject(job.Get(), process.Get()))
        {
            TerminateProcess(process.Get(), k_TerminatedExitCode);
            WaitForSingleObject(process.Get(), INFINITE);

            return std::unexpected(ProcessResult::JobFailed);
        }

        ResumeThread(thread.Get());

        std::unique_ptr<State> state = std::make_unique<State>();
        state->Process = std::move(process);
        state->Job = std::move(job);
        state->StdinWrite = std::move(handles.ParentStdin);
        state->StdoutRead = std::move(handles.ParentStdout);
        state->StderrRead = std::move(handles.ParentStderr);
        state->Id = created.dwProcessId;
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
    {}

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
        return state ? state->Id : 0u;
    }

    ProcessResult ChildProcess::WriteStdin(std::span<const std::byte> bytes)
    {
        if (!state || !state->StdinPiped)
        {
            return ProcessResult::StdinNotPiped;
        }

        size_t written = 0;

        while (written < bytes.size())
        {
            if (!state->StdinWrite.IsOpen())
            {
                return ProcessResult::StdinClosed;
            }

            const DWORD chunkBytes = static_cast<DWORD>(std::min(bytes.size() - written, k_MaxWriteChunkBytes));
            DWORD accepted = 0;

            // ERROR_NO_DATA or ERROR_BROKEN_PIPE: the child closed its end. Every other failure also means that no
            // more bytes can reach the child
            if (!WriteFile(state->StdinWrite.Get(), bytes.data() + written, chunkBytes, &accepted, nullptr))
            {
                state->StdinWrite.Close();

                return ProcessResult::StdinClosed;
            }

            written += accepted;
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
        return !state || WaitForSingleObject(state->Process.Get(), static_cast<DWORD>(timeout.count())) == WAIT_OBJECT_0;
    }

    std::expected<ChildExit, ProcessResult> ChildProcess::Wait()
    {
        if (!state || state->Waited)
        {
            return std::unexpected(ProcessResult::AlreadyWaited);
        }

        // a child that reads stdin until end of file never exits while we keep the pipe open
        CloseStdin();
        WaitForSingleObject(state->Process.Get(), INFINITE);

        DWORD exitCode = 0;
        GetExitCodeProcess(state->Process.Get(), &exitCode);

        if (state->StdoutReader.joinable())
        {
            state->StdoutReader.join();
        }

        if (state->StderrReader.joinable())
        {
            state->StderrReader.join();
        }

        state->Waited = true;

        ChildExit exit = std::move(state->Exit);
        exit.ExitCode = static_cast<int32_t>(exitCode);
        exit.PeakMemoryBytes = PeakMemoryOf(state->Job.Get());
        exit.Crashed = IsCrashExitCode(exitCode);
        exit.Terminated = state->TerminateCalled.load(std::memory_order_acquire) && exitCode == k_TerminatedExitCode;

        return exit;
    }

    void ChildProcess::Terminate() noexcept
    {
        if (state)
        {
            state->TerminateCalled.store(true, std::memory_order_release);
            TerminateJobObject(state->Job.Get(), k_TerminatedExitCode);
        }
    }

    ChildProcess::ChildProcess(std::unique_ptr<State> state) noexcept :
        state{ std::move(state) }
    {}

    void ChildProcess::waitAndDiscard() noexcept
    {
        if (state && !state->Waited)
        {
            (void)Wait();
        }
    }

    std::expected<std::filesystem::path, ProcessResult> FindOnPath(std::string_view program_name)
    {
        const DWORD listLength = GetEnvironmentVariableW(L"PATH", nullptr, 0);

        if (listLength == 0 || program_name.empty())
        {
            return std::unexpected(ProcessResult::ProgramNotFound);
        }

        std::wstring pathList(listLength, L'\0');
        const DWORD copied = GetEnvironmentVariableW(L"PATH", pathList.data(), listLength);
        pathList.resize(copied);

        std::filesystem::path fileName{ Widen(program_name) };

        if (!fileName.has_extension())
        {
            fileName += L".exe";
        }

        for (const auto entry : pathList | std::views::split(L';'))
        {
            std::wstring_view directory{ entry.begin(), entry.end() };

            // PATH may quote a directory that contains a ';'
            if (directory.size() >= 2 && directory.front() == L'"' && directory.back() == L'"')
            {
                directory = directory.substr(1, directory.size() - 2);
            }

            if (directory.empty())
            {
                continue;
            }

            const std::filesystem::path candidate = std::filesystem::path{ directory } / fileName;
            std::error_code fileError;

            if (std::filesystem::is_regular_file(candidate, fileError))
            {
                return candidate;
            }
        }

        return std::unexpected(ProcessResult::ProgramNotFound);
    }
}

namespace
{
    OwnedHandle::OwnedHandle(HANDLE handle) noexcept :
        handle{ handle == INVALID_HANDLE_VALUE ? nullptr : handle }
    {}

    OwnedHandle::OwnedHandle(OwnedHandle&& other) noexcept :
        handle{ std::exchange(other.handle, nullptr) }
    {}

    OwnedHandle& OwnedHandle::operator=(OwnedHandle&& other) noexcept
    {
        if (this != &other)
        {
            Close();
            handle = std::exchange(other.handle, nullptr);
        }

        return *this;
    }

    OwnedHandle::~OwnedHandle()
    {
        Close();
    }

    HANDLE OwnedHandle::Get() const noexcept
    {
        return handle;
    }

    bool OwnedHandle::IsOpen() const noexcept
    {
        return handle != nullptr;
    }

    void OwnedHandle::Close() noexcept
    {
        if (handle != nullptr)
        {
            CloseHandle(handle);
            handle = nullptr;
        }
    }

    bool IsValidDescription(const ChildProcessDescription& description) noexcept
    {
        return !description.Program.empty() && description.Stdin != StdinMode::Invalid && description.Stdout != OutputMode::Invalid &&
               description.Stderr != OutputMode::Invalid;
    }

    std::wstring Widen(std::string_view text)
    {
        if (text.empty())
        {
            return {};
        }

        const int32_t textLength = static_cast<int32_t>(text.size());
        const int32_t wideLength = MultiByteToWideChar(CP_UTF8, 0, text.data(), textLength, nullptr, 0);
        std::wstring wide(static_cast<size_t>(wideLength), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, text.data(), textLength, wide.data(), wideLength);

        return wide;
    }

    std::wstring BuildCommandLine(const std::filesystem::path& program, std::span<const std::string> arguments)
    {
        // the C runtime reads argv[0] up to the next quote with no escapes, and a file path cannot contain a quote
        std::wstring commandLine{ L"\"" };
        commandLine += program.native();
        commandLine += L"\"";

        for (const std::string& argument : arguments)
        {
            commandLine += L' ';
            AppendQuotedArgument(commandLine, Widen(argument));
        }

        return commandLine;
    }

    void AppendQuotedArgument(std::wstring& command_line, std::wstring_view argument)
    {
        const bool needsQuotes = argument.empty() || argument.find_first_of(L" \t\n\v\"") != std::wstring_view::npos;

        if (!needsQuotes)
        {
            command_line += argument;

            return;
        }

        // the C runtime's rules (CommandLineToArgvW agrees): backslashes are literal, except a run of them before a
        // quote, where each pair becomes one backslash. So a run before a quote or before the closing quote doubles
        command_line += L'"';
        int32_t backslashes = 0;

        for (const wchar_t character : argument)
        {
            if (character == L'\\')
            {
                ++backslashes;

                continue;
            }

            if (character == L'"')
            {
                command_line.append(static_cast<size_t>(backslashes * 2 + 1), L'\\');
            }
            else
            {
                command_line.append(static_cast<size_t>(backslashes), L'\\');
            }

            backslashes = 0;
            command_line += character;
        }

        command_line.append(static_cast<size_t>(backslashes * 2), L'\\');
        command_line += L'"';
    }

    OwnedHandle OpenInheritableNullDevice(DWORD access) noexcept
    {
        SECURITY_ATTRIBUTES inheritable{ .nLength = sizeof(SECURITY_ATTRIBUTES), .lpSecurityDescriptor = nullptr, .bInheritHandle = TRUE };

        return OwnedHandle{ CreateFileW(L"NUL", access, FILE_SHARE_READ | FILE_SHARE_WRITE, &inheritable, OPEN_EXISTING, 0, nullptr) };
    }

    ProcessResult MakeStdin(StdinMode mode, StandardHandles& handles) noexcept
    {
        if (mode == StdinMode::Empty)
        {
            handles.ChildStdin = OpenInheritableNullDevice(GENERIC_READ);

            return handles.ChildStdin.IsOpen() ? ProcessResult::Success : ProcessResult::PipeFailed;
        }

        HANDLE readEnd = nullptr;
        HANDLE writeEnd = nullptr;

        if (!CreatePipe(&readEnd, &writeEnd, nullptr, foundation::process::k_StdinPipeBytes))
        {
            return ProcessResult::PipeFailed;
        }

        handles.ChildStdin = OwnedHandle{ readEnd };
        handles.ParentStdin = OwnedHandle{ writeEnd };

        return SetHandleInformation(readEnd, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT) ? ProcessResult::Success : ProcessResult::PipeFailed;
    }

    ProcessResult MakeOutput(OutputMode mode, DWORD standard_handle, OwnedHandle& child_end, OwnedHandle& parent_end) noexcept
    {
        if (mode == OutputMode::Capture)
        {
            HANDLE readEnd = nullptr;
            HANDLE writeEnd = nullptr;

            if (!CreatePipe(&readEnd, &writeEnd, nullptr, k_OutputPipeBytes))
            {
                return ProcessResult::PipeFailed;
            }

            parent_end = OwnedHandle{ readEnd };
            child_end = OwnedHandle{ writeEnd };

            return SetHandleInformation(writeEnd, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT) ? ProcessResult::Success : ProcessResult::PipeFailed;
        }

        // the parent's own stream may be absent (a windowed app) or not inheritable, so we inherit a copy, or NUL
        if (mode == OutputMode::Inherit)
        {
            const HANDLE parentStream = GetStdHandle(standard_handle);
            HANDLE copy = nullptr;
            const HANDLE self = GetCurrentProcess();

            if (parentStream != nullptr && parentStream != INVALID_HANDLE_VALUE &&
                DuplicateHandle(self, parentStream, self, &copy, 0, TRUE, DUPLICATE_SAME_ACCESS))
            {
                child_end = OwnedHandle{ copy };

                return ProcessResult::Success;
            }
        }

        child_end = OpenInheritableNullDevice(GENERIC_WRITE);

        return child_end.IsOpen() ? ProcessResult::Success : ProcessResult::PipeFailed;
    }

    OwnedHandle CreateKillOnCloseJob(const ChildProcessDescription& description) noexcept
    {
        OwnedHandle job{ CreateJobObjectW(nullptr, nullptr) };

        if (!job.IsOpen())
        {
            return job;
        }

        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;

        if (description.MaxMemoryBytes > 0)
        {
            limits.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_JOB_MEMORY;
            limits.JobMemoryLimit = description.MaxMemoryBytes;
        }

        // Windows Error Reporting keeps a crashed process for about 4 seconds
        if (description.SuppressErrorDialogs)
        {
            limits.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
        }

        if (!SetInformationJobObject(job.Get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
        {
            job.Close();
        }

        return job;
    }

    bool IsCrashExitCode(DWORD exit_code) noexcept
    {
        // 0xC....... is an NTSTATUS error, and 0xE....... an exception of a program, such as an uncaught C++ exception.
        // exit(-1) is 0xFFFFFFFF, so the top two bits alone are not enough
        const DWORD severity = exit_code >> 28u;

        return severity == 0xCu || severity == 0xEu;
    }

    uint64_t PeakMemoryOf(HANDLE job) noexcept
    {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION usage{};
        const BOOL answered = QueryInformationJobObject(job, JobObjectExtendedLimitInformation, &usage, sizeof(usage), nullptr);

        return answered ? usage.PeakJobMemoryUsed : 0;
    }

    bool UsesParentConsole(const ChildProcessDescription& description) noexcept
    {
        return description.Stdout == OutputMode::Inherit || description.Stderr == OutputMode::Inherit;
    }

    void ReadUntilEnd(HANDLE pipe, CapturedOutput* output) noexcept
    {
        std::array<char, k_ReadChunkBytes> chunk{};

        // ReadFile fails with ERROR_BROKEN_PIPE when every write end has closed. A read of 0 bytes is a zero-length
        // write by the child, not the end
        while (true)
        {
            DWORD count = 0;

            if (!ReadFile(pipe, chunk.data(), k_ReadChunkBytes, &count, nullptr))
            {
                break;
            }

            const size_t room = foundation::process::k_MaxCapturedBytes - output->Bytes.size();
            const size_t kept = std::min(static_cast<size_t>(count), room);
            output->Bytes.append(chunk.data(), kept);

            if (kept < count)
            {
                output->Truncated = true;
            }
        }
    }
}
