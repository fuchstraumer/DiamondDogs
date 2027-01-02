#include "process/ChildProcess.hpp"
#include "process/ProcessIdentity.hpp"
#include <gtest/gtest.h>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <future>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace
{
    using foundation::process::ChildExit;
    using foundation::process::ChildProcess;
    using foundation::process::ChildProcessDescription;
    using foundation::process::FindOnPath;
    using foundation::process::k_MaxCapturedBytes;
    using foundation::process::OutputMode;
    using foundation::process::ProcessResult;
    using foundation::process::StdinMode;

    constexpr std::chrono::seconds k_Deadline{ 30 };
    constexpr std::chrono::milliseconds k_PollInterval{ 10 };
    constexpr size_t k_RoundTripBytes = size_t{ 1u } << 20u;
    constexpr size_t k_FloodBytes = size_t{ 16u } << 20u;
    constexpr int32_t k_AllocationRefusedExitCode = 102;
    constexpr uint64_t k_Megabyte = uint64_t{ 1u } << 20u;

    struct WatchedRun
    {
        ProcessResult Write{ ProcessResult::Invalid };
        std::expected<ChildExit, ProcessResult> Exit{ std::unexpected(ProcessResult::Invalid) };
        bool Hung{ false };
    };

    [[nodiscard]] ChildProcessDescription HelperDescription(
        std::vector<std::string> arguments,
        StdinMode stdin_mode,
        OutputMode output_mode);
    [[nodiscard]] std::vector<std::byte> PatternBytes(size_t byte_count);
    [[nodiscard]] ChildExit RunWithMemoryLimit(std::vector<std::string> arguments, uint64_t max_memory_bytes);
    [[nodiscard]] WatchedRun RunWithWatchdog(ChildProcess& child, std::span<const std::byte> stdin_bytes);
    [[nodiscard]] std::string_view AsText(std::span<const std::byte> bytes) noexcept;
} // namespace

TEST(ChildProcessTest, StdinBytesComeBackOnStdout)
{
    std::expected<ChildProcess, ProcessResult> child =
        ChildProcess::Start(HelperDescription({ "echo" }, StdinMode::Pipe, OutputMode::Capture));
    ASSERT_TRUE(child.has_value()) << ToString(child.error());

    const std::vector<std::byte> bytes = PatternBytes(k_RoundTripBytes);
    const WatchedRun run = RunWithWatchdog(*child, bytes);

    ASSERT_FALSE(run.Hung);
    ASSERT_EQ(run.Write, ProcessResult::Success);
    ASSERT_TRUE(run.Exit.has_value());
    EXPECT_EQ(run.Exit->ExitCode, 0);
    EXPECT_FALSE(run.Exit->Stdout.Truncated);
    EXPECT_TRUE(run.Exit->Stdout.Bytes == AsText(bytes)) << "the bytes changed on the way through";
}

TEST(ChildProcessTest, AChildThatFillsStderrWhileWeFillStdinDoesNotDeadlock)
{
    const std::string floodBytes = std::to_string(k_FloodBytes);
    std::expected<ChildProcess, ProcessResult> child =
        ChildProcess::Start(HelperDescription({ "stderr-then-echo", floodBytes }, StdinMode::Pipe, OutputMode::Capture));
    ASSERT_TRUE(child.has_value()) << ToString(child.error());

    const std::vector<std::byte> bytes = PatternBytes(k_FloodBytes);
    const WatchedRun run = RunWithWatchdog(*child, bytes);

    ASSERT_FALSE(run.Hung) << "stdin and stderr blocked each other";
    ASSERT_EQ(run.Write, ProcessResult::Success);
    ASSERT_TRUE(run.Exit.has_value());
    EXPECT_EQ(run.Exit->ExitCode, 0);
    EXPECT_EQ(run.Exit->Stderr.Bytes.size(), k_MaxCapturedBytes);
    EXPECT_TRUE(run.Exit->Stderr.Truncated);
    EXPECT_EQ(run.Exit->Stdout.Bytes.size(), k_MaxCapturedBytes);
    EXPECT_TRUE(run.Exit->Stdout.Truncated);
    EXPECT_TRUE(run.Exit->Stdout.Bytes == AsText(std::span{ bytes }.first(k_MaxCapturedBytes)));
}

TEST(ChildProcessTest, WaitClosesStdinSoThatAReaderOfStdinFinishes)
{
    std::expected<ChildProcess, ProcessResult> child =
        ChildProcess::Start(HelperDescription({ "echo" }, StdinMode::Pipe, OutputMode::Capture));
    ASSERT_TRUE(child.has_value()) << ToString(child.error());

    const WatchedRun run = RunWithWatchdog(*child, {});

    ASSERT_FALSE(run.Hung) << "Wait did not close stdin";
    ASSERT_TRUE(run.Exit.has_value());
    EXPECT_EQ(run.Exit->ExitCode, 0);
    EXPECT_TRUE(run.Exit->Stdout.Bytes.empty());
}

TEST(ChildProcessTest, TheExitCodeComesBack)
{
    std::expected<ChildProcess, ProcessResult> child =
        ChildProcess::Start(HelperDescription({ "exit", "7" }, StdinMode::Empty, OutputMode::Discard));
    ASSERT_TRUE(child.has_value()) << ToString(child.error());

    const std::expected<ChildExit, ProcessResult> exit = child->Wait();

    ASSERT_TRUE(exit.has_value());
    EXPECT_EQ(exit->ExitCode, 7);
    EXPECT_FALSE(exit->Terminated);
}

TEST(ChildProcessTest, ACrashIsToldFromAnErrorExitAndStillPrintsItsReport)
{
    ChildProcessDescription description = HelperDescription({ "crash" }, StdinMode::Empty, OutputMode::Capture);
    description.SuppressErrorDialogs = true;
    std::expected<ChildProcess, ProcessResult> crashing = ChildProcess::Start(description);
    description.Arguments = { "exit", "255" };
    std::expected<ChildProcess, ProcessResult> failing = ChildProcess::Start(description);
    ASSERT_TRUE(crashing.has_value() && failing.has_value());

    const std::expected<ChildExit, ProcessResult> crash = crashing->Wait();
    const std::expected<ChildExit, ProcessResult> error = failing->Wait();
    ASSERT_TRUE(crash.has_value() && error.has_value());

    EXPECT_TRUE(crash->Crashed);
    EXPECT_NE(crash->Stderr.Bytes.find("=== crash: access violation"), std::string::npos) << crash->Stderr.Bytes;
    EXPECT_FALSE(error->Crashed);
    EXPECT_EQ(error->ExitCode, 255);
}

TEST(ChildProcessTest, ExitsWithinWaitsAtMostForTheTimeout)
{
    std::expected<ChildProcess, ProcessResult> slow =
        ChildProcess::Start(HelperDescription({ "sleep", "60" }, StdinMode::Empty, OutputMode::Discard));
    std::expected<ChildProcess, ProcessResult> quick =
        ChildProcess::Start(HelperDescription({ "exit", "7" }, StdinMode::Empty, OutputMode::Discard));
    ASSERT_TRUE(slow.has_value() && quick.has_value());

    EXPECT_FALSE(slow->ExitsWithin(std::chrono::milliseconds{ 20 }));
    EXPECT_TRUE(quick->ExitsWithin(k_Deadline));
    slow->Terminate();
    EXPECT_TRUE(slow->ExitsWithin(k_Deadline));

    const std::expected<ChildExit, ProcessResult> exit = quick->Wait();
    ASSERT_TRUE(exit.has_value());
    EXPECT_EQ(exit->ExitCode, 7);
}

TEST(ChildProcessTest, AnAllocationAboveTheMemoryLimitFailsInTheChild)
{
    const ChildExit refused = RunWithMemoryLimit({ "allocate", "400" }, 300 * k_Megabyte);
    EXPECT_EQ(refused.ExitCode, k_AllocationRefusedExitCode);

    const ChildExit fits = RunWithMemoryLimit({ "allocate", "64" }, 512 * k_Megabyte);
    EXPECT_EQ(fits.ExitCode, 0);
}

TEST(ChildProcessTest, ThePeakMemoryComesBackWithNoLimit)
{
    const ChildExit exit = RunWithMemoryLimit({ "allocate", "128" }, 0u);
    EXPECT_EQ(exit.ExitCode, 0);
    EXPECT_GE(exit.PeakMemoryBytes, 128 * k_Megabyte);
}

TEST(ChildProcessTest, ArgumentsWithSpacesQuotesAndBackslashesArriveUnchanged)
{
    const std::vector<std::string> arguments
    {
        "plain",
        "two words",
        "quote\"inside",
        "trailing\\",
        "trailing space\\ ",
        "slashes\\\\\"then quote",
        "/usr/local/share/dir/",
        "",
        "tab\there",
        "\"",
    };

    std::vector<std::string> helperArguments{ "args" };
    helperArguments.insert(helperArguments.end(), arguments.begin(), arguments.end());

    std::expected<ChildProcess, ProcessResult> child =
        ChildProcess::Start(HelperDescription(helperArguments, StdinMode::Empty, OutputMode::Capture));
    ASSERT_TRUE(child.has_value()) << ToString(child.error());

    const std::expected<ChildExit, ProcessResult> exit = child->Wait();
    ASSERT_TRUE(exit.has_value());

    std::string expected;

    for (const std::string& argument : arguments)
    {
        expected += argument;
        expected += '\0';
    }

    EXPECT_EQ(exit->ExitCode, 0);
    EXPECT_EQ(exit->Stdout.Bytes, expected);
}

TEST(CrashReportTest, AFaultPrintsTheReportAndKeepsTheOutputBeforeIt)
{
    std::expected<ChildProcess, ProcessResult> child =
        ChildProcess::Start(HelperDescription({ "crash" }, StdinMode::Empty, OutputMode::Capture));
    ASSERT_TRUE(child.has_value()) << ToString(child.error());

    const std::expected<ChildExit, ProcessResult> exit = child->Wait();
    ASSERT_TRUE(exit.has_value());

    const std::string& report = exit->Stderr.Bytes;

    EXPECT_EQ(exit->ExitCode, 128 + SIGSEGV);
    EXPECT_TRUE(exit->Crashed);
    EXPECT_NE(exit->Stdout.Bytes.find("written before the crash"), std::string::npos) << "stdout was lost";
    EXPECT_NE(report.find("=== crash: access violation"), std::string::npos) << report;
    EXPECT_NE(report.find("stack:"), std::string::npos) << report;
    EXPECT_NE(report.find("=== end of crash report ==="), std::string::npos) << report;
}

TEST(CrashReportTest, AnUncaughtExceptionPrintsItsMessage)
{
    std::expected<ChildProcess, ProcessResult> child =
        ChildProcess::Start(HelperDescription({ "throw" }, StdinMode::Empty, OutputMode::Capture));
    ASSERT_TRUE(child.has_value()) << ToString(child.error());

    const std::expected<ChildExit, ProcessResult> exit = child->Wait();
    ASSERT_TRUE(exit.has_value());

    const std::string& report = exit->Stderr.Bytes;

    EXPECT_NE(exit->ExitCode, 0);
    EXPECT_NE(report.find("=== uncaught exception"), std::string::npos) << report;
    EXPECT_NE(report.find("runtime_error"), std::string::npos) << report;
    EXPECT_NE(report.find("thrown and never caught"), std::string::npos) << report;
}

TEST(ChildProcessTest, TheChildRunsInTheWorkingDirectoryThatWeChose)
{
    const std::filesystem::path directory = std::filesystem::temp_directory_path();
    ChildProcessDescription description = HelperDescription({ "cwd" }, StdinMode::Empty, OutputMode::Capture);
    description.WorkingDirectory = directory;

    std::expected<ChildProcess, ProcessResult> child = ChildProcess::Start(description);
    ASSERT_TRUE(child.has_value()) << ToString(child.error());

    const std::expected<ChildExit, ProcessResult> exit = child->Wait();
    ASSERT_TRUE(exit.has_value());

    EXPECT_TRUE(std::filesystem::equivalent(std::filesystem::path{ exit->Stdout.Bytes }, directory))
        << exit->Stdout.Bytes;
}

TEST(ChildProcessTest, TerminateEndsAChildThatNeverExitsByItself)
{
    std::expected<ChildProcess, ProcessResult> child =
        ChildProcess::Start(HelperDescription({ "sleep", "60" }, StdinMode::Empty, OutputMode::Discard));
    ASSERT_TRUE(child.has_value()) << ToString(child.error());

    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    child->Terminate();
    const std::expected<ChildExit, ProcessResult> exit = child->Wait();
    const std::chrono::steady_clock::duration elapsed = std::chrono::steady_clock::now() - start;

    ASSERT_TRUE(exit.has_value());
    EXPECT_TRUE(exit->Terminated);
    EXPECT_LT(elapsed, k_Deadline);
}

TEST(ChildProcessTest, TheParentDeathSignalKillsTheGrandchildWhenItsParentDies)
{
    const std::filesystem::path pidFile =
        std::filesystem::temp_directory_path() / std::format("child_process_test_{}.pid", ::getpid());
    std::error_code ignored;
    std::filesystem::remove(pidFile, ignored);

    std::expected<ChildProcess, ProcessResult> parent =
        ChildProcess::Start(HelperDescription({ "parent", pidFile.string() }, StdinMode::Empty, OutputMode::Discard));
    ASSERT_TRUE(parent.has_value()) << ToString(parent.error());

    const std::chrono::steady_clock::time_point giveUp = std::chrono::steady_clock::now() + k_Deadline;

    while (!std::filesystem::exists(pidFile) && std::chrono::steady_clock::now() < giveUp)
    {
        std::this_thread::sleep_for(k_PollInterval);
    }

    ASSERT_TRUE(std::filesystem::exists(pidFile)) << "the parent did not start its child";

    uint32_t grandchildId = 0u;

    {
        std::ifstream file{ pidFile };
        file >> grandchildId;
    }

    std::filesystem::remove(pidFile, ignored);
    ASSERT_GT(grandchildId, 0u);

    // Kill only the direct parent PID (not the process group) so PR_SET_PDEATHSIG kills the grandchild.
    ASSERT_EQ(::kill(static_cast<pid_t>(parent->ProcessId()), SIGKILL), 0);

    bool grandchildGone = false;
    const std::chrono::steady_clock::time_point grandchildDeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds{ 10 };

    while (std::chrono::steady_clock::now() < grandchildDeadline)
    {
        if (!std::filesystem::exists(std::format("/proc/{}/stat", grandchildId)))
        {
            grandchildGone = true;
            break;
        }

        std::ifstream statFile{ std::format("/proc/{}/stat", grandchildId) };
        std::string line;
        std::getline(statFile, line);
        const size_t closeParen = line.rfind(')');

        if (closeParen != std::string::npos && closeParen + 2u < line.size() &&
            (line[closeParen + 2u] == 'Z' || line[closeParen + 2u] == 'X'))
        {
            grandchildGone = true;
            break;
        }

        std::this_thread::sleep_for(k_PollInterval);
    }

    EXPECT_TRUE(grandchildGone) << "the grandchild outlived its parent";

    const std::expected<ChildExit, ProcessResult> exit = parent->Wait();
    ASSERT_TRUE(exit.has_value());
    EXPECT_EQ(exit->ExitCode, 128 + SIGKILL);
    EXPECT_FALSE(exit->Terminated);
}

TEST(ChildProcessTest, WritingToAChildThatExitedReportsStdinClosed)
{
    std::expected<ChildProcess, ProcessResult> child =
        ChildProcess::Start(HelperDescription({ "exit", "0" }, StdinMode::Pipe, OutputMode::Discard));
    ASSERT_TRUE(child.has_value()) << ToString(child.error());

    const std::vector<std::byte> bytes = PatternBytes(k_FloodBytes);
    const WatchedRun run = RunWithWatchdog(*child, bytes);

    ASSERT_FALSE(run.Hung);
    EXPECT_EQ(run.Write, ProcessResult::StdinClosed);
    ASSERT_TRUE(run.Exit.has_value());
    EXPECT_EQ(run.Exit->ExitCode, 0);
}

TEST(ChildProcessTest, StartRefusesADescriptionWithAnUnsetStream)
{
    ChildProcessDescription description = HelperDescription({ "echo" }, StdinMode::Pipe, OutputMode::Capture);
    description.Stderr = OutputMode::Invalid;

    const std::expected<ChildProcess, ProcessResult> child = ChildProcess::Start(description);

    ASSERT_FALSE(child.has_value());
    EXPECT_EQ(child.error(), ProcessResult::InvalidDescription);
}

TEST(ChildProcessTest, StartReportsAMissingProgram)
{
    ChildProcessDescription description = HelperDescription({ "echo" }, StdinMode::Pipe, OutputMode::Capture);
    description.Program = description.Program.parent_path() / "no_such_program";

    const std::expected<ChildProcess, ProcessResult> child = ChildProcess::Start(description);

    ASSERT_FALSE(child.has_value());
    EXPECT_EQ(child.error(), ProcessResult::ProgramNotFound);
}

TEST(ChildProcessTest, WriteStdinRefusesAChildWithNoStdinPipe)
{
    std::expected<ChildProcess, ProcessResult> child =
        ChildProcess::Start(HelperDescription({ "exit", "0" }, StdinMode::Empty, OutputMode::Discard));
    ASSERT_TRUE(child.has_value()) << ToString(child.error());

    const std::vector<std::byte> bytes = PatternBytes(16u);
    EXPECT_EQ(child->WriteStdin(bytes), ProcessResult::StdinNotPiped);
}

TEST(ChildProcessTest, WaitWorksOnce)
{
    std::expected<ChildProcess, ProcessResult> child =
        ChildProcess::Start(HelperDescription({ "exit", "0" }, StdinMode::Empty, OutputMode::Discard));
    ASSERT_TRUE(child.has_value()) << ToString(child.error());

    ASSERT_TRUE(child->Wait().has_value());

    const std::expected<ChildExit, ProcessResult> again = child->Wait();
    ASSERT_FALSE(again.has_value());
    EXPECT_EQ(again.error(), ProcessResult::AlreadyWaited);
}

TEST(ChildProcessTest, FindOnPathFindsTheCommandProcessorAndNotANameThatDoesNotExist)
{
    const std::expected<std::filesystem::path, ProcessResult> found = FindOnPath("sh");
    const std::expected<std::filesystem::path, ProcessResult> missing = FindOnPath("no_such_program_on_any_path");

    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->filename(), std::filesystem::path{ "sh" });
    EXPECT_TRUE(std::filesystem::is_regular_file(*found));
    ASSERT_FALSE(missing.has_value());
    EXPECT_EQ(missing.error(), ProcessResult::ProgramNotFound);
}

TEST(ProcessIdentityTest, AnEndedProcessAndAReusedIdAreNotRunning)
{
    using foundation::process::CurrentProcess;
    using foundation::process::IsRunning;
    using foundation::process::ProcessIdentity;

    const ProcessIdentity self = CurrentProcess();
    EXPECT_NE(self.StartTime, 0u);
    EXPECT_TRUE(IsRunning(self));
    EXPECT_FALSE(IsRunning(ProcessIdentity{ .Id = 0u, .StartTime = 0u }));
    EXPECT_FALSE(IsRunning(ProcessIdentity{ .Id = self.Id, .StartTime = 0u }));
    EXPECT_FALSE(IsRunning(ProcessIdentity{ .Id = self.Id, .StartTime = self.StartTime - 1u }));

    std::expected<ChildProcess, ProcessResult> child =
        ChildProcess::Start(HelperDescription({ "exit", "0" }, StdinMode::Empty, OutputMode::Discard));
    ASSERT_TRUE(child.has_value()) << ToString(child.error());
    const uint32_t id = child->ProcessId();
    ASSERT_TRUE(child->Wait().has_value());
    EXPECT_FALSE(IsRunning(ProcessIdentity{ .Id = id, .StartTime = self.StartTime }));
}

namespace
{
    ChildProcessDescription HelperDescription(
        std::vector<std::string> arguments,
        StdinMode stdin_mode,
        OutputMode output_mode)
    {
        return ChildProcessDescription
        {
            .Program = std::filesystem::path{ CHILD_PROCESS_HELPER_PATH },
            .Arguments = std::move(arguments),
            .WorkingDirectory = {},
            .Stdin = stdin_mode,
            .Stdout = output_mode,
            .Stderr = output_mode,
        };
    }

    ChildExit RunWithMemoryLimit(std::vector<std::string> arguments, uint64_t max_memory_bytes)
    {
        ChildProcessDescription description =
            HelperDescription(std::move(arguments), StdinMode::Empty, OutputMode::Discard);
        description.MaxMemoryBytes = max_memory_bytes;
        std::expected<ChildProcess, ProcessResult> child = ChildProcess::Start(description);

        if (!child)
        {
            ADD_FAILURE() << ToString(child.error());
            return ChildExit{};
        }

        return child->Wait().value_or(ChildExit{});
    }

    std::vector<std::byte> PatternBytes(size_t byte_count)
    {
        std::vector<std::byte> bytes(byte_count);

        for (size_t index = 0u; index < byte_count; ++index)
        {
            bytes[index] = static_cast<std::byte>((index * 31u) % 251u);
        }

        return bytes;
    }

    WatchedRun RunWithWatchdog(ChildProcess& child, std::span<const std::byte> stdin_bytes)
    {
        WatchedRun run{};

        const auto writeThenWait = [&child, stdin_bytes, &run]()
        {
            run.Write = stdin_bytes.empty() ? ProcessResult::Success : child.WriteStdin(stdin_bytes);
            run.Exit = child.Wait();
        };

        std::future<void> work = std::async(std::launch::async, writeThenWait);

        if (work.wait_for(k_Deadline) == std::future_status::timeout)
        {
            run.Hung = true;
            child.Terminate();
        }

        work.get();

        return run;
    }

    std::string_view AsText(std::span<const std::byte> bytes) noexcept
    {
        return std::string_view{ reinterpret_cast<const char*>(bytes.data()), bytes.size() };
    }
} // namespace
