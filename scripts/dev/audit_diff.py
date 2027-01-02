"""Pre-review diff audit, agent clang-tidy runner, and LLVM IR clone detector for DiamondDogs.

Usage:
    python scripts/dev/audit_diff.py                     # audit modified + staged + untracked C++ files vs HEAD
    python scripts/dev/audit_diff.py --staged            # audit staged C++ changes only
    python scripts/dev/audit_diff.py --base <rev>        # audit diff against a git ref
    python scripts/dev/audit_diff.py --commit <rev>      # audit files touched by a specific commit (on current tree)
    python scripts/dev/audit_diff.py path/to/file.cpp    # audit explicit file(s) in full
    python scripts/dev/audit_diff.py --no-tidy           # run invariant greps only
    python scripts/dev/audit_diff.py --repo-tidy         # use root .clang-tidy instead of scripts/dev/clang-tidy-agent.yaml
    python scripts/dev/audit_diff.py --ir-clones         # opt-in LLVM IR duplicate-function detection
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

SOURCE_CLONE_DIRS = ("applications", "modules", "foundation")
SOURCE_CLONE_MIN_TOKENS = 20
_PLATFORM_SUFFIX_RE = re.compile(r"(?:Win32|Posix|Web|Mac|Linux)$")
_MATH_BACKEND_TWIN_RE = re.compile(r"^(MathBackend|QuaternionBackend|MathDouble)[A-Za-z0-9_]*$")
_RHI_BACKEND_DIR_RE = re.compile(r"/(?:vulkan|webgpu)/", re.IGNORECASE)
_HEX_DIGIT_CHARS = frozenset("0123456789abcdefABCDEF")
_CPP_TOKEN_RE = re.compile(
    r"(?P<ID>[A-Za-z_][A-Za-z0-9_]*)"
    r"|(?P<NUM>(?:0[xX][0-9A-Fa-f']+|0[bB][01']+|\d[\d']*(?:\.\d[\d']*)?(?:[eE][+-]?\d+)?)[uUlLfFdD]*)"
    r"|(?P<OP>::|<<=|>>=|->\*|->|\.\*|<<|>>|<=|>=|==|!=|&&|\|\||\+\+|--|\+=|-=|\*=|/=|%=|&=|\|=|\^=|[{}()\[\];,.:?+\-*/%&|^~!<> =])"
)
_CPP_CONTROL_KEYWORDS = frozenset(
    {
        "if",
        "else",
        "for",
        "while",
        "do",
        "switch",
        "case",
        "default",
        "catch",
        "try",
        "return",
        "co_return",
        "co_await",
        "co_yield",
        "throw",
        "break",
        "continue",
        "goto",
        "sizeof",
        "alignof",
        "alignas",
        "decltype",
        "typeid",
        "static_assert",
        "requires",
        "noexcept",
        "delete",
        "new",
        "using",
        "typedef",
        "namespace",
        "class",
        "struct",
        "union",
        "enum",
        "template",
        "typename",
        "concept",
        "public",
        "private",
        "protected",
        "friend",
        "virtual",
        "override",
        "final",
        "explicit",
        "inline",
        "static",
        "extern",
        "constexpr",
        "consteval",
        "constinit",
        "const",
        "volatile",
        "mutable",
        "register",
        "thread_local",
        "auto",
        "void",
        "bool",
        "char",
        "char8_t",
        "char16_t",
        "char32_t",
        "wchar_t",
        "short",
        "int",
        "long",
        "signed",
        "unsigned",
        "float",
        "double",
        "true",
        "false",
        "nullptr",
        "this",
        "operator",
        "static_cast",
        "dynamic_cast",
        "const_cast",
        "reinterpret_cast",
        "and",
        "or",
        "not",
        "bitand",
        "bitor",
        "xor",
        "compl",
    }
)
_CPP_QUALIFIER_WORDS = frozenset(
    {"const", "volatile", "noexcept", "override", "final", "mutable", "&", "&&"}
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


def _is_cpp_digit_separator(raw_line: str, idx: int) -> bool:
    """Returns True when raw_line[idx] is a C++14 digit separator inside a numeric literal."""
    n = len(raw_line)
    if idx <= 0 or idx >= n - 1:
        return False
    if raw_line[idx + 1] not in _HEX_DIGIT_CHARS:
        return False

    # Walk backwards over digits/separators of the numeric literal preceding `'`.
    j = idx - 1
    if raw_line[j] not in _HEX_DIGIT_CHARS:
        return False
    while j >= 0 and (raw_line[j] in _HEX_DIGIT_CHARS or raw_line[j] == "'"):
        j -= 1

    # Handle optional 0x / 0X / 0b / 0B radix prefix.
    if j >= 1 and raw_line[j] in ("x", "X", "b", "B") and raw_line[j - 1] == "0":
        start = j - 1
        before = start - 1
        return before < 0 or not (raw_line[before].isalnum() or raw_line[before] == "_")

    # Decimal or floating-point literal (e.g. 65'536, 3.14'15, 1e+1'0):
    # token immediately after `j` must start with a decimal digit, and `j` must not be an identifier char.
    start = j + 1
    if not raw_line[start].isdigit():
        return False
    if j >= 0 and (raw_line[j].isalnum() or raw_line[j] == "_"):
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

            if ch == "'" and _is_cpp_digit_separator(raw_line, i):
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
    """Checks cc::Kind definitions and implementations for Disk cache, RamBytes, and Workers()."""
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


def _load_ninja_header_to_tu_map(
    build_dir: pathlib.Path,
    root: pathlib.Path,
    known_sources: dict[str, dict[str, object]],
) -> dict[str, list[str]]:
    """Parses `ninja -t deps` to map repo headers to compiling TUs present in compile_commands.json."""
    ninja_bin = shutil.which("ninja")
    if not ninja_bin:
        return {}

    cmd = [ninja_bin, "-C", str(build_dir)]
    debug_ninja = build_dir / "build-Debug.ninja"
    if debug_ninja.is_file():
        cmd.extend(["-f", "build-Debug.ninja"])
    cmd.extend(["-t", "deps"])

    try:
        proc = subprocess.run(
            cmd,
            cwd=str(root),
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            check=False,
        )
    except OSError:
        return {}

    if proc.returncode != 0 and not proc.stdout:
        return {}

    root_norm = os.path.normcase(os.path.normpath(str(root.resolve())))
    header_to_tus: dict[str, set[str]] = {}
    current_source: str | None = None
    current_headers: list[str] = []

    def flush_block() -> None:
        if current_source is None:
            return
        for hdr_key in current_headers:
            header_to_tus.setdefault(hdr_key, set()).add(current_source)

    for line in proc.stdout.splitlines():
        if not line:
            flush_block()
            current_source = None
            current_headers = []
            continue
        if not line.startswith("    "):
            flush_block()
            current_source = None
            current_headers = []
            continue
        dep = line.strip()
        if not dep:
            continue
        dep_norm = os.path.normcase(os.path.normpath(dep))
        suffix = pathlib.Path(dep).suffix.lower()
        if current_source is None and suffix in SOURCE_EXTENSIONS and dep_norm in known_sources:
            current_source = str(known_sources[dep_norm]["file"])
            continue
        if suffix in HEADER_EXTENSIONS or suffix == ".inl":
            if dep_norm.startswith(root_norm):
                current_headers.append(dep_norm)

    flush_block()

    result: dict[str, list[str]] = {}
    for hdr_key, tus in header_to_tus.items():
        hdr_parts = pathlib.PurePosixPath(normalize_rel_path(pathlib.Path(hdr_key), root)).parts

        def _tu_sort_key(tu_path: str) -> tuple[bool, int, str]:
            tu_rel = normalize_rel_path(pathlib.Path(tu_path), root)
            tu_parts = pathlib.PurePosixPath(tu_rel).parts
            common = 0
            for a, b in zip(hdr_parts, tu_parts):
                if a.lower() == b.lower():
                    common += 1
                else:
                    break
            # Prefer non-test TUs, then deepest shared module/directory prefix, then alphabetical.
            return (is_test_path(tu_rel), -common, tu_path.lower())

        result[hdr_key] = sorted(tus, key=_tu_sort_key)
    return result


def resolve_tidy_sources(
    files: Iterable[str],
    root: pathlib.Path,
    debug_db_dir: pathlib.Path,
    build_dir: pathlib.Path | None = None,
) -> tuple[list[str], list[str]]:
    """Maps changed C++ files (including headers via stem or ninja -t deps) to TUs in compile_commands.json.

    Returns (selected_sources, unmapped_rel_files).
    """
    known_sources = load_compile_db_map(debug_db_dir)
    selected: list[str] = []
    unmapped: list[str] = []
    seen: set[str] = set()
    ninja_map: dict[str, list[str]] | None = None
    effective_build_dir = build_dir if build_dir is not None else debug_db_dir.parent

    for rel in sorted(files):
        abs_path = (root / rel).resolve()
        suffix = abs_path.suffix.lower()
        candidates: list[pathlib.Path] = []
        if suffix in SOURCE_EXTENSIONS:
            candidates.append(abs_path)
        elif suffix in HEADER_EXTENSIONS or suffix == ".inl":
            candidates.append(abs_path.with_suffix(".cpp"))
            for parent in abs_path.parents:
                if parent.name == "include":
                    src_candidate = parent.parent / "src" / f"{abs_path.stem}.cpp"
                    candidates.append(src_candidate)
                    break

        matched_any = False
        for cand in candidates:
            key = os.path.normcase(os.path.normpath(str(cand)))
            if key in known_sources:
                matched_any = True
                if key not in seen:
                    seen.add(key)
                    selected.append(str(known_sources[key]["file"]))

        if not matched_any and (suffix in HEADER_EXTENSIONS or suffix == ".inl"):
            if ninja_map is None:
                ninja_map = _load_ninja_header_to_tu_map(effective_build_dir, root, known_sources)
            hdr_key = os.path.normcase(os.path.normpath(str(abs_path)))
            tus = ninja_map.get(hdr_key, [])
            if tus:
                matched_any = True
                tu_file = tus[0]
                tu_key = os.path.normcase(os.path.normpath(tu_file))
                if tu_key not in seen:
                    seen.add(tu_key)
                    selected.append(tu_file)

        if not matched_any:
            unmapped.append(rel)

    return selected, unmapped


def run_clang_tidy(
    sources: list[str],
    debug_db_dir: pathlib.Path,
    checks: str | None,
    config_file: pathlib.Path | None,
    root: pathlib.Path,
) -> tuple[int, list[str], int, str]:
    """Runs clang-tidy and returns (diag_count, diag_lines, returncode, error_summary)."""
    if not sources:
        return 0, [], 0, ""
    clang_tidy = shutil.which("clang-tidy")
    if not clang_tidy:
        return 0, ["clang-tidy not found on PATH; skipped."], 0, ""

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
    combined = proc.stdout + "\n" + proc.stderr
    diag_lines: list[str] = []
    for line in combined.splitlines():
        if re.search(r":\d+:\d+:\s+(warning|error):", line):
            diag_lines.append(line)

    err_summary = ""
    if proc.returncode != 0 and not diag_lines:
        non_empty = [ln.strip() for ln in (proc.stderr or proc.stdout).splitlines() if ln.strip()]
        err_summary = non_empty[0] if non_empty else f"clang-tidy exited with code {proc.returncode}"

    return len(diag_lines), diag_lines, proc.returncode, err_summary


# --- Source-Token Whole-Repo Duplicate Function Detection ---


@dataclasses.dataclass(frozen=True)
class SourceFunction:
    rel_path: str
    start_line: int
    end_line: int
    scope: str
    name: str
    token_count: int
    token_hash: str
    has_switch: bool


def is_test_path(rel_path: str) -> bool:
    norm = rel_path.replace("\\", "/")
    if norm.startswith("third_party/") or "/third_party/" in norm:
        return True
    if norm.startswith("tests/") or "/tests/" in norm:
        return True
    name = pathlib.PurePosixPath(norm).name.lower()
    if name.startswith("test_") or name.endswith("_test.cpp") or name.endswith("_test.cc"):
        return True
    return False


def _platform_twin_key(rel_path: str) -> tuple[bool, str]:
    norm = rel_path.replace("\\", "/")
    p = pathlib.PurePosixPath(norm)
    stem = p.stem
    parent_str = str(p.parent)

    # 1. Platform suffix twins (*Win32 / *Posix / *Web / *Mac / *Linux).
    m = _PLATFORM_SUFFIX_RE.search(stem)
    if m:
        base_stem = stem[: m.start()]
        return True, f"plat:{parent_str}/{base_stem}" if parent_str != "." else f"plat:{base_stem}"

    # 2. RHI backend directory twins (/vulkan/ <-> /webgpu/).
    if _RHI_BACKEND_DIR_RE.search(f"/{norm}"):
        collapsed = _RHI_BACKEND_DIR_RE.sub("/<rhi>/", f"/{norm}").lstrip("/")
        return True, f"rhi:{pathlib.PurePosixPath(collapsed).with_suffix('')}"

    # 3. Math SIMD/scalar backend twins (MathBackend* / QuaternionBackend* / MathDouble*).
    math_m = _MATH_BACKEND_TWIN_RE.match(stem)
    if math_m:
        family = math_m.group(1)
        return True, f"math:{parent_str}/{family}" if parent_str != "." else f"math:{family}"

    return False, str(p.with_suffix(""))


def is_excluded_source_clone_pair(fn_a: SourceFunction, fn_b: SourceFunction) -> bool:
    if fn_a.rel_path == fn_b.rel_path and fn_a.start_line == fn_b.start_line:
        return True
    # Overload set in the same file and class/scope.
    if fn_a.rel_path == fn_b.rel_path and fn_a.name == fn_b.name and fn_a.scope == fn_b.scope:
        return True
    # Platform/backend twins (*Win32/*Posix, /vulkan/ vs /webgpu/, MathBackend*/QuaternionBackend*/MathDouble*).
    is_plat_a, key_a = _platform_twin_key(fn_a.rel_path)
    is_plat_b, key_b = _platform_twin_key(fn_b.rel_path)
    if is_plat_a and is_plat_b and key_a == key_b:
        if fn_a.name == fn_b.name or (fn_a.has_switch and fn_b.has_switch):
            return True
    return False


def tokenize_cpp_source(text: str) -> list[tuple[str, str, int]]:
    """Strips comments/strings via split_code_and_comment and tokenizes C++ code with line numbers."""
    tokens: list[tuple[str, str, int]] = []
    for line_no, (code_part, _) in enumerate(split_code_and_comment(text), start=1):
        stripped = code_part.lstrip()
        if not stripped or stripped.startswith("#"):
            continue
        for m in _CPP_TOKEN_RE.finditer(code_part):
            val = m.group(0)
            if val == " ":
                continue
            kind = m.lastgroup or "OP"
            tokens.append((kind, val, line_no))
    return tokens


def _find_matching_back(
    tokens: list[tuple[str, str, int]],
    close_idx: int,
    open_ch: str,
    close_ch: str,
) -> int:
    depth = 0
    i = close_idx
    while i >= 0:
        val = tokens[i][1]
        if val == close_ch:
            depth += 1
        elif val == open_ch:
            depth -= 1
            if depth == 0:
                return i
        i -= 1
    return -1


def _find_matching_fwd(
    tokens: list[tuple[str, str, int]],
    open_idx: int,
    open_ch: str,
    close_ch: str,
) -> int:
    depth = 0
    n = len(tokens)
    i = open_idx
    while i < n:
        val = tokens[i][1]
        if val == open_ch:
            depth += 1
        elif val == close_ch:
            depth -= 1
            if depth == 0:
                return i
        i += 1
    return -1


def _skip_angle_back(tokens: list[tuple[str, str, int]], idx: int) -> int:
    if idx < 0 or tokens[idx][1] != ">":
        return idx
    depth = 0
    i = idx
    while i >= 0:
        val = tokens[i][1]
        if val == ">":
            depth += 1
        elif val == "<":
            depth -= 1
            if depth == 0:
                return i - 1
        elif val in (";", "{", "}"):
            return idx
        i -= 1
    return idx


def _extract_param_names(
    tokens: list[tuple[str, str, int]],
    open_paren: int,
    close_paren: int,
) -> list[str]:
    names: list[str] = []
    if close_paren <= open_paren + 1:
        return names
    depth_paren = 0
    depth_angle = 0
    seg_start = open_paren + 1
    segments: list[tuple[int, int]] = []
    for i in range(open_paren + 1, close_paren):
        val = tokens[i][1]
        if val == "(":
            depth_paren += 1
        elif val == ")":
            depth_paren -= 1
        elif val == "<":
            depth_angle += 1
        elif val == ">" and depth_angle > 0:
            depth_angle -= 1
        elif val == "," and depth_paren == 0 and depth_angle == 0:
            segments.append((seg_start, i))
            seg_start = i + 1
    segments.append((seg_start, close_paren))

    for s, e in segments:
        # Stop at default value '=' or array '['.
        end = e
        dp = 0
        da = 0
        for i in range(s, e):
            val = tokens[i][1]
            if val == "(":
                dp += 1
            elif val == ")":
                dp -= 1
            elif val == "<":
                da += 1
            elif val == ">" and da > 0:
                da -= 1
            elif val in ("=", "[") and dp == 0 and da == 0:
                end = i
                break
        if end - s < 2:
            continue
        last_kind, last_val, _ = tokens[end - 1]
        prev_val = tokens[end - 2][1]
        if last_kind == "ID" and last_val not in _CPP_CONTROL_KEYWORDS and prev_val != "::":
            names.append(last_val)
    return names


def _parse_function_header(
    tokens: list[tuple[str, str, int]],
    open_brace: int,
    class_scope: str,
) -> tuple[str, str, int, list[str]] | None:
    """If open_brace begins a function body, returns (scope, name, start_line, param_names)."""
    i = open_brace - 1
    if i < 0:
        return None
    if tokens[i][1] in (";", "{", "=", ",", "else", "try", "do", "namespace"):
        return None

    # Walk backwards over trailing qualifiers and optional constructor initializer list.
    while i >= 0:
        val = tokens[i][1]
        if val in _CPP_QUALIFIER_WORDS:
            i -= 1
            continue
        if val == ")" and i > 0:
            match_p = _find_matching_back(tokens, i, "(", ")")
            if match_p == -1:
                return None
            # noexcept(...) or alignas(...)
            if match_p > 0 and tokens[match_p - 1][1] in ("noexcept", "requires"):
                i = match_p - 2
                continue
            # Constructor member initializer list entry like `foo(bar)`.
            prev = match_p - 1
            if prev >= 0 and tokens[prev][0] == "ID" and tokens[prev][1] not in _CPP_CONTROL_KEYWORDS:
                before = prev - 1
                if before >= 0 and tokens[before][1] in (",", ":"):
                    i = before - 1
                    continue
                if before >= 0 and tokens[before][1] == ">":
                    # Check if this is `Foo<T>(...)` inside init list.
                    after_ang = _skip_angle_back(tokens, before)
                    if after_ang >= 0 and tokens[after_ang][1] in (",", ":"):
                        i = after_ang - 1
                        continue
            break
        if val == "}":
            match_b = _find_matching_back(tokens, i, "{", "}")
            if match_b == -1:
                return None
            prev = match_b - 1
            if prev >= 0 and tokens[prev][0] == "ID":
                before = prev - 1
                if before >= 0 and tokens[before][1] in (",", ":"):
                    i = before - 1
                    continue
            return None
        if val == "->":
            return None
        # Handle trailing return type `-> RetType` by jumping back to `->` if present before `{`.
        found_arrow = False
        j = i
        while j >= 0 and tokens[j][1] not in (";", "{", "}", ")"):
            if tokens[j][1] == "->":
                i = j - 1
                found_arrow = True
                break
            j -= 1
        if found_arrow:
            continue
        return None

    if i < 0 or tokens[i][1] != ")":
        return None
    close_paren = i
    open_paren = _find_matching_back(tokens, close_paren, "(", ")")
    if open_paren <= 0:
        return None

    # Check this is not a lambda `](...) {` or control statement `if (...) {`.
    name_idx = open_paren - 1
    if tokens[name_idx][1] == ">":
        name_idx = _skip_angle_back(tokens, name_idx)
        if name_idx < 0:
            return None
    name_kind, name_val, start_line = tokens[name_idx]
    if name_kind != "ID":
        # Check operator overloads like `operator()(...)` or `operator==(...)`.
        if name_idx > 0 and tokens[name_idx - 1][1] == "operator":
            name_val = f"operator{name_val}"
            name_idx -= 1
        elif name_idx > 1 and tokens[name_idx - 2][1] == "operator":
            name_val = f"operator{tokens[name_idx - 1][1]}{name_val}"
            name_idx -= 2
        else:
            return None
    elif name_val in _CPP_CONTROL_KEYWORDS:
        return None

    # Check qualifier prefix `Foo::Bar` or `ns::Foo::Bar`.
    scope_parts: list[str] = []
    q = name_idx - 1
    if q >= 0 and tokens[q][1] == "~":
        name_val = f"~{name_val}"
        q -= 1
    while q >= 1 and tokens[q][1] == "::":
        part_idx = q - 1
        if tokens[part_idx][1] == ">":
            part_idx = _skip_angle_back(tokens, part_idx)
        if part_idx >= 0 and tokens[part_idx][0] == "ID":
            scope_parts.append(tokens[part_idx][1])
            q = part_idx - 1
        else:
            break
    if scope_parts:
        scope_parts.reverse()
        scope = "::".join(scope_parts)
    else:
        scope = class_scope

    # Reject if immediately preceded by `=` or `,` (likely a call or initializer, not a function def).
    if q >= 0 and tokens[q][1] in ("=", ","):
        return None

    # Find start of the declaration line (if return type is on the same line, start_line is already accurate).
    param_names = _extract_param_names(tokens, open_paren, close_paren)
    return scope, name_val, start_line, param_names


def _collect_local_var_names(
    body_tokens: list[tuple[str, str, int]],
    param_names: list[str],
) -> dict[str, str]:
    """Builds a stable placeholder mapping for parameters and local variables."""
    var_map: dict[str, str] = {}
    for pname in param_names:
        if pname not in var_map:
            var_map[pname] = f"$V{len(var_map)}"

    n = len(body_tokens)
    stmt_start = True
    i = 0
    while i < n:
        kind, val, _ = body_tokens[i]
        if stmt_start:
            stmt_start = False
            # Skip leading qualifiers/storage specifiers.
            j = i
            while j < n and body_tokens[j][1] in (
                "const",
                "constexpr",
                "consteval",
                "static",
                "mutable",
                "volatile",
                "thread_local",
                "register",
                "unsigned",
                "signed",
            ):
                j += 1
            if j < n and (body_tokens[j][0] == "ID" or body_tokens[j][1] == "::"):
                if body_tokens[j][1] not in _CPP_CONTROL_KEYWORDS or body_tokens[j][1] in (
                    "auto",
                    "bool",
                    "char",
                    "char8_t",
                    "char16_t",
                    "char32_t",
                    "wchar_t",
                    "short",
                    "int",
                    "long",
                    "float",
                    "double",
                    "void",
                ):
                    # Walk over type expression `ns::Type<A, B> const * &`.
                    k = j
                    while k < n:
                        tk, tv, _ = body_tokens[k]
                        if tv == "::":
                            k += 1
                            continue
                        if tk == "ID" and tv not in _CPP_CONTROL_KEYWORDS:
                            # If next token is not part of a type, break.
                            nxt = body_tokens[k + 1][1] if k + 1 < n else ""
                            if nxt in ("=", ";", ",", "{", ":"):
                                break
                            k += 1
                            continue
                        if tv in (
                            "auto",
                            "bool",
                            "char",
                            "char8_t",
                            "char16_t",
                            "char32_t",
                            "wchar_t",
                            "short",
                            "int",
                            "long",
                            "float",
                            "double",
                            "void",
                            "const",
                            "volatile",
                            "*",
                            "&",
                            "&&",
                        ):
                            k += 1
                            continue
                        if tv == "<":
                            depth = 1
                            k += 1
                            while k < n and depth > 0:
                                if body_tokens[k][1] == "<":
                                    depth += 1
                                elif body_tokens[k][1] == ">":
                                    depth -= 1
                                elif body_tokens[k][1] in (";", "{", "}"):
                                    k = n
                                    break
                                k += 1
                            continue
                        break
                    if k < n and body_tokens[k][0] == "ID" and body_tokens[k][1] not in _CPP_CONTROL_KEYWORDS:
                        prev_val = body_tokens[k - 1][1] if k > 0 else ""
                        nxt_val = body_tokens[k + 1][1] if k + 1 < n else ""
                        if prev_val != "::" and nxt_val in ("=", ";", ",", "{", ":"):
                            vname = body_tokens[k][1]
                            if vname not in var_map:
                                var_map[vname] = f"$V{len(var_map)}"
                            i = k + 1
                            continue
        if val in (";", "{", "}"):
            stmt_start = True
        elif val == "(" and i > 0 and body_tokens[i - 1][1] == "for":
            stmt_start = True
        i += 1
    return var_map


def _normalize_and_hash_body(
    body_tokens: list[tuple[str, str, int]],
    param_names: list[str],
) -> tuple[str, bool]:
    var_map = _collect_local_var_names(body_tokens, param_names)
    hasher = hashlib.blake2b(digest_size=16)
    has_switch = False
    n = len(body_tokens)
    for i, (kind, val, _) in enumerate(body_tokens):
        if kind == "ID":
            if val == "switch":
                has_switch = True
            prev_val = body_tokens[i - 1][1] if i > 0 else ""
            nxt_val = body_tokens[i + 1][1] if i + 1 < n else ""
            if (
                val in var_map
                and prev_val not in (".", "->", "::")
                and nxt_val not in ("::", "(")
            ):
                tok = var_map[val]
            else:
                tok = val
        else:
            tok = val
        hasher.update(tok.encode("utf-8"))
        hasher.update(b"\x1f")
    return hasher.hexdigest(), has_switch


def extract_source_functions(
    rel_path: str,
    text: str,
    min_tokens: int = SOURCE_CLONE_MIN_TOKENS,
) -> list[SourceFunction]:
    """Extracts normalized token-stream hashes for all functions of >= min_tokens in a C++ file."""
    tokens = tokenize_cpp_source(text)
    if not tokens:
        return []

    functions: list[SourceFunction] = []
    scope_stack: list[tuple[str, str]] = []  # (kind, name)
    n = len(tokens)
    i = 0

    while i < n:
        _, val, _ = tokens[i]
        if val == "{":
            # Detect namespace / class / struct / union / enum blocks.
            prev_kind: str | None = None
            prev_name = ""
            j = i - 1
            while j >= 0 and tokens[j][1] in ("final", ":"):
                j -= 1
            # Walk back past class base-specifier list `: public Base` if present.
            base_j = i - 1
            while base_j >= 0 and tokens[base_j][1] not in (";", "{", "}", "class", "struct", "union", "enum", "namespace", ")"):
                base_j -= 1
            if base_j >= 0 and tokens[base_j][1] in ("class", "struct", "union", "enum", "namespace"):
                prev_kind = tokens[base_j][1]
                if base_j + 1 < i and tokens[base_j + 1][0] == "ID":
                    prev_name = tokens[base_j + 1][1]
                scope_stack.append((prev_kind, prev_name))
                i += 1
                continue

            class_parts = [nm for kd, nm in scope_stack if kd in ("class", "struct", "union") and nm]
            class_scope = "::".join(class_parts)
            header = _parse_function_header(tokens, i, class_scope)
            if header is not None:
                close_brace = _find_matching_fwd(tokens, i, "{", "}")
                if close_brace != -1:
                    scope, name, start_line, param_names = header
                    body_tokens = tokens[i + 1 : close_brace]
                    if len(body_tokens) >= min_tokens:
                        token_hash, has_switch = _normalize_and_hash_body(body_tokens, param_names)
                        functions.append(
                            SourceFunction(
                                rel_path=rel_path,
                                start_line=start_line,
                                end_line=tokens[close_brace][2],
                                scope=scope,
                                name=name,
                                token_count=len(body_tokens),
                                token_hash=token_hash,
                                has_switch=has_switch,
                            )
                        )
                    i = close_brace + 1
                    continue

            scope_stack.append(("block", ""))
            i += 1
            continue

        if val == "}":
            if scope_stack:
                scope_stack.pop()
            i += 1
            continue

        i += 1

    return functions


def collect_repo_source_files(root: pathlib.Path) -> list[str]:
    """Lists C++ files across applications/, modules/, and foundation/, excluding tests and third_party."""
    files: list[str] = []
    try:
        out = run_git(["ls-files", *SOURCE_CLONE_DIRS], root)
        candidates = out.splitlines()
    except RuntimeError:
        candidates = []
        for top in SOURCE_CLONE_DIRS:
            top_dir = root / top
            if not top_dir.is_dir():
                continue
            for dirpath, _, filenames in os.walk(top_dir):
                for fname in filenames:
                    full = pathlib.Path(dirpath) / fname
                    candidates.append(normalize_rel_path(full, root))

    for rel in candidates:
        rel = rel.strip().replace("\\", "/")
        if not rel or is_test_path(rel):
            continue
        if pathlib.PurePosixPath(rel).suffix.lower() not in CPP_EXTENSIONS:
            continue
        if (root / rel).is_file():
            files.append(rel)
    return files


def find_source_clones(
    root: pathlib.Path,
    targets: dict[str, set[int] | None],
    min_tokens: int = SOURCE_CLONE_MIN_TOKENS,
    file_text_overrides: dict[str, str] | None = None,
) -> list[Finding]:
    """Checks added/touched functions in targets against all functions (>= min_tokens) across the repo."""
    overrides = file_text_overrides or {}
    repo_files = collect_repo_source_files(root)
    by_hash: dict[str, list[SourceFunction]] = {}
    target_funcs: list[SourceFunction] = []
    seen_files: set[str] = set()

    def index_file(rel: str, is_target: bool, changed_lines: set[int] | None) -> None:
        if rel in seen_files or is_test_path(rel):
            return
        seen_files.add(rel)
        if rel in overrides:
            text = overrides[rel]
        else:
            p = pathlib.Path(rel)
            if not p.is_absolute():
                p = root / p
            if not p.is_file():
                return
            text = p.read_text(encoding="utf-8", errors="replace")
        funcs = extract_source_functions(rel, text, min_tokens=min_tokens)
        for fn in funcs:
            by_hash.setdefault(fn.token_hash, []).append(fn)
            if is_target:
                if changed_lines is None or any(fn.start_line <= ln <= fn.end_line for ln in changed_lines):
                    target_funcs.append(fn)

    for rel, changed_lines in sorted(targets.items()):
        index_file(rel, is_target=True, changed_lines=changed_lines)

    for rel in repo_files:
        index_file(rel, is_target=False, changed_lines=None)

    findings: list[Finding] = []
    reported_pairs: set[tuple[str, int, str, int]] = set()
    for fn in target_funcs:
        matches = by_hash.get(fn.token_hash, [])
        for other in matches:
            if is_excluded_source_clone_pair(fn, other):
                continue
            pair_key = (fn.rel_path, fn.start_line, other.rel_path, other.start_line)
            if pair_key in reported_pairs:
                continue
            reported_pairs.add(pair_key)
            extra = f", existing name `{other.name}`" if other.name != fn.name else ""
            findings.append(
                Finding(
                    severity="FLAG",
                    rule_id="DD-SOURCE-CLONE",
                    path=fn.rel_path,
                    line=fn.start_line,
                    message=(
                        f"`{fn.name}` already exists at {other.rel_path}:{other.start_line} "
                        f"(normalized token match, {fn.token_count} tokens{extra})."
                    ),
                )
            )

    return findings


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


def _unquote_arg(arg: str) -> str:
    if len(arg) >= 2 and arg[0] == '"' and arg[-1] == '"':
        arg = arg[1:-1]
    return arg.replace('\\"', '"')


def _extract_include_and_define_flags(args: list[str]) -> list[str]:
    """Extracts include-path and preprocessor-define flags from a tokenized compile command."""
    extra: list[str] = []
    i = 0
    n = len(args)
    while i < n:
        au = _unquote_arg(args[i])
        if au in ("-I", "/I", "-D", "/D", "-imsvc", "-isystem", "/external:I") and i + 1 < n:
            extra.append(au)
            extra.append(_unquote_arg(args[i + 1]))
            i += 2
            continue
        if au.startswith(("-I", "/I", "-D", "/D", "-imsvc", "-isystem", "/external:I")):
            extra.append(au)
        i += 1
    return extra


def build_pch_producer_flags(db_map: dict[str, dict[str, object]]) -> dict[str, list[str]]:
    """Maps normalized /Yc header paths in compile_commands.json to their producer's -I/-D flags."""
    producers: dict[str, list[str]] = {}
    for entry in db_map.values():
        raw_cmd = str(entry.get("command", ""))
        if "/Yc" not in raw_cmd:
            continue
        args = shlex.split(raw_cmd, posix=False)
        yc_path: str | None = None
        for a in args:
            au = _unquote_arg(a)
            if au.startswith("/Yc") and len(au) > 3:
                yc_path = os.path.normcase(os.path.normpath(au[3:]))
                break
        if yc_path is not None:
            producers[yc_path] = _extract_include_and_define_flags(args)
    return producers


def strip_compile_flags(
    entry: dict[str, object],
    pch_producer_flags: dict[str, list[str]] | None = None,
) -> tuple[list[str], str]:
    raw_cmd = str(entry["command"])
    args = shlex.split(raw_cmd, posix=False)
    filtered: list[str] = []
    yu_header: str | None = None

    for a in args:
        au = _unquote_arg(a)
        if au in ("/c", "-c", "/Zi", "/Od", "/Ob0", "/RTC1", "/JMC", "--"):
            continue
        if au.startswith("/Yu") and len(au) > 3:
            yu_header = os.path.normcase(os.path.normpath(au[3:]))
            continue
        # Strip object/PDB/PCH binary flags (keep /FI forced includes so PCH headers still parse at -O1).
        if au.startswith(("/Fo", "/Fd", "/FS", "/Yu", "/Fp", "/Yc")):
            continue
        filtered.append(au)

    src = filtered.pop()

    # When a TU reuses another target's PCH (/Yu + /FI), stripping /Yu forces clang-cl to reparse
    # the PCH header from scratch; inherit the PCH producer's extra -I/-D flags so its includes resolve.
    if yu_header is not None and pch_producer_flags:
        producer_flags = pch_producer_flags.get(yu_header, [])
        if producer_flags:
            existing = {os.path.normcase(f) for f in filtered}
            i = 0
            while i < len(producer_flags):
                flag = producer_flags[i]
                if flag in ("-I", "/I", "-D", "/D", "-imsvc", "-isystem", "/external:I") and i + 1 < len(producer_flags):
                    val = producer_flags[i + 1]
                    filtered.append(flag)
                    filtered.append(val)
                    i += 2
                    continue
                if os.path.normcase(flag) not in existing:
                    filtered.append(flag)
                    existing.add(os.path.normcase(flag))
                i += 1

    return filtered, src


def build_preprocess_command(
    entry: dict[str, object],
    pch_producer_flags: dict[str, list[str]] | None = None,
) -> list[str]:
    filtered, src = strip_compile_flags(entry, pch_producer_flags)
    return filtered + ["-clang:-E", "--", src]


def build_ir_command(
    entry: dict[str, object],
    out_ll: str,
    pch_producer_flags: dict[str, list[str]] | None = None,
) -> list[str]:
    filtered, src = strip_compile_flags(entry, pch_producer_flags)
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
    pch_producer_flags = build_pch_producer_flags(db_map)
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
        cmd = build_preprocess_command(entry, pch_producer_flags)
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
            cmd = build_ir_command(entry, out_ll, pch_producer_flags)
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
    parser.add_argument("--no-source-clones", action="store_true", help="Skip stateless whole-repo source-token duplicate check.")
    parser.add_argument("--ir-clones", action="store_true", help="Run opt-in LLVM IR duplicate-function detection.")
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
    unmapped_files: list[str] = []
    not_run: list[str] = []
    if debug_db_dir is not None:
        tidy_sources, unmapped_files = resolve_tidy_sources(
            targets.keys(), root, debug_db_dir, build_dir=build_dir
        )

    needed_for_db: list[str] = []
    if not args.no_tidy:
        needed_for_db.append("clang-tidy")
    if args.ir_clones:
        needed_for_db.append("IR clone detection")

    if args.no_source_clones:
        not_run.append("source clone detection (--no-source-clones)")
    else:
        all_findings.extend(find_source_clones(root, targets))

    if args.no_tidy:
        not_run.append("clang-tidy (--no-tidy)")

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
        if not args.no_tidy or args.ir_clones:
            for rel in unmapped_files:
                not_run.append(f"unmapped TU: {rel}")
                norm_rel = rel.replace("\\", "/")
                suffix = pathlib.PurePosixPath(norm_rel).suffix.lower()
                is_engine_cpp = (
                    suffix in SOURCE_EXTENSIONS
                    and any(norm_rel.startswith(f"{d}/") for d in SOURCE_CLONE_DIRS)
                )
                if is_engine_cpp:
                    all_findings.append(
                        Finding(
                            severity="FAIL",
                            rule_id="DD-TIDY-UNMAPPED-TU",
                            path=rel,
                            line=1,
                            message="Source file is missing from compile_commands.json; clang-tidy/IR checks did not run.",
                        )
                    )
                else:
                    all_findings.append(
                        Finding(
                            severity="FLAG",
                            rule_id="DD-TIDY-UNMAPPED-HEADER",
                            path=rel,
                            line=1,
                            message="File has no matching TU in compile_commands.json or ninja deps; clang-tidy did not run.",
                        )
                    )

        if not args.no_tidy:
            if args.repo_tidy:
                config_file = None
                checks = None if args.full_tidy else (args.tidy_checks or REPO_DEFAULT_TIDY_CHECKS)
            else:
                config_file = AGENT_TIDY_CONFIG if AGENT_TIDY_CONFIG.is_file() else None
                checks = args.tidy_checks  # None -> use full check list in clang-tidy-agent.yaml
            _, tidy_diags, tidy_rc, tidy_err = run_clang_tidy(tidy_sources, debug_db_dir, checks, config_file, root)
            if any("clang-tidy not found on PATH" in d for d in tidy_diags):
                not_run.append("clang-tidy (not found on PATH)")
            elif tidy_rc != 0 and not tidy_diags:
                all_findings.append(
                    Finding(
                        severity="FAIL",
                        rule_id="DD-TIDY-FAILED",
                        path=tidy_sources[0] if tidy_sources else ".",
                        line=1,
                        message=f"clang-tidy failed (exit {tidy_rc}) with 0 parsed diagnostics: {tidy_err}",
                    )
                )
                not_run.append(f"clang-tidy failed (exit {tidy_rc})")

        if args.ir_clones and tidy_sources:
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
