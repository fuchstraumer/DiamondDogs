"""Collect a CPU profile with AMD uProf and store its summary.

    python -m scripts.profiler.cpu_runner collect --exe <path> --label <text> -- <app arguments>
    python -m scripts.profiler.cpu_runner ingest --session <folder> --exe <path> --label <text>
    python -m scripts.profiler.cpu_runner prune --keep-sessions 10

The README ("CPU profiles") explains the options and the tables.
"""

import argparse
import math
import shutil
import sqlite3
import subprocess
import sys
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Dict, List, Optional

try:
    from .capture_runner import fingerprint_file, get_code_state
    from .cpu_store import (
        init_cpu_db,
        load_watch_groups,
        read_report_header,
        read_session,
        store_profile,
        write_folded_stacks,
    )
except ImportError:
    script_dir = Path(__file__).resolve().parent

    if str(script_dir) not in sys.path:
        sys.path.insert(0, str(script_dir))

    from capture_runner import fingerprint_file, get_code_state
    from cpu_store import (
        init_cpu_db,
        load_watch_groups,
        read_report_header,
        read_session,
        store_profile,
        write_folded_stacks,
    )

REPO_DIR = Path(__file__).resolve().parents[2]
CAPTURES_DIR = REPO_DIR / "build" / "profiler_captures"
DEFAULT_DB = CAPTURES_DIR / "cpu_profiles.db"
DEFAULT_SESSIONS = CAPTURES_DIR / "cpu_sessions"
DEFAULT_FOLDED = CAPTURES_DIR / "cpu_folded"
DEFAULT_GROUPS = Path(__file__).resolve().parent / "cpu_watch_groups.json"
UPROF_EXE = "AMDuProfCLI"
REPORT_TIMEOUT_S = 1800
PRINT_ROWS = 20
# The end of a steady-state time filter: later than any run, so the filter keeps everything to the end
STEADY_END_S = 1000000


def locate_uprof() -> str:
    found = shutil.which(UPROF_EXE)

    if found is None:
        raise SystemExit(f"[CpuProfiler] Error: {UPROF_EXE} is not on PATH.")

    return found


def build_config_of(exe: Path) -> Optional[str]:
    """The Ninja Multi-Config folder name (Debug, RelWithDebInfo, Release), when the path has one."""
    for part in reversed(exe.parts):
        if part in ("Debug", "RelWithDebInfo", "Release", "MinSizeRel"):
            return part

    return None


def cpu_name() -> Optional[str]:
    try:
        result = subprocess.run(
            ["powershell", "-NoProfile", "-Command", "(Get-CimInstance Win32_Processor).Name"],
            capture_output=True, text=True, timeout=30,
        )
        return result.stdout.strip() or None
    except (OSError, subprocess.SubprocessError):
        return None


def run_logged(command: List[str], cwd: Path, log_path: Path, timeout_s: Optional[int]) -> int:
    """Run a command with stdin closed. Write its stdout and stderr to the log and to our stdout."""
    with open(log_path, "w", encoding="utf-8", errors="replace") as log:
        process = subprocess.Popen(
            command, cwd=str(cwd), stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            text=True, errors="replace",
        )

        for line in process.stdout:
            log.write(line)
            sys.stdout.write(line)

        return process.wait(timeout=timeout_s)


def new_session_dir(sessions_dir: Path, exe: Path, label: Optional[str]) -> Path:
    stamp = datetime.now().strftime("%Y%m%d-%H%M%S")
    suffix = f"_{label}" if label else ""
    safe = "".join(c if c.isalnum() or c in "-_." else "-" for c in f"{stamp}_{exe.stem}{suffix}")
    return sessions_dir / safe


def collect(args: argparse.Namespace, app_args: List[str]) -> Path:
    """Run the application under uProf's timer sampling. Return the session folder."""
    uprof = locate_uprof()
    exe = Path(args.exe).resolve()

    if not exe.is_file():
        raise SystemExit(f"[CpuProfiler] Error: no executable at {exe}")

    session = new_session_dir(Path(args.sessions_dir), exe, args.label)
    session.parent.mkdir(parents=True, exist_ok=True)

    command = [uprof, "collect", "-e", f"event=timer,interval={args.interval_ms}", "-o", str(session)]

    if args.call_stacks:
        # MSVC x64 code omits frame pointers, so unwind from the unwind tables (fpo), not from rbp (fp).
        command += ["--call-graph", f"1:{args.stack_depth}:user:fpo"]

    if args.duration_s:
        command += ["-d", str(args.duration_s)]

    command += [str(exe)] + app_args
    cwd = Path(args.cwd).resolve() if args.cwd else exe.parent

    # The NVIDIA driver caches compiled shader objects on disk. A warm-up run fills the cache, so the profiled
    # start is warm. With no warm-up the start is warm or cold, depending on what ran before.
    for warmup in range(args.warmup_runs):
        print(f"[CpuProfiler] Warm-up run {warmup + 1} of {args.warmup_runs}")
        subprocess.run([str(exe)] + app_args, cwd=str(cwd), stdin=subprocess.DEVNULL,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)

    print(f"[CpuProfiler] {' '.join(command)}")

    log_path = session.parent / f"{session.name}.collect.log"
    exit_code = run_logged(command, cwd, log_path, None)

    if not session.is_dir():
        raise SystemExit(f"[CpuProfiler] Error: uProf wrote no session (exit {exit_code}); see {log_path}")

    shutil.move(str(log_path), str(session / "collect.log"))

    if exit_code != 0:
        print(f"[CpuProfiler] Warning: uProf collect exited {exit_code}.")

    return session


def report(uprof: str, session: Path, time_filter: Optional[str]) -> None:
    """Translate the raw samples into cpu.db (and report.csv) with uProf's report command."""
    # uProf reuses an earlier translation and then ignores a new --time-filter, so remove the old one first.
    for old in ("cpu.db", "callstack.db", "report.csv"):
        (session / old).unlink(missing_ok=True)

    command = [uprof, "report", "-i", str(session), "--db", "sqlite"]

    if time_filter:
        command += ["--time-filter", time_filter]

    exit_code = run_logged(command, session, session / "report.log", REPORT_TIMEOUT_S)

    if exit_code != 0 or not (session / "cpu.db").is_file():
        raise SystemExit(f"[CpuProfiler] Error: uProf report failed (exit {exit_code}); see {session / 'report.log'}")


def ingest(
    args: argparse.Namespace,
    session: Path,
    app_args: List[str],
    time_filter: Optional[str],
    phase: str,
    parent_run_id: Optional[int],
    rerun_report: bool,
    work_units: Optional[int],
    notes: Optional[str],
) -> int:
    uprof = locate_uprof()

    if rerun_report or not (session / "cpu.db").is_file():
        report(uprof, session, time_filter)

    groups = load_watch_groups(args.groups)
    profile = read_session(session / "cpu.db", groups, args.pid, args.function_limit, args.bucket_ms)
    header = read_report_header(session / "report.csv")

    exe = Path(args.exe).resolve() if args.exe else None
    exe_hash, exe_mtime = fingerprint_file(exe) if exe else (None, None)
    duration_text = header.get("Profile Duration", "")
    duration_s = float(duration_text.split()[0]) if duration_text else None

    # The report gives the whole profile's duration; a time filter keeps only part of it.
    if duration_s is not None and time_filter:
        start_text, end_text = time_filter.split(":")
        duration_s = max(0.0, min(float(end_text), duration_s) - float(start_text))

    run: Dict[str, Any] = {
        "timestamp": datetime.now(timezone.utc).isoformat(),
        "label": args.label,
        "binary_name": exe.name if exe else None,
        "binary_path": str(exe) if exe else None,
        "command_args": " ".join(app_args) if app_args else header.get("Command Line Arguments"),
        "build_config": build_config_of(exe) if exe else None,
        "exe_hash": exe_hash,
        "exe_mtime": exe_mtime,
        "cpu_name": cpu_name(),
        "uprof_version": header.get("uProf Version"),
        "collect_config": header.get("Profile Session Type"),
        "interval_ms": args.interval_ms,
        "time_filter": time_filter,
        "duration_s": duration_s,
        "work_units": work_units,
        "session_dir": str(session),
        "notes": notes,
        "phase": phase,
        "parent_run_id": parent_run_id,
        "warmup_runs": getattr(args, "warmup_runs", None),
        **get_code_state(REPO_DIR),
    }

    conn = init_cpu_db(args.db)
    run_id = store_profile(conn, run, profile)

    folded_dir = Path(args.folded_dir)
    folded_dir.mkdir(parents=True, exist_ok=True)
    folded_path = folded_dir / f"run_{run_id:04d}.folded"
    write_folded_stacks(profile, folded_path)

    print_summary(conn, run_id)
    print(f"[CpuProfiler] Stored run {run_id} ({phase}) in {args.db}")
    print(f"[CpuProfiler] Folded stacks (speedscope, flamegraph.pl): {folded_path}")
    conn.close()
    return run_id


def ingest_phases(args: argparse.Namespace, session: Path, app_args: List[str], rerun_report: bool) -> None:
    """Store the run. With --steady-after, store the whole run, then the steady state as a linked second run."""
    if not args.steady_after:
        phase = "window" if args.time_filter else "whole"
        ingest(args, session, app_args, args.time_filter, phase, None, rerun_report, args.work_units, args.notes)
        finish(args)
        return

    # The whole run includes startup, so units per run time mean nothing there: store none.
    whole_id = ingest(args, session, app_args, None, "whole", None, rerun_report, None, args.notes)
    conn = init_cpu_db(args.db)

    def spanOf(group: str) -> Optional[sqlite3.Row]:
        return conn.execute(
            "SELECT first_ms, last_ms FROM cpu_groups WHERE run_id = ? AND group_name = ? AND last_ms IS NOT NULL;",
            (whole_id, group),
        ).fetchone()

    boundary = spanOf(args.steady_after)
    units_span = spanOf(args.units_group)
    whole = conn.execute("SELECT last_sample_ms FROM cpu_runs WHERE run_id = ?;", (whole_id,)).fetchone()
    conn.close()

    if boundary is None:
        print(f"[CpuProfiler] Warning: group '{args.steady_after}' has no samples; no steady run stored.")
        finish(args)
        return

    # uProf's --time-filter works in whole seconds (it rounds the start down), so round the start up
    start_ms = math.ceil((boundary["last_ms"] + args.steady_margin_ms) / 1000.0) * 1000.0
    steady_filter = f"{int(start_ms / 1000.0)}:{STEADY_END_S}"
    print(f"[CpuProfiler] '{args.steady_after}' ends at {boundary['last_ms'] / 1000.0:.3f} s; "
          f"steady state from {start_ms / 1000.0:.3f} s")

    # Units in the window, if the units ran at a constant rate from the first to the last sample of units_group
    steady_units = None
    notes = args.notes

    if args.work_units and units_span is not None and whole["last_sample_ms"] is not None:
        units_ms = units_span["last_ms"] - units_span["first_ms"]
        window_ms = units_span["last_ms"] - max(start_ms, units_span["first_ms"])

        if units_ms > 0 and window_ms > 0:
            steady_units = max(1, round(args.work_units * window_ms / units_ms))
            estimate = (f"work units estimated: {args.work_units} units over {units_ms / 1000.0:.2f} s of "
                        f"'{args.units_group}', {window_ms / 1000.0:.2f} s in this window")
            notes = f"{notes}; {estimate}" if notes else estimate

    ingest(args, session, app_args, steady_filter, "steady", whole_id, True, steady_units, notes)
    finish(args)


def finish(args: argparse.Namespace) -> None:
    if args.keep_sessions is not None:
        conn = init_cpu_db(args.db)
        prune(conn, Path(args.sessions_dir), args.keep_sessions)
        conn.close()


def print_summary(conn, run_id: int) -> None:
    run = conn.execute("SELECT * FROM cpu_runs WHERE run_id = ?;", (run_id,)).fetchone()
    print()
    print(f"Run {run_id}: {run['binary_name']} {run['command_args'] or ''}")
    print(
        f"  duration {run['duration_s']} s, process CPU {run['process_cpu_s']:.3f} s, "
        f"busy cores {run['avg_busy_cores'] or 0:.2f}, call stacks {'yes' if run['call_graph'] else 'no'}"
    )

    if run["cpu_ms_per_unit"] is not None:
        print(f"  CPU per work unit: {run['cpu_ms_per_unit']:.4f} ms ({run['work_units']} units)")

    print(f"  phase {run['phase']}, time filter {run['time_filter'] or 'none'}, parent run {run['parent_run_id'] or '-'}")
    print("\n  Milestones (first and last sample of each watch group, seconds from launch; inclusive CPU s):")

    for row in conn.execute(
        "SELECT * FROM cpu_groups WHERE run_id = ? AND first_ms IS NOT NULL ORDER BY first_ms, last_ms;", (run_id,)
    ):
        cpu_s = row["incl_samples"] * (run["interval_ms"] or 1.0) / 1000.0
        print(f"    {row['first_ms'] / 1000.0:7.3f} -> {row['last_ms'] / 1000.0:7.3f}  {cpu_s:7.3f}  {row['group_name']}")

    print("\n  Threads (share of process samples, busy fraction of wall time):")

    for row in conn.execute(
        "SELECT * FROM cpu_threads WHERE run_id = ? ORDER BY samples DESC LIMIT 8;", (run_id,)
    ):
        busy = f"{100.0 * row['busy_fraction']:5.1f} %" if row["busy_fraction"] is not None else "   ?"
        name = row["thread_name"] or f"tid {row['thread_id']}"
        print(f"    {row['pct_of_process']:5.1f} %  busy {busy}  {name[:30]:30}  top: {(row['top_function'] or '')[:70]}")

    print("\n  Modules (self):")

    for row in conn.execute(
        "SELECT * FROM cpu_modules WHERE run_id = ? ORDER BY self_samples DESC LIMIT 10;", (run_id,)
    ):
        print(f"    {row['pct_of_process']:5.1f} %  {row['module']}")

    print("\n  Watch groups (self %, inclusive %, inclusive ms per unit):")

    for row in conn.execute("SELECT * FROM cpu_groups WHERE run_id = ? ORDER BY incl_pct DESC;", (run_id,)):
        per_unit = f"{row['ms_per_unit']:.4f}" if row["ms_per_unit"] is not None else "-"
        print(f"    {row['self_pct']:5.1f}  {row['incl_pct']:5.1f}  {per_unit:>8}  {row['group_name']}")

    for order, title in (("incl_samples", "inclusive"), ("self_samples", "self")):
        print(f"\n  Top functions by {title} (self %, inclusive %):")

        for row in conn.execute(
            f"SELECT * FROM cpu_functions WHERE run_id = ? ORDER BY {order} DESC LIMIT {PRINT_ROWS};", (run_id,)
        ):
            print(f"    {row['self_pct']:5.1f}  {row['incl_pct']:5.1f}  {row['function'][:90]}  [{row['module']}]")

    print()


def prune(conn, sessions_dir: Path, keep: int) -> None:
    """Delete all but the newest `keep` session folders. The database rows and folded stacks stay."""
    if not sessions_dir.is_dir():
        return

    sessions = sorted((p for p in sessions_dir.iterdir() if p.is_dir()), key=lambda p: p.name)
    doomed = sessions[: max(0, len(sessions) - keep)]

    for session in doomed:
        shutil.rmtree(session, ignore_errors=True)

        with conn:
            conn.execute("UPDATE cpu_runs SET session_dir = NULL WHERE session_dir = ?;", (str(session),))

        print(f"[CpuProfiler] Pruned session {session.name}")


def add_common(parser: argparse.ArgumentParser) -> None:
    parser.add_argument("--db", default=str(DEFAULT_DB), help="our summary database")
    parser.add_argument("--sessions-dir", default=str(DEFAULT_SESSIONS), help="where raw uProf sessions go")
    parser.add_argument("--folded-dir", default=str(DEFAULT_FOLDED), help="where folded stacks go (kept)")
    parser.add_argument("--keep-sessions", type=int, default=None, help="after the run, keep only the newest N")


def add_run_options(parser: argparse.ArgumentParser) -> None:
    parser.add_argument("--exe", help="the profiled executable (fingerprint and build config)")
    parser.add_argument("--label", help="a short name for the run, for example 'baseline' or 'set-dedupe'")
    parser.add_argument("--notes", help="free text stored with the run")
    parser.add_argument("--interval-ms", type=float, default=1.0, help="timer sampling interval")
    parser.add_argument("--time-filter", help="T1:T2 seconds from start; skip startup and shutdown")
    parser.add_argument("--work-units", type=int, help="frames or steps the run did, for per-unit CPU time")
    parser.add_argument("--groups", default=str(DEFAULT_GROUPS), help="watch group JSON")
    parser.add_argument("--function-limit", type=int, default=300, help="functions stored per run")
    parser.add_argument("--pid", type=int, default=None, help="process to summarize; default the busiest")
    parser.add_argument("--report", action="store_true", help="run uProf report again even if cpu.db exists")
    parser.add_argument("--bucket-ms", type=int, default=250, help="timeline bucket width")
    parser.add_argument(
        "--steady-after", metavar="GROUP",
        help="store the whole run, then a linked 'steady' run from the last sample of GROUP (+ margin) to the end",
    )
    parser.add_argument("--steady-margin-ms", type=int, default=500, help="gap after --steady-after's last sample")
    parser.add_argument(
        "--units-group", default="loom.record_dispatch",
        help="the group whose first-to-last span holds the work units (for the steady run's unit estimate)",
    )


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)

    collect_parser = commands.add_parser("collect", help="run the app under uProf, then ingest")
    add_common(collect_parser)
    add_run_options(collect_parser)
    collect_parser.add_argument("--cwd", help="working folder; default the executable's folder")
    collect_parser.add_argument("--no-call-stacks", dest="call_stacks", action="store_false")
    collect_parser.add_argument("--stack-depth", type=int, default=128)
    collect_parser.add_argument("--duration-s", type=int, default=None, help="stop sampling after N seconds")
    collect_parser.add_argument(
        "--warmup-runs", type=int, default=1,
        help="run the app N times without the profiler first (fills the driver's shader cache); 0 for none",
    )
    collect_parser.add_argument("app_args", nargs=argparse.REMAINDER, help="after --: the app's arguments")

    ingest_parser = commands.add_parser("ingest", help="store an existing uProf session")
    add_common(ingest_parser)
    add_run_options(ingest_parser)
    ingest_parser.add_argument("--session", required=True)
    ingest_parser.add_argument("app_args", nargs=argparse.REMAINDER)

    prune_parser = commands.add_parser("prune", help="delete old raw sessions")
    add_common(prune_parser)

    args = parser.parse_args()
    app_args = [a for a in getattr(args, "app_args", []) or [] if a != "--"]

    if args.command == "collect":
        session = collect(args, app_args)
        ingest_phases(args, session, app_args, True)
        return 0

    if args.command == "ingest":
        ingest_phases(args, Path(args.session).resolve(), app_args, args.report)
        return 0

    if args.keep_sessions is None:
        raise SystemExit("[CpuProfiler] Error: prune needs --keep-sessions N")

    prune(init_cpu_db(args.db), Path(args.sessions_dir), args.keep_sessions)
    return 0


if __name__ == "__main__":
    sys.exit(main())
