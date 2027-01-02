"""Pre-review diff audit and Debug-filtered clang-tidy runner for DiamondDogs.

Usage:
    python scripts/dev/audit_diff.py                     # audit modified + staged + untracked C++ files vs HEAD
    python scripts/dev/audit_diff.py --staged            # audit staged C++ changes only
    python scripts/dev/audit_diff.py --base <rev>        # audit diff against a git ref
    python scripts/dev/audit_diff.py path/to/file.cpp    # audit explicit file(s) in full
    python scripts/dev/audit_diff.py --no-tidy           # run invariant greps only
    python scripts/dev/audit_diff.py --full-tidy         # run all checks from .clang-tidy
"""

from __future__ import annotations

import argparse
import dataclasses
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
from typing import Iterable

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
CPP_EXTENSIONS = {".hpp", ".h", ".hxx", ".inl", ".cpp", ".cc", ".cxx"}
HEADER_EXTENSIONS = {".hpp", ".h", ".hxx"}
SOURCE_EXTENSIONS = {".cpp", ".cc", ".cxx"}

DEFAULT_TIDY_CHECKS = (
    "-*,"
    "misc-include-cleaner,"
    "misc-redundant-expression,"
    "misc-unused-using-decls,"
    "performance-*,"
    "-performance-no-int-to-ptr,"
    "readability-braces-around-statements,"
    "readability-function-cognitive-complexity,"
    "readability-math-missing-parentheses"
)


@dataclasses.dataclass(frozen=True)
class Finding:
    severity: str  # "FAIL" or "FLAG"
    rule_id: str
    path: str
    line: int
    message: str


@dataclasses.dataclass(frozen=True)
class LineRule:
    rule_id: str
    severity: str
    pattern: re.Pattern[str]
    message: str
    include_paths: tuple[str, ...] = ()
    exclude_paths: tuple[str, ...] = ()
    target: str = "code"  # "code", "comment", or "raw"


LINE_RULES: tuple[LineRule, ...] = (
    LineRule(
        rule_id="DD-STYLE-M-PREFIX",
        severity="FAIL",
        pattern=re.compile(r"(?<![.>])\bm_[A-Za-z][A-Za-z0-9_]*\b"),
        message="Forbidden 'm_' member prefix (use camelCase for private members).",
    ),
    LineRule(
        rule_id="DD-HDR-THIRD-PARTY",
        severity="FAIL",
        pattern=re.compile(
            r'^\s*#\s*include\s*[<"](?:nlohmann/json|entt/|vulkan/vulkan_core\.h|GLFW/glfw3\.h|sqlite3\.h)'
        ),
        message="Third-party or Vulkan/GLFW header leaked into a public include/ header; hide behind pimpl or forward declaration.",
        include_paths=("/include/",),
        exclude_paths=("modules/ImGuiModule/",),
        target="raw",
    ),
    LineRule(
        rule_id="DD-NO-EXCEPTIONS",
        severity="FAIL",
        pattern=re.compile(r"(?:\.value\(\s*\)|\bthrow\b|\bcatch\s*\(|\btry\s*(?:\{|$))"),
        message="Exceptions and std::expected::value() are banned; check has_value() and dereference *result, or return an error enum.",
    ),
    LineRule(
        rule_id="DD-NO-EXPECTED-VOID",
        severity="FAIL",
        pattern=re.compile(r"\bstd::expected\s*<\s*void\b"),
        message="std::expected<void, E> is banned; return the error/result enum directly.",
    ),
    LineRule(
        rule_id="DD-COLORPIPE-BYPASS",
        severity="FAIL",
        pattern=re.compile(r"(?:\bOfficialVulkan\b|\bInstallInputCallbacks\s*=\s*true\b)"),
        message="Windowed apps must present via ColorPipe + imgui_loom and route input via InputSystem (InstallInputCallbacks = false).",
        include_paths=("applications/",),
        exclude_paths=("ImGuiTest",),
    ),
    LineRule(
        rule_id="DD-RAW-SIMD",
        severity="FAIL",
        pattern=re.compile(r"\b(?:_mm_|_mm256_|_mm512_|wasm_v128_|wasm_f32x4_|wasm_f64x2_|wasm_i32x4_)"),
        message="Raw SIMD intrinsics are forbidden outside foundation/include/math/; use math::Vector, math::DoubleVector, or math::Batch.",
        exclude_paths=("foundation/include/math/",),
    ),
    LineRule(
        rule_id="DD-COMMENT-DOCS-LINK",
        severity="FAIL",
        pattern=re.compile(r"\bdocs/[A-Za-z0-9_./-]+"),
        message="Code comments must not point into untracked docs/; state the invariant directly.",
        target="comment",
    ),
    LineRule(
        rule_id="DD-LOCK-APPROVAL",
        severity="FLAG",
        pattern=re.compile(
            r"\bstd::(?:mutex|shared_mutex|recursive_mutex|timed_mutex|condition_variable|"
            r"condition_variable_any|lock_guard|unique_lock|scoped_lock|shared_lock)\b"
        ),
        message="Synchronization lock touched/added — requires explicit author approval (prefer atomics, ownership handoff, or single-threaded coalesce).",
    ),
    LineRule(
        rule_id="DD-SHARED-PTR",
        severity="FLAG",
        pattern=re.compile(r"\bstd::(?:shared_ptr|make_shared|weak_ptr)\b"),
        message="std::shared_ptr used — prefer flat std::vector or non-allocating counted RAII handles in single-threaded/store/UI code.",
    ),
    LineRule(
        rule_id="DD-STD-FUNCTION",
        severity="FLAG",
        pattern=re.compile(r"\bstd::function\s*<"),
        message="std::function used — prefer foundation::Delegate (foundation/include/utility/Delegate.hpp).",
    ),
    LineRule(
        rule_id="DD-STD-MAP",
        severity="FLAG",
        pattern=re.compile(r"\bstd::(?:unordered_map|map)\s*<"),
        message="std::map / std::unordered_map used — check whether foundation::DenseHashMap or a flat std::vector fits better.",
        include_paths=("modules/", "applications/"),
    ),
    LineRule(
        rule_id="DD-HAND-ISFINITE",
        severity="FLAG",
        pattern=re.compile(r"(?:\bIsFinite[A-Z][A-Za-z0-9_]*\s*\(|\bstd::isfinite\s*\()"),
        message="Hand-rolled finiteness check — check whether constexpr foundation::reflect::AllFinite<T> applies.",
        exclude_paths=("foundation/include/reflect/", "foundation/include/math/", "tests/"),
    ),
    LineRule(
        rule_id="DD-SCALAR-MATH",
        severity="FLAG",
        pattern=re.compile(
            r"(?:\b(?:Dot3|Cross3|Normalize3|Length3|QuatMul|Mat4Mul|TransformPoint3)\s*\(|"
            r"\bstd::sqrt\s*\([^;\n]*\*[^;\n]*\+)"
        ),
        message="Possible hand-rolled scalar 3D math — reuse foundation/include/math/{Math,MathDouble,Batch}.hpp.",
        exclude_paths=("foundation/include/math/", "tests/"),
    ),
    LineRule(
        rule_id="DD-IMGUI-BYPASS",
        severity="FLAG",
        pattern=re.compile(r"(?:\bImGui::GetIO\s*\(|\bAddTriangleFilled\s*\(|\bAddQuadFilled\s*\()"),
        message="Direct ImGui::GetIO() input read or ImDrawList triangle/quad draw — route input via InputSystem and 3D via Loom + Slang.",
        include_paths=("applications/", "modules/"),
        exclude_paths=("modules/ImGuiModule/", "modules/EditorUi/", "tests/"),
    ),
    LineRule(
        rule_id="DD-LITERAL-SCHEMA-HASH",
        severity="FLAG",
        pattern=re.compile(r"\bSchemaHash\s*=\s*0x[0-9a-fA-F]{12,16}"),
        message="Hand-typed SchemaHash literal — compute via foundation::reflect::SchemaHash<T>() and guard with module schemas.lock.json.",
    ),
)


def normalize_rel_path(path: pathlib.Path, root: pathlib.Path) -> str:
    try:
        rel = path.resolve().relative_to(root.resolve())
    except ValueError:
        rel = path
    return rel.as_posix()


def path_matches(rel_path: str, rule: LineRule) -> bool:
    if rel_path.startswith("third_party/"):
        return False
    if rule.include_paths and not any(token in rel_path for token in rule.include_paths):
        return False
    if rule.exclude_paths and any(token in rel_path for token in rule.exclude_paths):
        return False
    return True


def split_code_and_comment(text: str) -> list[tuple[str, str]]:
    """Splits a C++ file into (code_only, comment_only) per line, stripping string literals from code."""
    results: list[tuple[str, str]] = []
    in_block_comment = False

    for raw_line in text.splitlines():
        code_chars: list[str] = []
        comment_chars: list[str] = []
        i = 0
        n = len(raw_line)
        in_string = False
        string_quote = ""

        while i < n:
            ch = raw_line[i]
            nxt = raw_line[i + 1] if i + 1 < n else ""

            if in_block_comment:
                if ch == "*" and nxt == "/":
                    comment_chars.append("*/")
                    in_block_comment = False
                    i += 2
                    continue
                comment_chars.append(ch)
                i += 1
                continue

            if in_string:
                if ch == "\\" and i + 1 < n:
                    code_chars.append("  ")
                    i += 2
                    continue
                if ch == string_quote:
                    in_string = False
                code_chars.append(" ")
                i += 1
                continue

            if ch == "/" and nxt == "/":
                comment_chars.append(raw_line[i:])
                break

            if ch == "/" and nxt == "*":
                in_block_comment = True
                comment_chars.append("/*")
                i += 2
                continue

            if ch in ('"', "'"):
                in_string = True
                string_quote = ch
                code_chars.append(" ")
                i += 1
                continue

            code_chars.append(ch)
            i += 1

        results.append(("".join(code_chars), "".join(comment_chars)))

    return results


def check_dual_header_guard(rel_path: str, text: str) -> list[Finding]:
    has_pragma_once = bool(re.search(r"^\s*#\s*pragma\s+once\b", text, re.MULTILINE))
    ifndef_match = re.search(r"^\s*#\s*ifndef\s+([A-Z0-9_]+)\b", text, re.MULTILINE)
    has_define = False
    has_endif_tag = False
    if ifndef_match:
        guard = ifndef_match.group(1)
        has_define = bool(re.search(rf"^\s*#\s*define\s+{re.escape(guard)}\b", text, re.MULTILINE))
        has_endif_tag = bool(re.search(rf"^\s*#\s*endif\s*//\s*!?{re.escape(guard)}\b", text, re.MULTILINE))

    if has_pragma_once and ifndef_match and has_define and has_endif_tag:
        return []

    return [
        Finding(
            severity="FAIL",
            rule_id="DD-HEADER-GUARD",
            path=rel_path,
            line=1,
            message="Header must use both #pragma once and #ifndef/#define/#endif // !GUARD_NAME.",
        )
    ]


def audit_file_text(
    rel_path: str,
    text: str,
    changed_lines: set[int] | None,
    check_guard: bool,
) -> list[Finding]:
    findings: list[Finding] = []
    if rel_path.startswith("third_party/"):
        return findings

    if check_guard and pathlib.Path(rel_path).suffix.lower() in HEADER_EXTENSIONS:
        findings.extend(check_dual_header_guard(rel_path, text))

    raw_lines = text.splitlines()
    split_lines = split_code_and_comment(text)
    applicable_rules = [rule for rule in LINE_RULES if path_matches(rel_path, rule)]

    for idx, (code_part, comment_part) in enumerate(split_lines, start=1):
        if changed_lines is not None and idx not in changed_lines:
            continue
        raw_line = raw_lines[idx - 1]
        for rule in applicable_rules:
            haystack = raw_line if rule.target == "raw" else (comment_part if rule.target == "comment" else code_part)
            if not haystack:
                continue
            if rule.pattern.search(haystack):
                findings.append(
                    Finding(
                        severity=rule.severity,
                        rule_id=rule.rule_id,
                        path=rel_path,
                        line=idx,
                        message=rule.message,
                    )
                )

    return findings


def run_git(args: list[str], cwd: pathlib.Path) -> str:
    proc = subprocess.run(
        ["git", *args],
        cwd=str(cwd),
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        check=False,
    )
    if proc.returncode != 0:
        raise RuntimeError(f"git {' '.join(args)} failed: {proc.stderr.strip()}")
    return proc.stdout


def parse_unified_diff_lines(diff_text: str) -> tuple[dict[str, set[int]], set[str]]:
    """Returns (added_line_numbers_by_file, newly_added_files)."""
    lines_by_file: dict[str, set[int]] = {}
    new_files: set[str] = set()
    current_file: str | None = None
    current_line = 0
    saw_dev_null_minus = False

    for line in diff_text.splitlines():
        if line.startswith("diff --git "):
            current_file = None
            saw_dev_null_minus = False
            continue
        if line == "--- /dev/null":
            saw_dev_null_minus = True
            continue
        if line.startswith("+++ b/"):
            current_file = line[6:].strip()
            if saw_dev_null_minus:
                new_files.add(current_file)
            lines_by_file.setdefault(current_file, set())
            continue
        if line.startswith("@@ "):
            match = re.search(r"\+(\d+)(?:,(\d+))?", line)
            if match:
                current_line = int(match.group(1))
            continue
        if current_file is None:
            continue
        if line.startswith("+") and not line.startswith("+++"):
            lines_by_file[current_file].add(current_line)
            current_line += 1
        elif line.startswith("-") and not line.startswith("---"):
            continue
        elif line.startswith(" "):
            current_line += 1

    return lines_by_file, new_files


def collect_git_targets(
    root: pathlib.Path,
    staged: bool,
    base: str | None,
) -> tuple[dict[str, set[int] | None], set[str]]:
    """Returns (file -> set of added lines or None for whole-file, set of newly created files)."""
    targets: dict[str, set[int] | None] = {}
    new_files: set[str] = set()

    if base:
        diff_text = run_git(["diff", "--unified=0", "--no-color", base], root)
    elif staged:
        diff_text = run_git(["diff", "--cached", "--unified=0", "--no-color"], root)
    else:
        diff_text = run_git(["diff", "HEAD", "--unified=0", "--no-color"], root)

    diff_lines, diff_new = parse_unified_diff_lines(diff_text)
    for rel, lines in diff_lines.items():
        if pathlib.Path(rel).suffix.lower() in CPP_EXTENSIONS and (root / rel).is_file():
            targets[rel] = lines
    new_files.update(diff_new)

    if not staged and not base:
        untracked = run_git(["ls-files", "--others", "--exclude-standard"], root)
        for rel in untracked.splitlines():
            rel = rel.strip()
            if not rel or rel.startswith("third_party/"):
                continue
            if pathlib.Path(rel).suffix.lower() in CPP_EXTENSIONS and (root / rel).is_file():
                targets[rel] = None
                new_files.add(rel)

    return targets, new_files


def ensure_debug_compile_commands(build_dir: pathlib.Path) -> pathlib.Path | None:
    """Filters Ninja Multi-Config compile_commands.json to Debug entries so clang-tidy never picks unbuilt configs."""
    src_db = build_dir / "compile_commands.json"
    if not src_db.is_file():
        return None

    cache_dir = build_dir / ".audit_debug_cc"
    dst_db = cache_dir / "compile_commands.json"
    meta_file = cache_dir / "source_stat.json"

    stat = src_db.stat()
    sig = {"mtime_ns": stat.st_mtime_ns, "size": stat.st_size}
    if dst_db.is_file() and meta_file.is_file():
        try:
            if json.loads(meta_file.read_text(encoding="utf-8")) == sig:
                return cache_dir
        except (OSError, json.JSONDecodeError):
            pass

    entries = json.loads(src_db.read_text(encoding="utf-8"))
    by_file: dict[str, dict[str, object]] = {}

    for entry in entries:
        cmd = str(entry.get("command", ""))
        file_key = os.path.normcase(os.path.normpath(str(entry.get("file", ""))))
        is_debug = (
            "\\Debug\\" in cmd
            or "/Debug/" in cmd
            or "CMakeFiles\\" in cmd and "\\Debug\\" in cmd
            or "-D_DEBUG" in cmd
            or "/MDd" in cmd
        )
        if is_debug:
            by_file[file_key] = entry
        elif file_key not in by_file:
            by_file[file_key] = entry

    cache_dir.mkdir(parents=True, exist_ok=True)
    dst_db.write_text(json.dumps(list(by_file.values()), indent=2), encoding="utf-8")
    meta_file.write_text(json.dumps(sig), encoding="utf-8")
    return cache_dir


def resolve_tidy_sources(files: Iterable[str], root: pathlib.Path, debug_db_dir: pathlib.Path) -> list[str]:
    """Maps changed C++ files (including headers) to concrete source files present in compile_commands.json."""
    db_entries = json.loads((debug_db_dir / "compile_commands.json").read_text(encoding="utf-8"))
    known_sources = {
        os.path.normcase(os.path.normpath(str(e["file"]))): str(e["file"])
        for e in db_entries
        if "file" in e
    }
    selected: list[str] = []
    seen: set[str] = set()

    for rel in sorted(files):
        abs_path = (root / rel).resolve()
        suffix = abs_path.suffix.lower()
        candidates: list[pathlib.Path] = []
        if suffix in SOURCE_EXTENSIONS:
            candidates.append(abs_path)
        elif suffix in HEADER_EXTENSIONS:
            # Try sibling .cpp or ../src/<stem>.cpp for module headers.
            candidates.append(abs_path.with_suffix(".cpp"))
            for parent in abs_path.parents:
                if parent.name == "include":
                    src_candidate = parent.parent / "src" / f"{abs_path.stem}.cpp"
                    candidates.append(src_candidate)
                    break

        for cand in candidates:
            key = os.path.normcase(os.path.normpath(str(cand)))
            if key in known_sources and key not in seen:
                seen.add(key)
                selected.append(known_sources[key])

    return selected


def run_clang_tidy(
    sources: list[str],
    debug_db_dir: pathlib.Path,
    checks: str | None,
    root: pathlib.Path,
) -> tuple[int, list[str]]:
    if not sources:
        return 0, []
    clang_tidy = shutil.which("clang-tidy")
    if not clang_tidy:
        return 0, ["clang-tidy not found on PATH; skipped."]

    cmd = [clang_tidy, "-p", str(debug_db_dir), "--quiet"]
    if checks:
        cmd.append(f"-checks={checks}")
    cmd.extend(sources)

    proc = subprocess.run(
        cmd,
        cwd=str(root),
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        check=False,
    )
    diag_lines: list[str] = []
    for line in (proc.stdout + "\n" + proc.stderr).splitlines():
        if re.search(r":\d+:\d+:\s+(warning|error):", line):
            diag_lines.append(line)
    return len(diag_lines), diag_lines


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Pre-review DiamondDogs diff & clang-tidy audit.")
    parser.add_argument("files", nargs="*", help="Explicit files to audit in full (defaults to git diff vs HEAD).")
    parser.add_argument("--staged", action="store_true", help="Audit staged changes only.")
    parser.add_argument("--base", help="Audit diff against a specific git ref.")
    parser.add_argument("--whole-file", action="store_true", help="Check all lines of modified files, not only diff hunks.")
    parser.add_argument("--no-tidy", action="store_true", help="Skip clang-tidy and run invariant greps only.")
    parser.add_argument("--full-tidy", action="store_true", help="Run full .clang-tidy check set instead of targeted diff set.")
    parser.add_argument("--tidy-checks", help="Override clang-tidy -checks=... argument.")
    parser.add_argument("--build-dir", default="build/ninja-clang-cl", help="Build directory containing compile_commands.json.")
    parser.add_argument("--strict-flags", action="store_true", help="Exit non-zero when review flags are present.")
    args = parser.parse_args(argv)

    root = REPO_ROOT
    if args.files:
        targets: dict[str, set[int] | None] = {}
        new_files: set[str] = set()
        for raw in args.files:
            p = pathlib.Path(raw)
            if not p.is_absolute():
                p = root / p
            if not p.is_file():
                print(f"error: file not found: {raw}", file=sys.stderr)
                return 2
            rel = normalize_rel_path(p, root)
            targets[rel] = None
            if p.suffix.lower() in HEADER_EXTENSIONS:
                new_files.add(rel)
    else:
        targets, new_files = collect_git_targets(root, staged=args.staged, base=args.base)

    if not targets:
        print("audit_diff: no C++ files in scope. PASS (0 fails, 0 flags, 0 clang-tidy diagnostics).")
        return 0

    all_findings: list[Finding] = []
    for rel, changed_lines in sorted(targets.items()):
        text = (root / rel).read_text(encoding="utf-8", errors="replace")
        line_filter = None if (args.whole_file or changed_lines is None) else changed_lines
        all_findings.extend(
            audit_file_text(
                rel_path=rel,
                text=text,
                changed_lines=line_filter,
                check_guard=(rel in new_files),
            )
        )

    tidy_diags: list[str] = []
    tidy_sources: list[str] = []
    if not args.no_tidy:
        build_dir = pathlib.Path(args.build_dir)
        if not build_dir.is_absolute():
            build_dir = root / build_dir
        debug_db_dir = ensure_debug_compile_commands(build_dir)
        if debug_db_dir is None:
            print(f"warning: {build_dir / 'compile_commands.json'} not found; skipping clang-tidy.", file=sys.stderr)
        else:
            tidy_sources = resolve_tidy_sources(targets.keys(), root, debug_db_dir)
            checks = None if args.full_tidy else (args.tidy_checks or DEFAULT_TIDY_CHECKS)
            _, tidy_diags = run_clang_tidy(tidy_sources, debug_db_dir, checks, root)

    fails = [f for f in all_findings if f.severity == "FAIL"]
    flags = [f for f in all_findings if f.severity == "FLAG"]

    for item in fails:
        print(f"FAIL [{item.rule_id}] {item.path}:{item.line}: {item.message}")
    for item in flags:
        print(f"FLAG [{item.rule_id}] {item.path}:{item.line}: {item.message}")
    for diag in tidy_diags:
        print(f"TIDY {diag}")

    status = "PASS"
    exit_code = 0
    if fails or tidy_diags or (args.strict_flags and flags):
        status = "FAIL"
        exit_code = 1

    print(
        f"audit_diff: {status} — {len(targets)} file(s) scanned, {len(tidy_sources)} TU(s) tidied | "
        f"{len(fails)} fail(s), {len(flags)} review flag(s), {len(tidy_diags)} clang-tidy diagnostic(s)."
    )
    return exit_code


if __name__ == "__main__":
    raise SystemExit(main())
