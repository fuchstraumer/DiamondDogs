"""Verify or update a per-module SchemaHash lockfile from a test binary's SchemaLock.DumpSchemas output.

Usage:
    python scripts/dev/check_schema_lock.py --exe <test_exe> --filter SchemaLock.DumpSchemas --lockfile <path>
    python scripts/dev/check_schema_lock.py --exe <test_exe> --filter SchemaLock.DumpSchemas --lockfile <path> --update
"""

from __future__ import annotations

import argparse
import json
import pathlib
import subprocess
import sys
from typing import Any

BEGIN_MARKER = "DD_SCHEMA_LOCK_BEGIN"
END_MARKER = "DD_SCHEMA_LOCK_END"


def canonicalize_payload(payload: dict[str, Any]) -> dict[str, Any]:
    schemas = list(payload.get("schemas", []))
    schemas.sort(key=lambda item: str(item.get("name", "")))
    return {
        "module": str(payload.get("module", "")),
        "schemas": schemas,
    }


def extract_payload(stdout_text: str) -> dict[str, Any]:
    lines = stdout_text.splitlines()
    try:
        start = lines.index(BEGIN_MARKER) + 1
        end = lines.index(END_MARKER, start)
    except ValueError as exc:
        raise RuntimeError(
            f"Did not find {BEGIN_MARKER} ... {END_MARKER} markers in binary output."
        ) from exc
    raw_json = "\n".join(lines[start:end])
    parsed = json.loads(raw_json)
    if not isinstance(parsed, dict) or "schemas" not in parsed:
        raise RuntimeError("Schema lock payload must be a JSON object with a 'schemas' list.")
    return canonicalize_payload(parsed)


def format_lockfile(payload: dict[str, Any]) -> str:
    return json.dumps(payload, indent=2, sort_keys=True) + "\n"


def diff_schemas(expected: dict[str, Any], actual: dict[str, Any]) -> list[str]:
    diffs: list[str] = []
    if expected.get("module") != actual.get("module"):
        diffs.append(f"  MODULE expected={expected.get('module')!r} actual={actual.get('module')!r}")

    exp_map = {str(item["name"]): item for item in expected.get("schemas", [])}
    act_map = {str(item["name"]): item for item in actual.get("schemas", [])}

    for name in sorted(set(exp_map) | set(act_map)):
        if name not in act_map:
            diffs.append(f"  REMOVED {name}: lockfile={exp_map[name]}")
        elif name not in exp_map:
            diffs.append(f"  ADDED   {name}: binary={act_map[name]}")
        elif exp_map[name] != act_map[name]:
            diffs.append(f"  CHANGED {name}:\n    lockfile: {exp_map[name]}\n    binary:   {act_map[name]}")

    return diffs


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Verify or update a module schemas.lock.json file.")
    parser.add_argument("--exe", required=True, help="Path to unit-test executable supporting SchemaLock.DumpSchemas.")
    parser.add_argument("--filter", default="SchemaLock.DumpSchemas", help="GTest filter to run.")
    parser.add_argument("--lockfile", required=True, help="Path to module schemas.lock.json.")
    parser.add_argument("--update", action="store_true", help="Write the binary's current schemas to the lockfile.")
    args = parser.parse_args(argv)

    exe_path = pathlib.Path(args.exe)
    lock_path = pathlib.Path(args.lockfile)

    if not exe_path.is_file():
        print(f"error: executable not found: {exe_path}", file=sys.stderr)
        return 2

    proc = subprocess.run(
        [str(exe_path), f"--gtest_filter={args.filter}"],
        cwd=str(exe_path.parent),
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        check=False,
    )
    if proc.returncode != 0:
        print(f"error: {exe_path.name} --gtest_filter={args.filter} exited {proc.returncode}", file=sys.stderr)
        if proc.stdout:
            print(proc.stdout, file=sys.stderr)
        if proc.stderr:
            print(proc.stderr, file=sys.stderr)
        return proc.returncode

    actual = extract_payload(proc.stdout)
    formatted = format_lockfile(actual)

    if args.update:
        lock_path.parent.mkdir(parents=True, exist_ok=True)
        lock_path.write_text(formatted, encoding="utf-8")
        print(f"schema_lock: updated {lock_path} ({len(actual['schemas'])} schema(s)).")
        return 0

    if not lock_path.is_file():
        print(f"FAIL: schema lockfile missing: {lock_path}", file=sys.stderr)
        print(
            f"Run with --update to create it:\n"
            f"  python scripts/dev/check_schema_lock.py --exe \"{exe_path}\" --filter {args.filter} "
            f"--lockfile \"{lock_path}\" --update",
            file=sys.stderr,
        )
        return 1

    try:
        expected = canonicalize_payload(json.loads(lock_path.read_text(encoding="utf-8")))
    except (OSError, json.JSONDecodeError) as exc:
        print(f"FAIL: could not parse {lock_path}: {exc}", file=sys.stderr)
        return 1

    diffs = diff_schemas(expected, actual)
    if diffs:
        print(f"FAIL: SchemaHash drift detected against {lock_path}:", file=sys.stderr)
        for line in diffs:
            print(line, file=sys.stderr)
        print(
            "If this schema change is intentional (with a schema version bump / migration where needed), update the lockfile:\n"
            f"  python scripts/dev/check_schema_lock.py --exe \"{exe_path}\" --filter {args.filter} "
            f"--lockfile \"{lock_path}\" --update",
            file=sys.stderr,
        )
        return 1

    print(f"schema_lock: OK ({actual['module']}, {len(actual['schemas'])} schema(s)) -> {lock_path.name}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
