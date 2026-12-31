#include "ToolRun.hpp"
#include "ChildWatchdog.hpp"
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "ScratchFolder.hpp"
#include "ToolKind.hpp"
#include "ToolTable.hpp"
#include "async/WorkerThreads.hpp"
#include "content/Key.hpp"
#include "io/TextFile.hpp"
#include "process/ChildProcess.hpp"
#include "timing/MonotonicClock.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <optional>
#include <string_view>
#include <system_error>
#include <utility>

namespace
{
    using foundation::process::ChildExit;
    using foundation::process::ChildProcess;
    using foundation::process::ChildProcessDescription;
    using foundation::process::OutputMode;
    using foundation::process::ProcessResult;
    using foundation::process::StdinMode;

    // How long a stop request can wait. The end of the child is seen at once.
    constexpr std::chrono::milliseconds k_LookInterval{ 20 };
    constexpr size_t k_MaxStderrInMessage = 2000;
    // STATUS_DLL_NOT_FOUND
    constexpr uint32_t k_MissingDllExitCode = 0xC0000135u;

    enum class ChildEnd : uint8_t
    {
        Invalid = 0,
        Finished,
        Failed,
        Crashed,
        TimedOut,
        Stopped,
        Refused,
    };

    struct Outcome
    {
        ChildEnd End{ ChildEnd::Invalid };
        std::string Problem;
        std::vector<cc::Artifact> Outputs;
        std::string Stdout;
    };

    // Everything that the worker needs. It may not call the Inputs, nor the Context except StopRequested().
    struct Job
    {
        std::filesystem::path Program;
        std::filesystem::path Folder;
        cc::ToolRun Run;
        cc::ChildProcessRules Rules;
        uint64_t MaxMemoryBytes{ 0 };
        const std::atomic<bool>* KindIsBroken{ nullptr };
        cc::Context* Stop{ nullptr };
    };

    // Deletes the folder and all that the child left in it.
    class RunFolder
    {
    public:
        explicit RunFolder(const std::filesystem::path& _path);
        ~RunFolder();
        RunFolder(const RunFolder&) = delete;
        RunFolder& operator=(const RunFolder&) = delete;

        [[nodiscard]] bool Exists() const noexcept;

    private:
        std::filesystem::path path;
        bool exists{ false };
    };

    // Returns the reason why the run cannot start, or nothing.
    [[nodiscard]] std::optional<std::string> ProblemOf(const cc::RunServices& services, const cc::ToolRun& run);
    [[nodiscard]] bool IsPlainFileName(std::string_view name);
    [[nodiscard]] std::filesystem::path PathOf(std::string_view utf8);
    [[nodiscard]] Outcome RunOnWorker(const Job& job);
    [[nodiscard]] Outcome RunChild(const Job& job);
    // Returns Invalid if the child ended by itself.
    [[nodiscard]] ChildEnd WatchChild(const Job& job, ChildProcess& child);
    [[nodiscard]] Outcome OutcomeOf(const Job& job, const ChildExit& exit);
    [[nodiscard]] Outcome ReadOutputs(const Job& job, const ChildExit& exit);
    [[nodiscard]] bool WriteFile(const std::filesystem::path& path, std::span<const std::byte> bytes);
    [[nodiscard]] std::string NameOf(const Job& job);
    [[nodiscard]] std::string EndOf(std::string_view text);
    [[nodiscard]] cc::DiagnosticCode CodeOf(ChildEnd end);
    [[nodiscard]] cc::ToolResult Fail(cc::Context& context, cc::DiagnosticCode code, std::string message);
}

namespace cc
{
    foundation::Task<ToolResult> RunTool(Context& context, const Artifact& tool, ToolRun run)
    {
        const RunServices& services = context.Services();
        const std::optional<std::string> problem = ProblemOf(services, run);

        if (problem.has_value())
        {
            co_return Fail(context, DiagnosticCode::ToolFailed, *problem);
        }

        const std::optional<foundation::content::BlobKey> key = ReadToolArtifact(tool);
        const std::filesystem::path* const program = key.has_value() ? services.Tools->FindProgram(*key) : nullptr;

        if (program == nullptr)
        {
            co_return Fail(context, DiagnosticCode::ToolNotReadable, "the input is not the output of a cc.Tool node");
        }

        Job job
        {
            .Program = *program,
            .Folder = services.Scratch->NextRunFolder(),
            .Run = std::move(run),
            .Rules = *services.ChildProcess,
            .MaxMemoryBytes = services.StatedRamBytes,
            .KindIsBroken = services.KindIsBroken,
            .Stop = &context,
        };

        const auto work = [&job]
        {
            return RunOnWorker(job);
        };

        Outcome outcome = co_await services.Workers->Run(work);

        if (outcome.End == ChildEnd::Finished)
        {
            co_return ToolResult
            {
                .Status = KindStatus::Succeeded,
                .Outputs = std::move(outcome.Outputs),
                .Stdout = std::move(outcome.Stdout),
            };
        }

        if (outcome.End == ChildEnd::Stopped)
        {
            co_return ToolResult{ .Status = KindStatus::Stopped };
        }

        if (outcome.End == ChildEnd::Refused)
        {
            context.NoteRefusal();
            co_return ToolResult{ .Status = KindStatus::Failed };
        }

        if (outcome.End == ChildEnd::Crashed || outcome.End == ChildEnd::TimedOut)
        {
            context.NoteChildCrash();
        }

        co_return Fail(context, CodeOf(outcome.End), std::move(outcome.Problem));
    }
}

namespace
{
    RunFolder::RunFolder(const std::filesystem::path& _path) :
        path{ _path }
    {
        std::error_code error;
        exists = std::filesystem::create_directories(path, error);
    }

    RunFolder::~RunFolder()
    {
        // ScratchFolder tries again if a virus scanner has a file open.
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }

    bool RunFolder::Exists() const noexcept
    {
        return exists;
    }

    std::optional<std::string> ProblemOf(const cc::RunServices& services, const cc::ToolRun& run)
    {
        if (services.ChildProcess == nullptr)
        {
            return "only a kind that states ChildProcess can start a program";
        }

        if (services.Tools == nullptr || services.Scratch == nullptr || services.Workers == nullptr)
        {
            return "a program needs Executor::UseTools() and Executor::UseWorkers()";
        }

        if (services.StatedRamBytes == 0)
        {
            return "RamBytes() of the kind returned 0, and it is the memory limit of the program";
        }

        for (const cc::ToolInputFile& input : run.InputFiles)
        {
            if (!IsPlainFileName(input.Name))
            {
                return std::format("the input file \"{}\" is not a plain file name", input.Name);
            }
        }

        for (const std::string& output : run.OutputFiles)
        {
            if (!IsPlainFileName(output))
            {
                return std::format("the output file \"{}\" is not a plain file name", output);
            }
        }

        return std::nullopt;
    }

    bool IsPlainFileName(std::string_view name)
    {
        // A ':' would name a drive or a stream.
        return !name.empty() && name != "." && name != ".." && name.find_first_of("/\\:") == std::string_view::npos;
    }

    std::filesystem::path PathOf(std::string_view utf8)
    {
        return std::filesystem::path{ std::u8string{ utf8.begin(), utf8.end() } };
    }

    Outcome RunOnWorker(const Job& job)
    {
        // Many runs can wait for a worker, and all of them passed the check of the executor before the first crash.
        if (job.KindIsBroken->load(std::memory_order_relaxed))
        {
            return Outcome{ .End = ChildEnd::Refused };
        }

        if (job.Stop->StopRequested())
        {
            return Outcome{ .End = ChildEnd::Stopped };
        }

        const RunFolder folder{ job.Folder };

        if (!folder.Exists())
        {
            return Outcome{ .End = ChildEnd::Failed, .Problem = "the working folder of the program cannot be made" };
        }

        for (const cc::ToolInputFile& input : job.Run.InputFiles)
        {
            if (!WriteFile(job.Folder / PathOf(input.Name), input.Bytes))
            {
                return Outcome
                {
                    .End = ChildEnd::Failed,
                    .Problem = std::format("the input file \"{}\" of {} cannot be written", input.Name, NameOf(job)),
                };
            }
        }

        return RunChild(job);
    }

    Outcome RunChild(const Job& job)
    {
        const ChildProcessDescription description
        {
            .Program = job.Program,
            .Arguments = job.Run.Arguments,
            .WorkingDirectory = job.Folder,
            // A write to stdin could block behind a child that hangs, and no watchdog would run.
            .Stdin = StdinMode::Empty,
            .Stdout = OutputMode::Capture,
            .Stderr = OutputMode::Capture,
            .MaxMemoryBytes = job.MaxMemoryBytes,
            .SuppressErrorDialogs = true,
        };
        std::expected<ChildProcess, ProcessResult> child = ChildProcess::Start(description);

        if (!child.has_value())
        {
            return Outcome
            {
                .End = ChildEnd::Failed,
                .Problem = std::format("{} did not start: {}", NameOf(job),
                                       foundation::process::ToString(child.error())),
            };
        }

        const ChildEnd forced = WatchChild(job, *child);
        // Also after a normal end: a process that the child left behind would keep the pipes open, and Wait would hang.
        child->Terminate();
        const std::expected<ChildExit, ProcessResult> exit = child->Wait();

        if (forced == ChildEnd::Stopped)
        {
            return Outcome{ .End = ChildEnd::Stopped };
        }

        if (forced == ChildEnd::TimedOut)
        {
            return Outcome
            {
                .End = ChildEnd::TimedOut,
                .Problem = std::format("{} was ended after {} seconds, the limit of the kind{}", NameOf(job),
                                       job.Rules.TimeoutSeconds, EndOf(exit->Stderr.Bytes)),
            };
        }

        return OutcomeOf(job, *exit);
    }

    ChildEnd WatchChild(const Job& job, ChildProcess& child)
    {
        cc::detail::ChildWatchdog watchdog{ job.Rules.TimeoutSeconds, foundation::MonotonicNanoseconds() };

        while (!child.ExitsWithin(k_LookInterval))
        {
            if (job.Stop->StopRequested())
            {
                return ChildEnd::Stopped;
            }

            if (watchdog.IsOver(foundation::MonotonicNanoseconds()))
            {
                return ChildEnd::TimedOut;
            }
        }

        return ChildEnd::Invalid;
    }

    Outcome OutcomeOf(const Job& job, const ChildExit& exit)
    {
        if (!exit.Crashed && exit.ExitCode == 0)
        {
            return ReadOutputs(job, exit);
        }

        const uint32_t code = static_cast<uint32_t>(exit.ExitCode);
        std::string problem = exit.Crashed ? std::format("{} crashed with 0x{:08X}", NameOf(job), code)
                                           : std::format("{} reported an error, exit code {}",
                                                         NameOf(job), exit.ExitCode);

        if (code == k_MissingDllExitCode)
        {
            problem += ": a DLL is missing";
        }

        if (exit.PeakMemoryBytes >= job.MaxMemoryBytes)
        {
            problem += std::format(". It reached its memory limit of {} MB, which is RamBytes() of the kind",
                                   job.MaxMemoryBytes >> 20u);
        }

        problem += EndOf(exit.Stderr.Bytes);

        return Outcome{ .End = exit.Crashed ? ChildEnd::Crashed : ChildEnd::Failed, .Problem = std::move(problem) };
    }

    Outcome ReadOutputs(const Job& job, const ChildExit& exit)
    {
        if (exit.Stdout.Truncated)
        {
            return Outcome
            {
                .End = ChildEnd::Failed,
                .Problem = std::format("{} wrote more than {} MB to stdout: use an output file", NameOf(job),
                                       foundation::process::k_MaxCapturedBytes >> 20u),
            };
        }

        Outcome outcome{ .End = ChildEnd::Finished, .Stdout = exit.Stdout.Bytes };

        for (const std::string& name : job.Run.OutputFiles)
        {
            std::optional<std::vector<std::byte>> bytes = foundation::io::ReadBinaryFile(job.Folder / PathOf(name));

            if (!bytes.has_value())
            {
                return Outcome
                {
                    .End = ChildEnd::Failed,
                    .Problem = std::format("{} reported success, and did not write \"{}\"{}", NameOf(job), name,
                                           EndOf(exit.Stderr.Bytes)),
                };
            }

            outcome.Outputs.push_back(cc::Artifact{ .Kind = cc::ArtifactKind::CpuBytes, .Bytes = std::move(*bytes) });
        }

        return outcome;
    }

    bool WriteFile(const std::filesystem::path& path, std::span<const std::byte> bytes)
    {
        std::ofstream file{ path, std::ios::binary };
        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        file.close();

        return !file.fail();
    }

    std::string NameOf(const Job& job)
    {
        const std::u8string name = job.Program.filename().u8string();

        return std::format("\"{}\"", std::string_view{ reinterpret_cast<const char*>(name.data()), name.size() });
    }

    std::string EndOf(std::string_view text)
    {
        const std::string_view end = text.substr(text.size() - std::min(text.size(), k_MaxStderrInMessage));

        return end.empty() ? std::string{} : std::format(". Its last messages:\n{}", end);
    }

    cc::DiagnosticCode CodeOf(ChildEnd end)
    {
        switch (end)
        {
        case ChildEnd::Crashed:
            return cc::DiagnosticCode::ToolCrashed;
        case ChildEnd::TimedOut:
            return cc::DiagnosticCode::ToolTimedOut;
        default:
            return cc::DiagnosticCode::ToolFailed;
        }
    }

    cc::ToolResult Fail(cc::Context& context, cc::DiagnosticCode code, std::string message)
    {
        context.Report(cc::Diagnostic{ .Level = cc::Severity::Error, .Code = code, .Message = std::move(message) });

        return cc::ToolResult{ .Status = cc::KindStatus::Failed };
    }
}
