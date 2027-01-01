# foundation::process: Child Processes and Crash Reports

`ChildProcess` spawns a program without a shell, writes to its stdin pipe, captures stdout and stderr, and waits for exit. Only `src/process/ChildProcessWin32.cpp` touches Win32. Consumers include `VideoEncode` (muxing and raw frame piping into ffmpeg) and its tests.

```cpp
const std::expected<std::filesystem::path, ProcessResult> ffmpeg = FindOnPath("ffmpeg");

const ChildProcessDescription description
{
    .Program = *ffmpeg,
    .Arguments = { "-v", "error", "-y", "-f", "hevc", "-i", "pipe:0", "-c", "copy", "out.mp4" },
    .WorkingDirectory = {},
    .Stdin = StdinMode::Pipe,
    .Stdout = OutputMode::Discard,
    .Stderr = OutputMode::Capture,
};

std::expected<ChildProcess, ProcessResult> mux = ChildProcess::Start(description);
const ProcessResult written = mux->WriteStdin(bitstream);
const std::expected<ChildExit, ProcessResult> exit = mux->Wait();
```

## Rules

- **No shell.** `Start` quotes each argument using CRT / `CommandLineToArgvW` rules so spaces, quotes, and trailing backslashes pass through unchanged. `Start` does not search `PATH`; call `FindOnPath` once and pass the full path.
- **Explicit stream modes.** `Invalid` is the zero value of each mode enum; `Start` rejects it.
- **Blocking stdin writes.** `WriteStdin` blocks until every byte enters the pipe. The stdin pipe buffer is `k_StdinPipeBytes` (1 MiB) to reduce context switches on multi-megabyte frames. Do not call `WriteStdin` from a render thread.
- **Closing stdin on wait.** `Wait` closes stdin before joining so children reading until EOF can exit. Call `Wait` once.
- **Destructor behavior.** The destructor closes stdin and waits without killing the child (killing a muxer leaves an unindexed MP4 without a `moov` atom). Call `Terminate`, then `Wait`, to abort a child.
- **Capture cap.** Each captured stream retains at most `k_MaxCapturedBytes` (4 MiB). Excess bytes are discarded with `Truncated` set while the reader continues draining the pipe so the child never blocks.

## Deadlock Prevention

A child writing heavily to stderr while the parent writes to stdin can deadlock if either pipe fills while the other goes unread. Each captured stream owns a dedicated reader thread from `Start` to `Wait`. Each thread writes only to its own `CapturedOutput`, which `Wait` reads after joining (ownership handoff, no lock). `ChildProcessTest.AChildThatFillsStderrWhileWeFillStdinDoesNotDeadlock` validates this with 16 MiB in each direction.

## Job Object

`Start` places each child in a kill-on-close job object so children terminate automatically if the parent crashes. The child starts suspended and resumes only after job assignment so it cannot escape the job. `Terminate` closes the job, killing the entire process tree. Because the job handle is immutable from `Start` until destruction, a watchdog thread can call `Terminate` concurrently with `Wait` or `WriteStdin`.

## Memory Limit

`MaxMemoryBytes` caps total committed memory across the child and its descendants (`0` means unlimited). Exceeding the limit causes allocations inside the child to fail; the parent observes only the exit code.

`ChildExit::PeakMemoryBytes` reports peak committed memory with or without a limit. After a refused allocation, peak committed memory can slightly exceed the limit (160 KiB observed) because Windows counts part of the failed request.

## Crashes and Error Dialogs

- `ChildExit::Crashed` is true for an NTSTATUS error code (`0xC.......`) and for an uncaught exception code (`0xE.......`). `exit(-1)` is `0xFFFFFFFF` and is not a crash. `abort()` in a Debug CRT exits with 3, which nobody can tell from an error exit.
- `SuppressErrorDialogs` is for a child that runs unattended. Without it, a missing DLL opens a dialog, and the child hangs until somebody clicks. Windows Error Reporting also keeps a crashed child alive for about 4 seconds. The option sets `SEM_FAILCRITICALERRORS` for this whole process and does not restore it, because a child inherits the mode of the process.
- `ExitsWithin(timeout)` waits for a limited time, so that one thread can wait for the child and also watch a clock. Call `Wait` afterwards.

## Handle Inheritance and Console

`Start` uses `PROC_THREAD_ATTRIBUTE_HANDLE_LIST` to pass only the three standard handles. Without this, concurrent child spawns on another thread could inherit our pipe ends and prevent EOF.

Children with no `Inherit` stream start with `CREATE_NO_WINDOW` to avoid flashing a console window from GUI parents.

## Crash Report

`InstallCrashReport()` (`CrashReport.hpp`) installs handlers that print a crash report to stderr before termination. Call it once at the start of `main`. `HeadlessBoot` and `PlanetContinuumSphere` call it.

- **Structured faults** (access violation, stack overflow, divide by zero): prints the exception code and name, faulting address (and read/write target for access violations), and up to 32 stack frames (`module + offset`, plus function, file, and line when a PDB is present).
- **Uncaught C++ exceptions** (`0xE06D7363`): forwards to the CRT filter, which calls `std::terminate`; the terminate handler prints the exception type and `what()`.
- **Flushing:** flushes stdout and stderr before writing the report via `WriteFile` (bypassing CRT buffering).
- **Chaining:** returns `EXCEPTION_CONTINUE_SEARCH` so debuggers and Windows Error Reporting still see the crash. The process exit code is the exception code (for example, `0xC0000005` = `-1073741819`).
- A 64 KiB stack guarantee reserves space for reporting stack overflows. The Debug CRT `abort()` message box is suppressed for unattended runs.
- `/GS` security failures and `__fastfail` bypass filters and print nothing.

## Process Identity

`CurrentProcess()` and `IsRunning()` (`ProcessIdentity.hpp`) tell whether one run of a program has ended. The identity includes the start time, because Windows reuses process ids. A process that we may not query counts as running.

## Tests

- `tests/unit_tests/foundation/process/test_child_process.cpp` drives `child_process_helper` across echo, exit code, stderr flood, argument quoting, working directory, memory limit/peak, `Terminate`, `ExitsWithin`, crash codes, grandchild kill-on-close, write-after-exit, invalid-mode refusals, and `FindOnPath`. A watchdog terminates hung children.
- `CrashReportTest` runs `child_process_helper crash` and `throw` and checks stdout and report output. Function-name verification runs only when the helper PDB is present.

## Limitations

- **POSIX** is not implemented yet. A single source file using `posix_spawn`, pipes, and a process group provides the seam.
- **No non-blocking writes** or streaming reads of stdout while the child runs.
- **Non-ANSI arguments** are converted through the ANSI code page for children reading `char** argv`. Pass such paths through a file or use wide command lines.
