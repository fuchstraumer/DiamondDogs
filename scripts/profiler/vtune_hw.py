"""Store VTune hardware event counts in the CPU profile database, and read them.

    python -m scripts.profiler.vtune_hw import --reports <folder> --label baseline --binary planet_erosion_tests.exe
    python -m scripts.profiler.vtune_hw show 31 --scope function --exclude reference
    python -m scripts.profiler.vtune_hw compare 31 32 --exclude reference

`import` reads `ev_fn.csv` and `ev_line.csv`, which `vtune_collect.ps1` writes. The database holds raw counts, because
counts add up and ratios do not. `show` and `compare` compute the ratios. The README explains the columns.
"""

import argparse
import csv
import re
import sqlite3
import sys
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Dict, List, Optional

try:
    from .cpu_runner import DEFAULT_DB
    from .cpu_store import CPU_HW_EVENT_COLUMNS, CPU_RUN_COLUMNS, _insert, init_cpu_db
except ImportError:
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    from cpu_runner import DEFAULT_DB
    from cpu_store import CPU_HW_EVENT_COLUMNS, CPU_RUN_COLUMNS, _insert, init_cpu_db

EVENT_PREFIX = "Hardware Event Count:"
REPORT_FILES = {"function": "ev_fn.csv", "line": "ev_line.csv"}

CYCLES = "CPU_CLK_UNHALTED.THREAD"
INSTRUCTIONS = "INST_RETIRED.ANY"
BRANCHES = "BR_INST_RETIRED.ALL_BRANCHES"
MISPREDICTS = "BR_MISP_RETIRED.ALL_BRANCHES"
LOST_SLOTS = "TOPDOWN.BR_MISPREDICT_SLOTS"
L1_MISSES = "MEM_LOAD_RETIRED.L1_MISS"
VECTOR_FLOAT = "FP_ARITH_INST_RETIRED.256B_PACKED_SINGLE"
SCALAR_FLOAT = "FP_ARITH_INST_RETIRED.SCALAR"

# Issue slots per clock of the performance cores (Golden Cove and Raptor Cove).
SLOTS_PER_CYCLE = 6


def read_event_report(path: Path, scope: str) -> List[Dict[str, Any]]:
    """Returns one row per (function or line, event) with a count above zero."""
    lines = path.read_text(encoding="utf-8-sig").splitlines()
    delimiter = "\t" if lines[0].count("\t") > lines[0].count(",") else ","
    rows: List[Dict[str, Any]] = []

    for record in csv.DictReader(lines, delimiter=delimiter):
        line = record.get("Source Line") or ""

        for column, text in record.items():
            if column is None or not column.startswith(EVENT_PREFIX) or not text:
                continue

            count = float(text)

            if count > 0.0:
                rows.append(
                    {
                        "scope": scope,
                        "function": record.get("Function"),
                        "module": record.get("Module"),
                        "source_file": record.get("Source File"),
                        "source_line": int(line) if line.isdigit() else None,
                        "event": column[len(EVENT_PREFIX):],
                        "count": count,
                    }
                )

    if not rows:
        raise ValueError(f"{path} has no '{EVENT_PREFIX}' column with a count: is it a hw-events report?")

    return rows


def store_reports(conn: sqlite3.Connection, folder: Path, run: Dict[str, Any]) -> int:
    reports = {scope: read_event_report(folder / name, scope) for scope, name in REPORT_FILES.items()}

    with conn:
        run_id = _insert(conn, "cpu_runs", CPU_RUN_COLUMNS, run)

        for rows in reports.values():
            for row in rows:
                _insert(conn, "cpu_hw_events", CPU_HW_EVENT_COLUMNS, {"run_id": run_id, **row})

    return run_id


def load_table(conn: sqlite3.Connection, run_id: int, scope: str, exclude: Optional[str]) -> Dict[str, Dict[str, float]]:
    """Returns {name: {event: count}} for one run. Equal names add up."""
    table: Dict[str, Dict[str, float]] = {}
    skipped = re.compile(exclude) if exclude else None
    query = "SELECT * FROM cpu_hw_events WHERE run_id = ? AND scope = ?;"

    for row in conn.execute(query, (run_id, scope)):
        name = row["function"] if scope == "function" else f"{row['source_file']}:{row['source_line']}"

        if skipped is not None and skipped.search(name):
            continue

        events = table.setdefault(name, {})
        events[row["event"]] = events.get(row["event"], 0.0) + row["count"]

    if not table:
        raise SystemExit(f"[VTune] Error: run {run_id} has no {scope} events")

    return table


def total_of(table: Dict[str, Dict[str, float]]) -> Dict[str, float]:
    total: Dict[str, float] = {}

    for events in table.values():
        for event, count in events.items():
            total[event] = total.get(event, 0.0) + count

    return total


def ratio(events: Dict[str, float], top: str, bottom: str, scale: float) -> float:
    below = events.get(bottom, 0.0)
    return scale * events.get(top, 0.0) / below if below > 0.0 else 0.0


def ratios(events: Dict[str, float]) -> str:
    return (
        f"{ratio(events, INSTRUCTIONS, CYCLES, 1.0):5.2f}  "
        f"{ratio(events, LOST_SLOTS, CYCLES, 100.0 / SLOTS_PER_CYCLE):6.1f}  "
        f"{ratio(events, MISPREDICTS, BRANCHES, 100.0):6.1f}  "
        f"{ratio(events, L1_MISSES, INSTRUCTIONS, 1000.0):6.1f}  "
        f"{ratio(events, VECTOR_FLOAT, INSTRUCTIONS, 1000.0):6.1f}  "
        f"{ratio(events, SCALAR_FLOAT, INSTRUCTIONS, 1000.0):6.1f}"
    )


def show(conn: sqlite3.Connection, run_id: int, scope: str, exclude: Optional[str], sort: str, limit: int) -> None:
    table = load_table(conn, run_id, scope, exclude)
    total = total_of(table)
    print(f"{'clock %':>7}  {'misp %':>6}  {'IPC':>5}  {'lost %':>6}  {'miss %':>6}  {'L1m/ki':>6}  {'v8/ki':>6}  {'sc/ki':>6}  {scope}")
    print(f"{100.0:7.1f}  {100.0:6.1f}  {ratios(total)}  all")

    for name, events in sorted(table.items(), key=lambda item: -item[1].get(sort, 0.0))[:limit]:
        clock = 100.0 * events.get(CYCLES, 0.0) / total[CYCLES]
        missed = 100.0 * events.get(MISPREDICTS, 0.0) / total[MISPREDICTS]
        print(f"{clock:7.1f}  {missed:6.1f}  {ratios(events)}  {name[:90]}")


def compare(conn: sqlite3.Connection, old_id: int, new_id: int, exclude: Optional[str], limit: int) -> None:
    old = load_table(conn, old_id, "function", exclude)
    new = load_table(conn, new_id, "function", exclude)
    print(f"{'clocks, millions':>21}  {'mispredicts, millions':>23}")
    print(f"{'old':>10} {'new':>10}  {'old':>11} {'new':>11}  function (by largest change in clocks)")

    def line(name: str, before: Dict[str, float], after: Dict[str, float]) -> str:
        return (f"{before.get(CYCLES, 0.0) / 1e6:10.0f} {after.get(CYCLES, 0.0) / 1e6:10.0f}  "
                f"{before.get(MISPREDICTS, 0.0) / 1e6:11.1f} {after.get(MISPREDICTS, 0.0) / 1e6:11.1f}  {name[:90]}")

    def change(name: str) -> float:
        return abs(new.get(name, {}).get(CYCLES, 0.0) - old.get(name, {}).get(CYCLES, 0.0))

    print(line("all", total_of(old), total_of(new)))

    for name in sorted(old.keys() | new.keys(), key=lambda key: (-change(key), key))[:limit]:
        print(line(name, old.get(name, {}), new.get(name, {})))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--db", default=str(DEFAULT_DB))
    actions = parser.add_subparsers(dest="action", required=True)
    add = actions.add_parser("import")
    add.add_argument("--reports", required=True, type=Path)
    add.add_argument("--label", required=True)
    add.add_argument("--binary", required=True)
    add.add_argument("--cpu", default="Core i9-14900HX")
    add.add_argument("--notes")
    one = actions.add_parser("show")
    one.add_argument("run", type=int)
    one.add_argument("--scope", choices=list(REPORT_FILES), default="function")
    one.add_argument("--sort", default=CYCLES, help=f"an event name, for example {MISPREDICTS}")
    two = actions.add_parser("compare")
    two.add_argument("old", type=int)
    two.add_argument("new", type=int)

    for reader in (one, two):
        reader.add_argument("--exclude", help="a regular expression: drop the names that match it")
        reader.add_argument("--limit", type=int, default=20)

    args = parser.parse_args()
    conn = init_cpu_db(args.db)

    if args.action == "import":
        run = {
            "timestamp": datetime.now(timezone.utc).isoformat(),
            "label": args.label,
            "binary_name": args.binary,
            "cpu_name": args.cpu,
            "collect_config": "vtune uarch-exploration",
            "notes": args.notes,
        }
        print(f"[VTune] stored run {store_reports(conn, args.reports, run)}")
    elif args.action == "show":
        show(conn, args.run, args.scope, args.exclude, args.sort, args.limit)
    else:
        compare(conn, args.old, args.new, args.exclude, args.limit)

    return 0


if __name__ == "__main__":
    sys.exit(main())
