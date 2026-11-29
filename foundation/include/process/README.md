# foundation::process: child processes

`ChildProcess` starts a program, pipes bytes into its stdin, captures its stdout and stderr, and waits for it. Only
`src/process/ChildProcessWin32.cpp` touches Win32, and another platform adds one source file beside it. The first users
are the video encoder (ffmpeg as the muxer, and tier 2, raw frames into ffmpeg on stdin) and its test. The content
compiler can use it for external tools.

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

## The rules

- **No shell.** `Arguments` is a list, and Start quotes each argument by the C runtime's rules (the rules that
  `CommandLineToArgvW` also uses). A path with spaces, quotes or a trailing backslash arrives unchanged. Start does not
  search PATH: call `FindOnPath` once, and pass the full path.
- **Every stream is explicit.** `Invalid` is the zero value of each mode, and Start refuses it, so a description that
  forgets a stream fails at once.
- **`WriteStdin` blocks** until the pipe accepts every byte. The stdin pipe has a buffer of `k_StdinPipeBytes` (1 MiB),
  because the system default of a few KiB makes a writer of 6 MB frames wait on the child many times per frame. Call it
  from a thread that may block, not from the render thread.
- **`Wait` closes stdin first**, because a child that reads stdin until end of file never exits while the pipe is
  open. `Wait` works once.
- **The destructor closes stdin and waits.** It never kills the child, because a killed muxer leaves a file with no
  index (an MP4 with no `moov` atom does not play). To stop a child, call `Terminate`, then `Wait`.
- **Captured streams keep at most `k_MaxCapturedBytes` (4 MiB) each.** The reader drops the bytes after that, sets
  `Truncated`, and keeps reading so that the child never blocks. ffmpeg at `-v error` writes very little.

## Why stdin and stderr cannot deadlock

A pipe has a fixed buffer. When the child writes stderr faster than we read it, the child blocks on a full stderr pipe.
When we write stdin at the same time and do not read stderr, we block on a full stdin pipe. Each side then waits for
the other forever. So each captured stream has its own reader thread, from Start to Wait. The thread writes only its
own `CapturedOutput`, and `Wait` reads it only after the join, so the buffers need no lock: this is an ownership
handoff. `ChildProcessTest.AChildThatFillsStderrWhileWeFillStdinDoesNotDeadlock` proves it with 16 MiB each way.

## The job object

Start puts each child in a job object that kills its processes when the last handle to the job closes. If the parent
crashes, the system closes its handles, and the child dies with it. No orphan ffmpeg keeps the output file locked. The
child starts suspended and resumes only after it is in the job, so that it cannot start a process of its own outside
the job. `Terminate` ends the job, so it also kills every process that the child started. `Terminate` touches only the
job handle, which does not change from Start to the destructor, so a watchdog thread can call it while another thread
waits or writes.

## Inherited handles

The child inherits its three standard handles and no others (`PROC_THREAD_ATTRIBUTE_HANDLE_LIST`). Without this, a
child started on another thread at the same moment could inherit our pipe ends. A pipe that another process keeps open
never reports end of file, so our reader thread would never end.

A child with no `Inherit` stream starts with no console (`CREATE_NO_WINDOW`), so that a windowed parent does not flash
a console window open.

## Tests

`tests/unit_tests/foundation/process/test_child_process.cpp` runs `child_process_helper`, a small program with one mode
per test (echo, exit code, flood stderr, print arguments, print the working directory, sleep, and start a grandchild).
The tests cover the round trip of 1 MiB, the deadlock case, `Wait` closing stdin, the exit code, argument quoting, the
working directory, `Terminate`, the job (the test kills only the parent, and the grandchild must die), a write to a
child that exited, the refusals, and `FindOnPath`. A watchdog terminates a child that hangs, so a deadlock fails the
test instead of hanging the run.

## What is not here

- POSIX. The seam is one source file: `posix_spawn`, pipes, and a process group in place of the job.
- Non-blocking writes, and reads of stdout while the child runs. Nothing needs them yet.
- Arguments outside the ANSI code page reach a child that reads `char** argv` through that code page, which loses
  them. Pass such paths through a file, or use a child that reads its wide command line.
