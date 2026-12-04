"""Read the CPU profile database.

    python -m scripts.profiler.cpu_query --runs
    python -m scripts.profiler.cpu_query --show 3
    python -m scripts.profiler.cpu_query --compare 3 5
    python -m scripts.profiler.cpu_query --trend loom.tick
"""

import argparse
import sys
from pathlib import Path

try:
    from .cpu_runner import DEFAULT_DB, print_summary
    from .cpu_store import init_cpu_db
except ImportError:
    script_dir = Path(__file__).resolve().parent

    if str(script_dir) not in sys.path:
        sys.path.insert(0, str(script_dir))

    from cpu_runner import DEFAULT_DB, print_summary
    from cpu_store import init_cpu_db


def list_runs(conn, limit: int) -> None:
    rows = conn.execute("SELECT * FROM cpu_runs ORDER BY run_id DESC LIMIT ?;", (limit,)).fetchall()
    print(f"{'run':>4}  {'when (UTC)':19}  {'label':18}  {'binary':22}  {'cfg':14}  {'commit':8}  "
          f"{'cpu s':>7}  {'ms/unit':>8}  args")

    for row in rows:
        dirty = "+" if row["git_dirty"] else " "
        per_unit = f"{row['cpu_ms_per_unit']:.4f}" if row["cpu_ms_per_unit"] is not None else "-"
        print(
            f"{row['run_id']:>4}  {(row['timestamp'] or '')[:19]:19}  {(row['label'] or '')[:18]:18}  "
            f"{(row['binary_name'] or '')[:22]:22}  {(row['build_config'] or '')[:14]:14}  "
            f"{(row['git_commit'] or '')[:7]}{dirty}  {row['process_cpu_s'] or 0:7.3f}  {per_unit:>8}  "
            f"{(row['command_args'] or '')[:60]}"
        )


def compare(conn, old_id: int, new_id: int, limit: int) -> None:
    """Groups, then functions, side by side. Per-unit times compare runs of different lengths; shares do not."""
    old = conn.execute("SELECT * FROM cpu_runs WHERE run_id = ?;", (old_id,)).fetchone()
    new = conn.execute("SELECT * FROM cpu_runs WHERE run_id = ?;", (new_id,)).fetchone()

    if old is None or new is None:
        raise SystemExit("[CpuProfiler] Error: unknown run id")

    print(f"old {old_id}: {old['label']}  {old['binary_name']} {old['command_args']}")
    print(f"new {new_id}: {new['label']}  {new['binary_name']} {new['command_args']}")

    if old["cpu_ms_per_unit"] is not None and new["cpu_ms_per_unit"] is not None:
        change = 100.0 * (new["cpu_ms_per_unit"] / old["cpu_ms_per_unit"] - 1.0)
        print(f"process CPU per unit: {old['cpu_ms_per_unit']:.4f} -> {new['cpu_ms_per_unit']:.4f} ms ({change:+.1f} %)")

    print(f"\n{'group':28}  {'old incl %':>10}  {'new incl %':>10}  {'old ms/u':>9}  {'new ms/u':>9}  "
          f"{'old end s':>9}  {'new end s':>9}")
    groups = conn.execute(
        """
        SELECT o.group_name, o.incl_pct AS old_pct, n.incl_pct AS new_pct,
               o.ms_per_unit AS old_unit, n.ms_per_unit AS new_unit, o.last_ms AS old_end, n.last_ms AS new_end
        FROM cpu_groups o JOIN cpu_groups n ON o.group_name = n.group_name
        WHERE o.run_id = ? AND n.run_id = ?
        ORDER BY MAX(o.incl_pct, n.incl_pct) DESC;
        """,
        (old_id, new_id),
    ).fetchall()

    def unitText(value) -> str:
        return f"{value:.4f}" if value is not None else "-"

    def secondsText(value) -> str:
        return f"{value / 1000.0:.3f}" if value is not None else "-"

    for row in groups:
        print(f"{row['group_name'][:28]:28}  {row['old_pct']:10.1f}  {row['new_pct']:10.1f}  "
              f"{unitText(row['old_unit']):>9}  {unitText(row['new_unit']):>9}  "
              f"{secondsText(row['old_end']):>9}  {secondsText(row['new_end']):>9}")

    print(f"\n{'old self':>8}  {'new self':>8}  {'old incl':>8}  {'new incl':>8}  function (by largest inclusive change)")
    functions = conn.execute(
        """
        SELECT COALESCE(o.function, n.function) AS function,
               COALESCE(o.self_pct, 0) AS old_self, COALESCE(n.self_pct, 0) AS new_self,
               COALESCE(o.incl_pct, 0) AS old_incl, COALESCE(n.incl_pct, 0) AS new_incl
        FROM (SELECT * FROM cpu_functions WHERE run_id = :old) o
        FULL OUTER JOIN (SELECT * FROM cpu_functions WHERE run_id = :new) n
            ON o.function = n.function AND o.module = n.module
        ORDER BY ABS(COALESCE(n.incl_pct, 0) - COALESCE(o.incl_pct, 0)) DESC
        LIMIT :limit;
        """,
        {"old": old_id, "new": new_id, "limit": limit},
    ).fetchall()

    for row in functions:
        print(f"{row['old_self']:8.1f}  {row['new_self']:8.1f}  {row['old_incl']:8.1f}  {row['new_incl']:8.1f}  "
              f"{row['function'][:100]}")


def trend(conn, group: str, limit: int) -> None:
    rows = conn.execute(
        """
        SELECT r.run_id, r.timestamp, r.label, r.git_commit, r.binary_name, g.self_pct, g.incl_pct, g.ms_per_unit
        FROM cpu_groups g JOIN cpu_runs r ON g.run_id = r.run_id
        WHERE g.group_name = ? ORDER BY r.run_id DESC LIMIT ?;
        """,
        (group, limit),
    ).fetchall()
    print(f"{'run':>4}  {'when (UTC)':19}  {'label':18}  {'commit':7}  {'self %':>6}  {'incl %':>6}  {'ms/unit':>8}  binary")

    for row in reversed(rows):
        per_unit = f"{row['ms_per_unit']:.4f}" if row["ms_per_unit"] is not None else "-"
        print(f"{row['run_id']:>4}  {(row['timestamp'] or '')[:19]:19}  {(row['label'] or '')[:18]:18}  "
              f"{(row['git_commit'] or '')[:7]:7}  {row['self_pct']:6.1f}  {row['incl_pct']:6.1f}  {per_unit:>8}  "
              f"{row['binary_name']}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--db", default=str(DEFAULT_DB))
    parser.add_argument("--limit", type=int, default=30)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--runs", action="store_true", help="list the newest runs")
    action.add_argument("--show", type=int, metavar="RUN", help="print one run's summary")
    action.add_argument("--compare", type=int, nargs=2, metavar=("OLD", "NEW"))
    action.add_argument("--trend", metavar="GROUP", help="one watch group across runs")
    args = parser.parse_args()

    conn = init_cpu_db(args.db)

    if args.runs:
        list_runs(conn, args.limit)
    elif args.show is not None:
        print_summary(conn, args.show)
    elif args.compare:
        compare(conn, args.compare[0], args.compare[1], args.limit)
    else:
        trend(conn, args.trend, args.limit)

    return 0


if __name__ == "__main__":
    sys.exit(main())
