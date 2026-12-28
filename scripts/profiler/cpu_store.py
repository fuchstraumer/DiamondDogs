"""Store AMD uProf CPU profiles in SQLite.

`AMDuProfCLI report --db sqlite` writes `cpu.db` into the session folder: one row per (time window, thread, core,
function, call stack) with a sample count. This module reads that file and stores a summary of the run in our own
database: the run, the modules, the threads, the hottest functions (self and inclusive), and the watch groups.
The session folder (raw samples) can then be deleted, and the summary stays. The README explains the tables.
"""

import json
import re
import sqlite3
from collections import defaultdict
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Dict, Iterable, List, Optional, Sequence, Tuple, Union

CPU_SCHEMA_VERSION = 1

# The uProf sample database version that this reader was written against (cpu.db, table UserInfo).
UPROF_CPU_DB_VERSION = 2

CPU_RUN_COLUMNS: Dict[str, str] = {
    "timestamp": "TEXT",
    "label": "TEXT",
    "binary_name": "TEXT",
    "binary_path": "TEXT",
    "command_args": "TEXT",
    "build_config": "TEXT",
    "git_commit": "TEXT",
    "git_dirty": "INTEGER",
    "git_diff_hash": "TEXT",
    "exe_hash": "TEXT",
    "exe_mtime": "TEXT",
    "cpu_name": "TEXT",
    "uprof_version": "TEXT",
    "collect_config": "TEXT",
    "interval_ms": "REAL",
    "call_graph": "INTEGER",
    "time_filter": "TEXT",
    "duration_s": "REAL",
    "process_samples": "REAL",
    "process_cpu_s": "REAL",
    "avg_busy_cores": "REAL",
    "work_units": "INTEGER",
    "cpu_ms_per_unit": "REAL",
    "session_dir": "TEXT",
    "notes": "TEXT",
    "phase": "TEXT",
    "parent_run_id": "INTEGER",
    "first_sample_ms": "REAL",
    "last_sample_ms": "REAL",
    "warmup_runs": "INTEGER",
}

CPU_MODULE_COLUMNS: Dict[str, str] = {
    "run_id": "INTEGER",
    "module": "TEXT",
    "module_path": "TEXT",
    "is_system": "INTEGER",
    "has_debug_info": "INTEGER",
    "self_samples": "REAL",
    "pct_of_process": "REAL",
}

CPU_THREAD_COLUMNS: Dict[str, str] = {
    "run_id": "INTEGER",
    "thread_id": "INTEGER",
    "thread_name": "TEXT",
    "samples": "REAL",
    "pct_of_process": "REAL",
    "busy_fraction": "REAL",
    "top_function": "TEXT",
}

CPU_FUNCTION_COLUMNS: Dict[str, str] = {
    "run_id": "INTEGER",
    "function": "TEXT",
    "module": "TEXT",
    "self_samples": "REAL",
    "self_pct": "REAL",
    "incl_samples": "REAL",
    "incl_pct": "REAL",
    "rank_self": "INTEGER",
    "rank_incl": "INTEGER",
}

CPU_GROUP_COLUMNS: Dict[str, str] = {
    "run_id": "INTEGER",
    "group_name": "TEXT",
    "self_samples": "REAL",
    "self_pct": "REAL",
    "incl_samples": "REAL",
    "incl_pct": "REAL",
    "ms_per_unit": "REAL",
    "first_ms": "REAL",
    "last_ms": "REAL",
}

# Samples per time bucket, for the process ("_process") and for each watch group (inclusive).
CPU_TIMELINE_COLUMNS: Dict[str, str] = {
    "run_id": "INTEGER",
    "bucket_start_ms": "REAL",
    "group_name": "TEXT",
    "samples": "REAL",
}

# Hardware event counts from VTune (vtune_hw.py). `scope` is "function" (inlined code counts for its caller) or "line".
CPU_HW_EVENT_COLUMNS: Dict[str, str] = {
    "run_id": "INTEGER",
    "scope": "TEXT",
    "function": "TEXT",
    "module": "TEXT",
    "source_file": "TEXT",
    "source_line": "INTEGER",
    "event": "TEXT",
    "count": "REAL",
}

PROCESS_TIMELINE = "_process"

_CASCADE = ["FOREIGN KEY (run_id) REFERENCES cpu_runs(run_id) ON DELETE CASCADE"]

CPU_TABLES: Dict[str, Any] = {
    "cpu_runs": ("run_id", CPU_RUN_COLUMNS, []),
    "cpu_modules": ("module_row_id", CPU_MODULE_COLUMNS, _CASCADE),
    "cpu_threads": ("thread_row_id", CPU_THREAD_COLUMNS, _CASCADE),
    "cpu_functions": ("function_row_id", CPU_FUNCTION_COLUMNS, _CASCADE),
    "cpu_groups": ("group_row_id", CPU_GROUP_COLUMNS, _CASCADE),
    "cpu_timeline": ("timeline_row_id", CPU_TIMELINE_COLUMNS, _CASCADE),
    "cpu_hw_events": ("hw_event_row_id", CPU_HW_EVENT_COLUMNS, _CASCADE),
}

CPU_INDEXES: Sequence[str] = (
    "CREATE INDEX IF NOT EXISTS ix_cpu_functions_run ON cpu_functions(run_id);",
    "CREATE INDEX IF NOT EXISTS ix_cpu_functions_name ON cpu_functions(function);",
    "CREATE INDEX IF NOT EXISTS ix_cpu_groups_name ON cpu_groups(group_name);",
    "CREATE INDEX IF NOT EXISTS ix_cpu_timeline_run ON cpu_timeline(run_id);",
    "CREATE INDEX IF NOT EXISTS ix_cpu_hw_events_run ON cpu_hw_events(run_id, scope, event);",
)


@dataclass
class WatchGroup:
    """A named set of functions whose share we track from run to run.

    A sample counts for the group's self share when its leaf function matches. It counts for the inclusive share
    when the leaf or any caller on its stack matches. A function matches when `functions` matches its name and
    `modules` (if set) matches the file name of its module.
    """

    name: str
    functions: Optional[re.Pattern]
    modules: Optional[re.Pattern]

    def matches(self, function_name: str, module_name: str) -> bool:
        if self.functions is not None and not self.functions.search(function_name):
            return False

        if self.modules is not None and not self.modules.search(module_name):
            return False

        return self.functions is not None or self.modules is not None


def load_watch_groups(path: Union[str, Path]) -> List[WatchGroup]:
    """Read watch groups from a JSON file: a list of {"name", "functions", "modules"}, regexes, either optional."""
    entries = json.loads(Path(path).read_text(encoding="utf-8"))
    groups: List[WatchGroup] = []

    for entry in entries:
        functions = entry.get("functions")
        modules = entry.get("modules")
        groups.append(
            WatchGroup(
                name=entry["name"],
                functions=re.compile(functions) if functions else None,
                modules=re.compile(modules, re.IGNORECASE) if modules else None,
            )
        )

    return groups


@dataclass
class SessionProfile:
    """The summary of one uProf session, for one process."""

    process_id: int
    process_samples: float
    modules: List[Dict[str, Any]] = field(default_factory=list)
    threads: List[Dict[str, Any]] = field(default_factory=list)
    functions: List[Dict[str, Any]] = field(default_factory=list)
    groups: List[Dict[str, Any]] = field(default_factory=list)
    timeline: List[Dict[str, Any]] = field(default_factory=list)
    folded_stacks: Dict[str, float] = field(default_factory=dict)
    has_call_stacks: bool = False
    first_sample_ms: Optional[float] = None
    last_sample_ms: Optional[float] = None


def _module_file_name(path: str) -> str:
    return re.split(r"[\\/]", path)[-1] if path else "?"


def _event_column(conn: sqlite3.Connection) -> str:
    columns = [row[1] for row in conn.execute("PRAGMA table_info(UnifiedSampleSeries);")]
    events = [name for name in columns if name.startswith("event#")]

    if len(events) != 1:
        raise ValueError(f"expected one sampled event column in UnifiedSampleSeries, found {events}")

    return events[0]


def _check_uprof_version(conn: sqlite3.Connection) -> None:
    row = conn.execute("SELECT dbVersion FROM UserInfo;").fetchone()
    version = row[0] if row else None

    if version != UPROF_CPU_DB_VERSION:
        print(f"[CpuProfiler] Warning: uProf cpu.db version {version}, this reader expects {UPROF_CPU_DB_VERSION}.")


def read_session(
    cpu_db: Union[str, Path],
    groups: Sequence[WatchGroup],
    process_id: Optional[int],
    function_limit: int,
    bucket_ms: int,
) -> SessionProfile:
    """Read uProf's cpu.db and summarize one process.

    `process_id` None takes the process with the most samples (the launched application).
    `function_limit` is how many functions to keep, by the larger of their self and inclusive rank.
    `bucket_ms` is the width of a timeline bucket. uProf's windowId is milliseconds from the profile start.
    """
    conn = sqlite3.connect(f"file:{Path(cpu_db).as_posix()}?mode=ro", uri=True)
    _check_uprof_version(conn)
    event = _event_column(conn)

    if process_id is None:
        busiest = conn.execute(
            f'SELECT processId, SUM("{event}") AS n FROM UnifiedSampleSeries GROUP BY processId ORDER BY n DESC LIMIT 1;'
        ).fetchone()

        if busiest is None:
            raise ValueError("the session has no samples")

        process_id = int(busiest[0])

    modules = {
        int(row[0]): {"path": row[1], "is_system": int(row[2] or 0), "has_debug_info": int(row[3] or 0)}
        for row in conn.execute("SELECT id, path, isSystemModule, foundDebugInfo FROM Module;")
    }
    functions = {
        int(row[0]): (row[1], int(row[2]))
        for row in conn.execute("SELECT id, name, moduleId FROM Function;")
    }
    thread_names = {
        int(row[0]): row[1]
        for row in conn.execute("SELECT threadId, threadName FROM ProcessThread WHERE processId = ?;", (process_id,))
    }

    stacks: Dict[int, List[int]] = defaultdict(list)
    frame_rows = conn.execute(
        "SELECT callstackId, functionId FROM CallstackFrame WHERE processId = ? ORDER BY callstackId, depth;",
        (process_id,),
    )

    for callstack_id, function_id in frame_rows:
        stacks[int(callstack_id)].append(int(function_id))

    # A function id that the Function table does not name (no symbols) becomes one entry per module.
    unresolved_ids: Dict[int, int] = {}

    def nameOf(function_id: int, module_id: int) -> Tuple[str, str]:
        known = functions.get(function_id)

        if known is not None:
            module_path = modules.get(known[1], {}).get("path", "")
            return known[0], _module_file_name(module_path)

        unresolved_ids[function_id] = module_id

        if module_id not in modules:
            return "[unresolved caller]", "?"

        module_name = _module_file_name(modules[module_id]["path"])
        return f"[{module_name}]", module_name

    rows = conn.execute(
        f'SELECT windowId, threadId, moduleId, functionId, callsiteId, "{event}" FROM UnifiedSampleSeries '
        f"WHERE processId = ?;",
        (process_id,),
    ).fetchall()
    conn.close()

    total = 0.0
    module_self: Dict[int, float] = defaultdict(float)
    thread_samples: Dict[int, float] = defaultdict(float)
    thread_leaf: Dict[int, Dict[str, float]] = defaultdict(lambda: defaultdict(float))
    function_self: Dict[Tuple[str, str], float] = defaultdict(float)
    function_incl: Dict[Tuple[str, str], float] = defaultdict(float)
    group_self: Dict[str, float] = defaultdict(float)
    group_incl: Dict[str, float] = defaultdict(float)
    group_first: Dict[str, int] = {}
    group_last: Dict[str, int] = {}
    timeline: Dict[Tuple[int, str], float] = defaultdict(float)
    folded: Dict[str, float] = defaultdict(float)
    name_cache: Dict[Tuple[int, int], Tuple[str, str]] = {}
    has_stacks = False
    first_window: Optional[int] = None
    last_window: Optional[int] = None

    def cachedName(function_id: int, module_id: int) -> Tuple[str, str]:
        key = (function_id, module_id)
        cached = name_cache.get(key)

        if cached is None:
            cached = nameOf(function_id, module_id)
            name_cache[key] = cached

        return cached

    group_cache: Dict[Tuple[str, str], Tuple[str, ...]] = {}

    def groupsOf(entry: Tuple[str, str]) -> Tuple[str, ...]:
        cached = group_cache.get(entry)

        if cached is None:
            cached = tuple(group.name for group in groups if group.matches(entry[0], entry[1]))
            group_cache[entry] = cached

        return cached

    for window_id, thread_id, module_id, function_id, callsite_id, weight in rows:
        weight = float(weight or 0.0)

        if weight == 0.0:
            continue

        total += weight
        window = int(window_id)
        bucket = window // bucket_ms * bucket_ms
        first_window = window if first_window is None else min(first_window, window)
        last_window = window if last_window is None else max(last_window, window)
        timeline[(bucket, PROCESS_TIMELINE)] += weight
        module_id = int(module_id)
        leaf = cachedName(int(function_id), module_id)
        module_self[module_id] += weight
        thread_samples[int(thread_id)] += weight
        thread_leaf[int(thread_id)][leaf[0]] += weight
        function_self[leaf] += weight

        callers = [cachedName(caller_id, 0) for caller_id in stacks.get(int(callsite_id or 0), [])]
        has_stacks = has_stacks or bool(callers)

        # Frames run from the leaf's caller (depth 1) out to the thread's root.
        on_stack = set(callers)
        on_stack.add(leaf)

        for entry in on_stack:
            function_incl[entry] += weight

        for name in groupsOf(leaf):
            group_self[name] += weight

        stack_groups = set()

        for entry in on_stack:
            stack_groups.update(groupsOf(entry))

        for name in stack_groups:
            group_incl[name] += weight
            timeline[(bucket, name)] += weight
            group_first[name] = min(group_first.get(name, window), window)
            group_last[name] = max(group_last.get(name, window), window)

        stack_text = ";".join(name for name, _ in list(reversed(callers)) + [leaf])
        folded[stack_text.replace("\n", " ")] += weight

    profile = SessionProfile(process_id=process_id, process_samples=total, has_call_stacks=has_stacks)
    profile.folded_stacks = dict(folded)
    profile.first_sample_ms = first_window
    profile.last_sample_ms = last_window

    for (bucket, name), samples in sorted(timeline.items()):
        profile.timeline.append({"bucket_start_ms": bucket, "group_name": name, "samples": samples})

    def pctOf(samples: float) -> float:
        return 100.0 * samples / total if total > 0.0 else 0.0

    for module_id, samples in sorted(module_self.items(), key=lambda item: -item[1]):
        info = modules.get(module_id, {"path": "", "is_system": 0, "has_debug_info": 0})
        profile.modules.append(
            {
                "module": _module_file_name(info["path"]),
                "module_path": info["path"],
                "is_system": info["is_system"],
                "has_debug_info": info["has_debug_info"],
                "self_samples": samples,
                "pct_of_process": pctOf(samples),
            }
        )

    for thread_id, samples in sorted(thread_samples.items(), key=lambda item: -item[1]):
        leaves = thread_leaf[thread_id]
        top = max(leaves.items(), key=lambda item: item[1])[0] if leaves else None
        profile.threads.append(
            {
                "thread_id": thread_id,
                "thread_name": thread_names.get(thread_id) or None,
                "samples": samples,
                "pct_of_process": pctOf(samples),
                "top_function": top,
            }
        )

    self_rank = {key: rank for rank, key in enumerate(sorted(function_self, key=lambda k: -function_self[k]), 1)}
    incl_rank = {key: rank for rank, key in enumerate(sorted(function_incl, key=lambda k: -function_incl[k]), 1)}
    kept = [key for key in function_incl if min(self_rank.get(key, 1 << 30), incl_rank[key]) <= function_limit]

    for key in sorted(kept, key=lambda k: incl_rank[k]):
        profile.functions.append(
            {
                "function": key[0],
                "module": key[1],
                "self_samples": function_self.get(key, 0.0),
                "self_pct": pctOf(function_self.get(key, 0.0)),
                "incl_samples": function_incl[key],
                "incl_pct": pctOf(function_incl[key]),
                "rank_self": self_rank.get(key),
                "rank_incl": incl_rank[key],
            }
        )

    for group in groups:
        profile.groups.append(
            {
                "group_name": group.name,
                "self_samples": group_self.get(group.name, 0.0),
                "self_pct": pctOf(group_self.get(group.name, 0.0)),
                "incl_samples": group_incl.get(group.name, 0.0),
                "incl_pct": pctOf(group_incl.get(group.name, 0.0)),
                "first_ms": group_first.get(group.name),
                "last_ms": group_last.get(group.name),
            }
        )

    return profile


def write_folded_stacks(profile: SessionProfile, path: Union[str, Path]) -> None:
    """Write the stacks in the folded format (root;...;leaf count) that speedscope and flamegraph.pl read."""
    with open(path, "w", encoding="utf-8") as f:
        for stack, samples in sorted(profile.folded_stacks.items(), key=lambda item: -item[1]):
            f.write(f"{stack} {int(round(samples))}\n")


def init_cpu_db(db_path: Union[str, Path]) -> sqlite3.Connection:
    """Open the database, create missing tables and columns. Old rows keep their values."""
    path = Path(db_path)
    path.parent.mkdir(parents=True, exist_ok=True)
    conn = sqlite3.connect(str(path))
    conn.row_factory = sqlite3.Row
    conn.execute("PRAGMA foreign_keys = ON;")
    conn.execute("PRAGMA journal_mode = WAL;")

    with conn:
        for table, (pk_name, columns, foreign_keys) in CPU_TABLES.items():
            column_defs = [f"{pk_name} INTEGER PRIMARY KEY AUTOINCREMENT"]
            column_defs += [f"{name} {sql_type}" for name, sql_type in columns.items()]
            column_defs += foreign_keys
            conn.execute(f"CREATE TABLE IF NOT EXISTS {table} ({', '.join(column_defs)});")

            existing = {row["name"] for row in conn.execute(f"PRAGMA table_info({table});")}

            for name, sql_type in columns.items():
                if name not in existing:
                    conn.execute(f"ALTER TABLE {table} ADD COLUMN {name} {sql_type};")

        for statement in CPU_INDEXES:
            conn.execute(statement)

    return conn


def _insert(conn: sqlite3.Connection, table: str, columns: Iterable[str], data: Dict[str, Any]) -> int:
    names = list(columns)
    placeholders = ", ".join("?" for _ in names)
    cursor = conn.execute(
        f"INSERT INTO {table} ({', '.join(names)}) VALUES ({placeholders});",
        [data.get(name) for name in names],
    )
    return int(cursor.lastrowid)


def store_profile(conn: sqlite3.Connection, run_data: Dict[str, Any], profile: SessionProfile) -> int:
    """Store the run and its summary in one transaction. Return the run id."""
    interval_ms = run_data.get("interval_ms") or 1.0
    duration_s = run_data.get("duration_s")
    work_units = run_data.get("work_units")
    process_cpu_s = profile.process_samples * interval_ms / 1000.0

    run = dict(run_data)
    run["process_samples"] = profile.process_samples
    run["process_cpu_s"] = process_cpu_s
    run["call_graph"] = 1 if profile.has_call_stacks else 0
    run["avg_busy_cores"] = process_cpu_s / duration_s if duration_s else None
    run["cpu_ms_per_unit"] = 1000.0 * process_cpu_s / work_units if work_units else None
    run["first_sample_ms"] = profile.first_sample_ms
    run["last_sample_ms"] = profile.last_sample_ms

    with conn:
        run_id = _insert(conn, "cpu_runs", CPU_RUN_COLUMNS, run)

        for module in profile.modules:
            _insert(conn, "cpu_modules", CPU_MODULE_COLUMNS, {"run_id": run_id, **module})

        for thread in profile.threads:
            busy = None

            if duration_s:
                busy = thread["samples"] * interval_ms / 1000.0 / duration_s

            _insert(conn, "cpu_threads", CPU_THREAD_COLUMNS, {"run_id": run_id, "busy_fraction": busy, **thread})

        for function in profile.functions:
            _insert(conn, "cpu_functions", CPU_FUNCTION_COLUMNS, {"run_id": run_id, **function})

        for group in profile.groups:
            per_unit = None

            if work_units:
                per_unit = group["incl_samples"] * interval_ms / work_units

            _insert(conn, "cpu_groups", CPU_GROUP_COLUMNS, {"run_id": run_id, "ms_per_unit": per_unit, **group})

        for point in profile.timeline:
            _insert(conn, "cpu_timeline", CPU_TIMELINE_COLUMNS, {"run_id": run_id, **point})

    return run_id


def read_report_header(report_csv: Union[str, Path]) -> Dict[str, str]:
    """Read the key-value lines at the top of uProf's report.csv (duration, CPU, version, and so on)."""
    values: Dict[str, str] = {}
    path = Path(report_csv)

    if not path.is_file():
        return values

    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        match = re.match(r'^"?([^",]+?)"?:,"?(.*?)"?$', line.strip())

        if match:
            values[match.group(1).strip()] = match.group(2).strip()

        version = re.match(r'^"AMD uProf \(Version:([^)]+)\)"', line.strip())

        if version:
            values["uProf Version"] = version.group(1)

    return values
