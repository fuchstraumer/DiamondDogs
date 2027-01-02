"""Pre-review diff audit, agent clang-tidy runner, and LLVM IR clone detector for DiamondDogs.

Usage:
    python scripts/dev/audit_diff.py                     # audit modified + staged + untracked C++ files vs HEAD
    python scripts/dev/audit_diff.py --staged            # audit staged C++ changes only
    python scripts/dev/audit_diff.py --base <rev>        # audit diff against a git ref
    python scripts/dev/audit_diff.py --commit <rev>      # audit files touched by a specific commit (on current tree)
    python scripts/dev/audit_diff.py path/to/file.cpp    # audit explicit file(s) in full
    python scripts/dev/audit_diff.py --no-tidy           # run invariant greps only
    python scripts/dev/audit_diff.py --repo-tidy         # use root .clang-tidy instead of scripts/dev/clang-tidy-agent.yaml
    python scripts/dev/audit_diff.py --no-ir-clones      # skip LLVM IR duplicate-function detection
"""

from __future__ import annotations

import argparse
import concurrent.futures
import dataclasses
import hashlib
import json
import os
import pathlib
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
from typing import Iterable

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
AGENT_TIDY_CONFIG = REPO_ROOT / "scripts" / "dev" / "clang-tidy-agent.yaml"
CPP_EXTENSIONS = {".hpp", ".h", ".hxx", ".inl", ".cpp", ".cc", ".cxx"}
HEADER_EXTENSIONS = {".hpp", ".h", ".hxx"}
SOURCE_EXTENSIONS = {".cpp", ".cc", ".cxx"}

# Used only when --repo-tidy is requested (default uses scripts/dev/clang-tidy-agent.yaml).
REPO_DEFAULT_TIDY_CHECKS = (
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

IR_MIN_INSTRUCTIONS = 10
IR_SHINGLE_SIZE = 4
IR_CLONE_THRESHOLD = 0.78
IR_EXTRACTOR_VERSION = 1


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
            r'^\s*#\s*include\s*[<"](?:nlohmann/json|entt/|vulkan/vulkan_core\.h|GLFW/glfw3\.h|sqlite3\.h|'
            r'stb_image\.h|ufbx\.h|meshoptimizer\.h|encoder/basisu_comp\.h|transcoder/basisu_transcoder\.h)'
        ),
        message="Third-party or Vulkan/GLFW header leaked into a public include/ header; hide behind pimpl or forward declaration.",
        include_paths=("/include/",),
        exclude_paths=("modules/ImGuiModule/",),
        target="raw",
    ),
    LineRule(
        rule_id="DD-HOST-UNTRUSTED-DECODE",
        severity="FAIL",
        pattern=re.compile(
            r'^\s*#\s*include\s*[<"](?:stb_image\.h|ufbx\.h|tiny_obj_loader\.h|encoder/basisu_comp\.h|basisu_comp\.h)'
        ),
        message="Untrusted external file decoder included in host library/app code; isolate decoding inside a child-process tool under tools/.",
        include_paths=("modules/", "applications/"),
        exclude_paths=("/tools/", "tests/"),
        target="raw",
    ),
    LineRule(
        rule_id="DD-SCHEMA-TEST-SWITCH",
        severity="FAIL",
        pattern=re.compile(r"\b(?:SimulateCrash|TestOnly[A-Za-z0-9_]*)\b"),
        message="Test-only switch ('SimulateCrash'/'TestOnly*') found in non-test/non-tool code; keep test hooks out of shipped schemas and params.",
        include_paths=("modules/", "applications/"),
        exclude_paths=("tests/", "/tools/"),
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
    LineRule(
        rule_id="DD-SCHEMA-MANUAL-JSON",
        severity="FLAG",
        pattern=re.compile(r'\b(?:data|json|doc|obj)\.value\s*\(\s*"'),
        message="Manual JSON .value(\"Field\", default) in cook/asset code — decode into the reflected struct via JsonDecode so defaults and FieldRange stay single-source.",
        include_paths=("modules/Verity/cc/", "modules/Assets/"),
        exclude_paths=("tests/",),
        target="raw",
    ),
    LineRule(
        rule_id="DD-BINARY-BOUNDS-OVERFLOW",
        severity="FLAG",
        pattern=re.compile(
            r"\(\s*[A-Za-z0-9_.]*(?:Offset|First|Start|Begin|Pos|Cursor)[A-Za-z0-9_.]*\s*\+\s*"
            r"[A-Za-z0-9_.]*(?:Count|Size|Len|Length|Bytes)[A-Za-z0-9_.]*\s*\)\s*(?:>|>=)"
        ),
        message="Potential 32-bit integer overflow in (offset + count) > total check — write count > (total - offset) or widen to uint64_t.",
        include_paths=("modules/", "foundation/", "applications/"),
        exclude_paths=("tests/",),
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
    in_raw_string = False
    raw_end = ""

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

            if in_raw_string:
                if raw_line.startswith(raw_end, i):
                    code_chars.append(" " * len(raw_end))
                    i += len(raw_end)
                    in_raw_string = False
                    raw_end = ""
                    continue
                code_chars.append(" ")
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

            if ch == "R" and nxt == '"':
                prefix_ok = (
                    i == 0
                    or not (raw_line[i - 1].isalnum() or raw_line[i - 1] == "_")
                    or (
                        raw_line[i - 1] in ("u", "U", "L")
                        and (i == 1 or not (raw_line[i - 2].isalnum() or raw_line[i - 2] == "_"))
                    )
                    or (
                        i >= 2
                        and raw_line[i - 2 : i] == "u8"
                        and (i == 2 or not (raw_line[i - 3].isalnum() or raw_line[i - 3] == "_"))
                    )
                )
                if prefix_ok:
                    open_paren = raw_line.find("(", i + 2)
                    if open_paren != -1:
                        delim = raw_line[i + 2 : open_paren]
                        if len(delim) <= 16 and not any(c.isspace() or c in ("\\", ")") for c in delim):
                            in_raw_string = True
                            raw_end = ")" + delim + '"'
                            code_chars.append(" " * (open_paren + 1 - i))
                            i = open_paren + 1
                            continue

            if ch == "'" and 0 < i < n - 1 and raw_line[i - 1].isalnum() and raw_line[i + 1].isalnum():
                code_chars.append(ch)
                i += 1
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


def check_cc_kind_contracts(
    rel_path: str,
    text: str,
    changed_lines: set[int] | None,
) -> list[Finding]:
    """Checks cc::Kind definitions and implementations for Disk cache, ParamsSchema, RamBytes, and Workers()."""
    if "tests/" in rel_path or rel_path.startswith("modules/ContentCompiler/"):
        return []

    findings: list[Finding] = []
    lines = [code_part for code_part, _ in split_code_and_comment(text)]

    # 1. Header check: struct FooKind { ... static constexpr std::array Slots ... Outputs ... }
    if pathlib.Path(rel_path).suffix.lower() in HEADER_EXTENSIONS:
        kind_re = re.compile(r"^\s*struct\s+([A-Z][A-Za-z0-9_]*Kind)\b")
        for idx, line in enumerate(lines, start=1):
            m = kind_re.match(line)
            if not m:
                continue
            kind_name = m.group(1)
            # Extract struct body up to matching closing brace.
            depth = 0
            saw_open = False
            end_idx = idx
            for j in range(idx - 1, len(lines)):
                for ch in lines[j]:
                    if ch == "{":
                        depth += 1
                        saw_open = True
                    elif ch == "}":
                        depth -= 1
                end_idx = j + 1
                if saw_open and depth <= 0:
                    break
            body = "\n".join(lines[idx - 1 : end_idx])
            if "Slots" not in body or "Outputs" not in body or "Run(" not in body:
                continue
            if changed_lines is not None and not any(ln in changed_lines for ln in range(idx, end_idx + 1)):
                continue

            if "StoreUse::Disk" not in body:
                findings.append(
                    Finding(
                        severity="FLAG",
                        rule_id="DD-CC-DISK-CACHE",
                        path=rel_path,
                        line=idx,
                        message=f"{kind_name} does not set StoreUse::Disk — results will recook on every restart.",
                    )
                )
            if "ParamsSchema" not in body:
                findings.append(
                    Finding(
                        severity="FLAG",
                        rule_id="DD-CC-PARAMS-SCHEMA",
                        path=rel_path,
                        line=idx,
                        message=f"{kind_name} does not set ParamsSchema (and check that third-party versions are folded into Version).",
                    )
                )
            if "RamBytes(" not in body:
                findings.append(
                    Finding(
                        severity="FLAG",
                        rule_id="DD-CC-RAM-BYTES",
                        path=rel_path,
                        line=idx,
                        message=f"{kind_name} does not declare RamBytes() — Executor memory budgeting cannot account for it.",
                    )
                )

    # 2. Source check: non-trivial CPU Kind::Run should offload via context.Workers() or cc::RunTool().
    if pathlib.Path(rel_path).suffix.lower() in SOURCE_EXTENSIONS:
        run_re = re.compile(r"\b([A-Z][A-Za-z0-9_]*Kind)::Run\s*\(")
        for idx, line in enumerate(lines, start=1):
            m = run_re.search(line)
            if not m:
                continue
            kind_name = m.group(1)
            depth = 0
            saw_open = False
            end_idx = idx
            for j in range(idx - 1, len(lines)):
                for ch in lines[j]:
                    if ch == "{":
                        depth += 1
                        saw_open = True
                    elif ch == "}":
                        depth -= 1
                end_idx = j + 1
                if saw_open and depth <= 0:
                    break
            body = "\n".join(lines[idx - 1 : end_idx])
            line_span = end_idx - idx + 1
            if line_span < 35:
                continue
            if changed_lines is not None and not any(ln in changed_lines for ln in range(idx, end_idx + 1)):
                continue

            uses_worker_or_tool = (
                "Workers()" in body
                or "RunTool(" in body
                or "Record(" in body
                or "GpuBatch" in body
            )
            if not uses_worker_or_tool:
                findings.append(
                    Finding(
                        severity="FLAG",
                        rule_id="DD-CC-WORKER-OFFLOAD",
                        path=rel_path,
                        line=idx,
                        message=f"{kind_name}::Run ({line_span} lines) runs CPU work synchronously on the Executor thread without context.Workers() or cc::RunTool().",
                    )
                )

    return findings


def check_hand_enum_ladders(
    rel_path: str,
    text: str,
    changed_lines: set[int] | None,
) -> list[Finding]:
    """Flags hand-written string-to-enum if/else ladders (>= 4 string checks) in Verity/Assets."""
    if "tests/" in rel_path:
        return []
    if not ("modules/Verity/" in rel_path or "modules/Assets/" in rel_path):
        return []
    if pathlib.Path(rel_path).suffix.lower() not in SOURCE_EXTENSIONS:
        return []

    findings: list[Finding] = []
    lines = text.splitlines()
    # Scan for clusters of `if (x == "Literal")` followed closely by `return SomeEnum::Case;`
    cmp_re = re.compile(r'\bif\s*\([^)]*==\s*"[A-Za-z0-9_]+"')
    ret_enum_re = re.compile(r"\breturn\s+[A-Za-z0-9_:]+::[A-Z][A-Za-z0-9_]*\s*;")

    i = 0
    n = len(lines)
    while i < n:
        if cmp_re.search(lines[i]):
            start_line = i + 1
            hits = 0
            j = i
            # Walk up to 60 lines inside the same block.
            while j < min(n, i + 60):
                if cmp_re.search(lines[j]):
                    window = "\n".join(lines[j : min(n, j + 4)])
                    if ret_enum_re.search(window):
                        hits += 1
                j += 1
            if hits >= 4:
                if changed_lines is None or any(ln in changed_lines for ln in range(start_line, j + 1)):
                    findings.append(
                        Finding(
                            severity="FLAG",
                            rule_id="DD-HAND-ENUM-LADDER",
                            path=rel_path,
                            line=start_line,
                            message="Hand-written string-to-enum parser ladder — use foundation::reflect::FindEnumCase or reflected JsonDecode.",
                        )
                    )
                i = j
                continue
        i += 1

    return findings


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

    findings.extend(check_cc_kind_contracts(rel_path, text, changed_lines))
    findings.extend(check_hand_enum_ladders(rel_path, text, changed_lines))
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
    commit: str | None,
) -> tuple[dict[str, set[int] | None], set[str]]:
    """Returns (file -> set of added lines or None for whole-file, set of newly created files)."""
    targets: dict[str, set[int] | None] = {}
    new_files: set[str] = set()

    if commit:
        diff_text = run_git(["diff", "--unified=0", "--no-color", f"{commit}~1", commit], root)
    elif base:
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

    if not staged and not base and not commit:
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
            or ("CMakeFiles\\" in cmd and "\\Debug\\" in cmd)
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


def load_compile_db_map(debug_db_dir: pathlib.Path) -> dict[str, dict[str, object]]:
    db_entries = json.loads((debug_db_dir / "compile_commands.json").read_text(encoding="utf-8"))
    return {
        os.path.normcase(os.path.normpath(str(e["file"]))): e
        for e in db_entries
        if "file" in e
    }


def resolve_tidy_sources(files: Iterable[str], root: pathlib.Path, debug_db_dir: pathlib.Path) -> list[str]:
    """Maps changed C++ files (including headers) to concrete source files present in compile_commands.json."""
    known_sources = load_compile_db_map(debug_db_dir)
    selected: list[str] = []
    seen: set[str] = set()

    for rel in sorted(files):
        abs_path = (root / rel).resolve()
        suffix = abs_path.suffix.lower()
        candidates: list[pathlib.Path] = []
        if suffix in SOURCE_EXTENSIONS:
            candidates.append(abs_path)
        elif suffix in HEADER_EXTENSIONS:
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
                selected.append(str(known_sources[key]["file"]))

    return selected


def run_clang_tidy(
    sources: list[str],
    debug_db_dir: pathlib.Path,
    checks: str | None,
    config_file: pathlib.Path | None,
    root: pathlib.Path,
) -> tuple[int, list[str]]:
    if not sources:
        return 0, []
    clang_tidy = shutil.which("clang-tidy")
    if not clang_tidy:
        return 0, ["clang-tidy not found on PATH; skipped."]

    cmd = [clang_tidy, "-p", str(debug_db_dir), "--quiet"]
    if config_file is not None and config_file.is_file():
        cmd.append(f"--config-file={config_file}")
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


# --- LLVM IR Clone Detection ---

_IR_DEFINE_RE = re.compile(r'^define\s+(dso_local|internal)\s+.*?@(?:"([^"]+)"|([^\s(]+))\(')
_IR_OPCODE_RE = re.compile(r"^\s*(?:%[^\s=]+\s*=\s*)?([a-z][a-z0-9._]*)\b(.*)$")
_IR_TYPE_RE = re.compile(r"\b(i1|i8|i16|i32|i64|i128|float|double|ptr|void|<\d+\s*x\s*[a-z0-9]+>)\b")
_IR_SKIP_NAMESPACES = {"std", "nlohmann", "testing", "DirectX", "basisu", "basist", "entt"}


def pretty_msvc_symbol(mangled: str) -> str | None:
    """Extracts a readable qualified name from an MSVC-mangled symbol, skipping ctors/dtors/STL."""
    if not mangled.startswith("?"):
        if mangled in ("main", "WinMain"):
            return mangled
        return None
    # Skip compiler-generated ctors/dtors/operators/thunks/templates.
    if mangled.startswith(("??", "?$")):
        return None
    end = mangled.find("@@")
    if end == -1:
        return None
    prefix = mangled[1:end]
    if "?$" in prefix or "<lambda" in prefix:
        return None
    parts = prefix.split("@")
    cleaned: list[str] = []
    for p in reversed(parts):
        if not p:
            continue
        if p in _IR_SKIP_NAMESPACES:
            return None
        if p.startswith("?A0x"):
            cleaned.append("(anon)")
        elif p.startswith("?"):
            return None
        else:
            cleaned.append(p)
    return "::".join(cleaned) if cleaned else None


def extract_ir_function_shingles(ll_text: str) -> list[tuple[str, int, set[str]]]:
    """Parses TU-defined LLVM IR functions into (display_name, instr_count, shingle_set)."""
    results: list[tuple[str, int, set[str]]] = []
    current_name: str | None = None
    tokens: list[str] = []

    for line in ll_text.splitlines():
        if current_name is None:
            m = _IR_DEFINE_RE.match(line)
            if m and line.rstrip().endswith("{"):
                sym = m.group(2) if m.group(2) is not None else m.group(3)
                pretty = pretty_msvc_symbol(sym)
                if pretty is not None:
                    current_name = pretty
                    tokens = []
            continue

        stripped = line.strip()
        if stripped == "}":
            if len(tokens) >= IR_MIN_INSTRUCTIONS:
                shingles = {
                    "|".join(tokens[i : i + IR_SHINGLE_SIZE])
                    for i in range(0, len(tokens) - IR_SHINGLE_SIZE + 1)
                }
                if shingles:
                    results.append((current_name, len(tokens), shingles))
            current_name = None
            tokens = []
            continue

        if not stripped or stripped.startswith(";") or stripped.endswith(":"):
            continue
        if "@llvm.dbg." in stripped or "@llvm.lifetime." in stripped or "@llvm.experimental." in stripped:
            continue

        op_match = _IR_OPCODE_RE.match(stripped)
        if not op_match:
            continue
        opcode = op_match.group(1)
        rest = op_match.group(2)
        if opcode in ("phi", "br", "switch", "ret", "unreachable"):
            tokens.append(opcode)
        else:
            ty_match = _IR_TYPE_RE.search(rest)
            ty = ty_match.group(1).replace(" ", "") if ty_match else ""
            tokens.append(f"{opcode}:{ty}" if ty else opcode)

    return results


def strip_compile_flags(entry: dict[str, object]) -> tuple[list[str], str]:
    raw_cmd = str(entry["command"])
    args = shlex.split(raw_cmd, posix=False)
    filtered: list[str] = []
    for a in args:
        if len(a) >= 2 and a[0] == '"' and a[-1] == '"':
            au = a[1:-1]
        else:
            au = a
        au = au.replace('\\"', '"')
        if au in ("/c", "-c", "/Zi", "/Od", "/Ob0", "/RTC1", "/JMC", "--"):
            continue
        # Strip object/PDB/PCH binary flags (keep /FI forced includes so PCH headers still parse at -O1).
        if au.startswith(("/Fo", "/Fd", "/FS", "/Yu", "/Fp", "/Yc")):
            continue
        filtered.append(au)

    src = filtered.pop()
    return filtered, src


def build_preprocess_command(entry: dict[str, object]) -> list[str]:
    filtered, src = strip_compile_flags(entry)
    return filtered + ["-clang:-E", "--", src]


def build_ir_command(entry: dict[str, object], out_ll: str) -> list[str]:
    filtered, src = strip_compile_flags(entry)
    return filtered + [
        "-clang:-S",
        "-clang:-emit-llvm",
        "-clang:-O1",
        "-clang:-fno-inline",
        "-clang:-g0",
        f"-clang:-o{out_ll}",
        "--",
        src,
    ]


def compute_ir_cache_key(
    entry: dict[str, object],
    preprocessed_bytes: bytes,
    extractor_version: int = IR_EXTRACTOR_VERSION,
) -> str:
    hasher = hashlib.sha256()
    hasher.update(f"v{extractor_version}\0".encode("utf-8"))
    hasher.update(str(entry.get("command", "")).encode("utf-8"))
    hasher.update(b"\0")
    hasher.update(preprocessed_bytes)
    return hasher.hexdigest()[:16]


def compute_ir_fingerprints_for_sources(
    sources: list[str],
    debug_db_dir: pathlib.Path,
    root: pathlib.Path,
) -> tuple[dict[str, list[dict[str, object]]], list[tuple[str, str]]]:
    """Emits LLVM IR for each source TU (cached by preprocessed TU, command, and extractor version)."""
    db_map = load_compile_db_map(debug_db_dir)
    cache_path = debug_db_dir / "ir_fingerprints.json"
    cache: dict[str, dict[str, object]] = {}
    if cache_path.is_file():
        try:
            cache = json.loads(cache_path.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError):
            cache = {}

    updated = False
    out: dict[str, list[dict[str, object]]] = {}
    failures: list[tuple[str, str]] = []
    to_preprocess: list[tuple[str, dict[str, object]]] = []
    to_compile: list[tuple[str, str, dict[str, object]]] = []

    for src in sources:
        src_path = pathlib.Path(src)
        if not src_path.is_file():
            continue
        rel = normalize_rel_path(src_path, root)
        if "tests/" in rel:
            continue
        key = os.path.normcase(os.path.normpath(src))
        entry = db_map.get(key)
        if entry is None:
            failures.append((rel, "missing entry in compile_commands.json"))
            continue
        to_preprocess.append((rel, entry))

    def _preprocess_one(
        item: tuple[str, dict[str, object]],
    ) -> tuple[str, dict[str, object], str | None, str | None]:
        rel, entry = item
        cmd = build_preprocess_command(entry)
        try:
            proc = subprocess.run(
                cmd,
                cwd=str(entry["directory"]),
                capture_output=True,
                check=False,
            )
        except OSError as exc:
            return rel, entry, None, f"preprocess failed: {exc}"
        if proc.returncode != 0:
            diag_text = (proc.stderr or proc.stdout).decode("utf-8", errors="replace").strip()
            first_line = next((ln.strip() for ln in diag_text.splitlines() if ln.strip()), "")
            detail = (
                f"preprocess failed (exit {proc.returncode}): {first_line}"
                if first_line
                else f"preprocess failed (exit {proc.returncode})"
            )
            return rel, entry, None, detail
        cache_key = compute_ir_cache_key(entry, proc.stdout, IR_EXTRACTOR_VERSION)
        return rel, entry, cache_key, None

    if to_preprocess:
        workers = min(4, len(to_preprocess))
        with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as pool:
            for rel, entry, cache_key, err in pool.map(_preprocess_one, to_preprocess):
                if cache_key is None:
                    failures.append((rel, err or "preprocess failed"))
                    continue
                cached = cache.get(rel)
                if (
                    cached
                    and cached.get("hash") == cache_key
                    and cached.get("version") == IR_EXTRACTOR_VERSION
                ):
                    out[rel] = list(cached.get("functions", []))
                    continue
                to_compile.append((rel, cache_key, entry))

    def _emit_one(
        item: tuple[str, str, dict[str, object]],
    ) -> tuple[str, str, list[dict[str, object]] | None, str | None]:
        rel, cache_key, entry = item
        with tempfile.NamedTemporaryFile(suffix=".ll", delete=False) as tf:
            out_ll = tf.name
        try:
            cmd = build_ir_command(entry, out_ll)
            try:
                proc = subprocess.run(
                    cmd,
                    cwd=str(entry["directory"]),
                    capture_output=True,
                    text=True,
                    encoding="utf-8",
                    errors="replace",
                    check=False,
                )
            except OSError as exc:
                return rel, cache_key, None, str(exc)
            if proc.returncode != 0:
                diag_text = (proc.stderr or proc.stdout).strip()
                first_line = next((ln.strip() for ln in diag_text.splitlines() if ln.strip()), "")
                detail = f"exit {proc.returncode}: {first_line}" if first_line else f"exit {proc.returncode}"
                return rel, cache_key, None, detail
            ll_text = pathlib.Path(out_ll).read_text(encoding="utf-8", errors="replace")
            funcs = [
                {"name": name, "instrs": instrs, "shingles": sorted(shingles)}
                for name, instrs, shingles in extract_ir_function_shingles(ll_text)
            ]
            return rel, cache_key, funcs, None
        finally:
            pathlib.Path(out_ll).unlink(missing_ok=True)

    if to_compile:
        workers = min(4, len(to_compile))
        with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as pool:
            for rel, cache_key, funcs, err in pool.map(_emit_one, to_compile):
                if funcs is None:
                    failures.append((rel, err or "unknown error"))
                    continue
                cache[rel] = {"version": IR_EXTRACTOR_VERSION, "hash": cache_key, "functions": funcs}
                out[rel] = funcs
                updated = True

    if updated:
        cache_path.write_text(json.dumps(cache), encoding="utf-8")

    return out, failures


def find_ir_clones(
    target_fps: dict[str, list[dict[str, object]]],
    threshold: float = IR_CLONE_THRESHOLD,
) -> list[Finding]:
    """Groups project functions whose normalized LLVM IR 4-gram Jaccard similarity >= threshold into clusters."""
    flat: list[tuple[str, str, int, set[str]]] = []
    for rel, funcs in sorted(target_fps.items()):
        for fn in funcs:
            shingles = set(fn["shingles"])  # type: ignore[arg-type]
            flat.append((rel, str(fn["name"]), int(fn["instrs"]), shingles))  # type: ignore[arg-type]

    n = len(flat)
    parent = list(range(n))

    def find_root(x: int) -> int:
        while parent[x] != x:
            parent[x] = parent[parent[x]]
            x = parent[x]
        return x

    max_sim: dict[tuple[int, int], float] = {}
    for i in range(n):
        rel_a, name_a, _, set_a = flat[i]
        for j in range(i + 1, n):
            rel_b, name_b, _, set_b = flat[j]
            if rel_a == rel_b and name_a == name_b:
                continue
            if min(len(set_a), len(set_b)) / max(len(set_a), len(set_b)) < threshold:
                continue
            inter = len(set_a & set_b)
            union = len(set_a | set_b)
            if union == 0:
                continue
            sim = inter / union
            if sim < threshold:
                continue
            ra, rb = find_root(i), find_root(j)
            if ra != rb:
                parent[rb] = ra
            max_sim[(i, j)] = sim

    clusters: dict[int, list[int]] = {}
    for i in range(n):
        clusters.setdefault(find_root(i), []).append(i)

    findings: list[Finding] = []
    for members in clusters.values():
        if len(members) < 2:
            continue
        member_set = set(members)
        cluster_sims = [s for (a, b), s in max_sim.items() if a in member_set and b in member_set]
        best_sim = max(cluster_sims) if cluster_sims else threshold
        min_ops = min(flat[m][2] for m in members)
        max_ops = max(flat[m][2] for m in members)
        labels = [f"{flat[m][0]}::{flat[m][1]}" for m in members]
        ops_str = f"{min_ops}" if min_ops == max_ops else f"{min_ops}-{max_ops}"
        findings.append(
            Finding(
                severity="FLAG",
                rule_id="DD-IR-CLONE",
                path=flat[members[0]][0],
                line=1,
                message=(
                    f"LLVM IR clone cluster ({len(members)} funcs, up to {best_sim * 100.0:.0f}% sim, "
                    f"{ops_str} IR ops): {', '.join(labels)} — consider factoring into a shared helper."
                ),
            )
        )

    return findings


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Pre-review DiamondDogs diff, clang-tidy, and IR clone audit.")
    parser.add_argument("files", nargs="*", help="Explicit files to audit in full (defaults to git diff vs HEAD).")
    parser.add_argument("--staged", action="store_true", help="Audit staged changes only.")
    parser.add_argument("--base", help="Audit diff against a specific git ref.")
    parser.add_argument("--commit", help="Audit files touched by a specific commit (read from working tree).")
    parser.add_argument("--whole-file", action="store_true", help="Check all lines of modified files, not only diff hunks.")
    parser.add_argument("--no-tidy", action="store_true", help="Skip clang-tidy and run invariant checks only.")
    parser.add_argument("--repo-tidy", action="store_true", help="Use root .clang-tidy targeted checks instead of scripts/dev/clang-tidy-agent.yaml.")
    parser.add_argument("--full-tidy", action="store_true", help="Run full check set of the active config file.")
    parser.add_argument("--tidy-checks", help="Override clang-tidy -checks=... argument.")
    parser.add_argument("--no-ir-clones", action="store_true", help="Skip LLVM IR duplicate-function detection.")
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
        targets, new_files = collect_git_targets(root, staged=args.staged, base=args.base, commit=args.commit)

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

    build_dir = pathlib.Path(args.build_dir)
    if not build_dir.is_absolute():
        build_dir = root / build_dir
    debug_db_dir = ensure_debug_compile_commands(build_dir)

    tidy_diags: list[str] = []
    tidy_sources: list[str] = []
    not_run: list[str] = []
    if debug_db_dir is not None:
        tidy_sources = resolve_tidy_sources(targets.keys(), root, debug_db_dir)

    needed_for_db: list[str] = []
    if not args.no_tidy:
        needed_for_db.append("clang-tidy")
    if not args.no_ir_clones:
        needed_for_db.append("IR clone detection")

    if args.no_tidy:
        not_run.append("clang-tidy (--no-tidy)")
    if args.no_ir_clones:
        not_run.append("IR clone detection (--no-ir-clones)")

    if debug_db_dir is None:
        if needed_for_db:
            missing_db_path = build_dir / "compile_commands.json"
            needed_text = ", ".join(needed_for_db)
            all_findings.append(
                Finding(
                    severity="FAIL",
                    rule_id="DD-MISSING-COMPILE-DB",
                    path=str(missing_db_path),
                    line=1,
                    message=f"compile_commands.json not found; cannot run {needed_text}.",
                )
            )
            print(f"error: {missing_db_path} not found; cannot run {needed_text}.", file=sys.stderr)
            not_run.append(f"missing compile_commands.json ({needed_text})")
    else:
        if not args.no_tidy:
            if args.repo_tidy:
                config_file = None
                checks = None if args.full_tidy else (args.tidy_checks or REPO_DEFAULT_TIDY_CHECKS)
            else:
                config_file = AGENT_TIDY_CONFIG if AGENT_TIDY_CONFIG.is_file() else None
                checks = args.tidy_checks  # None -> use full check list in clang-tidy-agent.yaml
            _, tidy_diags = run_clang_tidy(tidy_sources, debug_db_dir, checks, config_file, root)
            if any("clang-tidy not found on PATH" in d for d in tidy_diags):
                not_run.append("clang-tidy (not found on PATH)")

        if not args.no_ir_clones and tidy_sources:
            ir_fps, ir_failures = compute_ir_fingerprints_for_sources(tidy_sources, debug_db_dir, root)
            for rel, detail in ir_failures:
                all_findings.append(
                    Finding(
                        severity="FAIL",
                        rule_id="DD-IR-COMPILE-FAILED",
                        path=rel,
                        line=1,
                        message=f"LLVM IR compile failed: {detail}",
                    )
                )
                not_run.append(f"IR compile failed: {rel}")
            all_findings.extend(find_ir_clones(ir_fps))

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

    not_run_text = "; ".join(not_run) if not_run else "none"
    print(
        f"audit_diff: {status} — {len(targets)} file(s) scanned, {len(tidy_sources)} TU(s) tidied | "
        f"{len(fails)} fail(s), {len(flags)} review flag(s), {len(tidy_diags)} clang-tidy diagnostic(s) | "
        f"not run: {not_run_text}."
    )
    return exit_code


if __name__ == "__main__":
    raise SystemExit(main())
