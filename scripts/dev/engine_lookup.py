"""Fast local primitive, Field Guide, and HISTORY.md lookup for DiamondDogs agents.

Usage:
    python scripts/dev/engine_lookup.py batch
    python scripts/dev/engine_lookup.py finite
    python scripts/dev/engine_lookup.py colorpipe
    python scripts/dev/engine_lookup.py --list-core
"""

from __future__ import annotations

import argparse
import pathlib
import re
import sys

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]

CORE_PRIMITIVES: tuple[tuple[str, str, str, str], ...] = (
    (
        "smallvector stack vector container alloc",
        "foundation::SmallVector<T, N>",
        "foundation/include/containers/SmallVector.hpp",
        "Bounded inline storage (<=64 B compiles to intrinsics). Erase with ranges::remove_if + erase.",
    ),
    (
        "densehashmap hashmap map table lookup container",
        "foundation::DenseHashMap<K, V, Hasher>",
        "foundation/include/containers/DenseHashMap.hpp",
        "Dense array + 8-byte Robin Hood buckets, noexcept. Erase loop: iter = map.erase(iter).",
    ),
    (
        "delegate callback event multicast std::function",
        "foundation::Delegate / MulticastDelegate",
        "foundation/include/utility/Delegate.hpp",
        "Use instead of std::function in headers and hot code.",
    ),
    (
        "math storage float2 float3 float4 matrix float4x4",
        "math::Float2/3/4, Float3x3, Float4x3, Float4x4",
        "foundation/include/math/MathStorage.hpp",
        "Persist math values in storage types; never store SIMD Vector/Matrix/Quaternion in structs.",
    ),
    (
        "math simd vector matrix quaternion quat cross dot normalize",
        "math::Vector, math::Matrix, math::Quaternion, ToVector, FromVector",
        "foundation/include/math/Math.hpp",
        "Single-value 3D/4D SIMD ops (>=2-3 chained ops, matrices, transcendentals). See foundation/include/math/README.md.",
    ),
    (
        "math double planet world precision double3 doublevector",
        "math::Double2/3/4, DoubleVector, DoubleMatrix, DoubleVector3x4",
        "foundation/include/math/MathDouble.hpp",
        "Planet/solar-system coordinates. Subtract camera in double, convert delta with ToFloat3().",
    ),
    (
        "batch simd array loop soa wide lanes float8 double4 storedbatch",
        "math::Batch<float, N>, Batch<int32_t, N>, Batch<double, 4>, StoredBatch",
        "foundation/include/math/Batch.hpp + BatchDouble.hpp",
        "Array/SoA loops: k_FloatLanes / k_DoubleLanes, MultiplyAdd, Select, Ramp. See foundation/include/math/README.md §8.",
    ),
    (
        "finite isfinite nan inf reflect validate",
        "foundation::reflect::AllFinite(value)",
        "foundation/include/reflect/FiniteCheck.hpp",
        "constexpr IEEE-754 finiteness walk over reflected structs, sequences, optionals, variants.",
    ),
    (
        "schema hash digest blake3 reflect",
        "foundation::reflect::SchemaHash<T>() / SchemaDigest<T>()",
        "foundation/include/reflect/SchemaHash.hpp",
        "Constexpr BLAKE3 schema hash. Never hand-type uint64_t hash literals.",
    ),
    (
        "math reflect json float3 double3",
        "foundation::reflect::Describe<math::Float2/3/4, Double2/3>",
        "foundation/include/reflect/MathReflect.hpp",
        "Reflection descriptors for MathStorage/MathDouble types.",
    ),
    (
        "text file atomic write replace io",
        "foundation::io::ReplaceTextFile / ReadTextFile",
        "foundation/include/io/TextFile.hpp",
        "Atomic temp-file write + replace; use instead of raw std::ofstream writes.",
    ),
    (
        "os random filelock appendfile wakeevent watcher platform ifdef",
        "OsRandom, FileLock, AppendFile, WakeEvent, DirectoryWatcher",
        "foundation/include/{os,io,threading}/",
        "Zero-mutex platform primitives; keep OS #ifdefs out of modules/.",
    ),
    (
        "child process subprocess spawn exec",
        "foundation::process::ChildProcess",
        "foundation/include/process/ChildProcess.hpp",
        "Direct arg-list spawn (no shell), stdout/stderr pipes, kill-on-close job object.",
    ),
    (
        "mwsr spsc queue ring lockfree thread message",
        "foundation::MwsrQueue / SpscRing",
        "foundation/include/containers/",
        "Lock-free inter-thread messaging; prefer over std::mutex.",
    ),
    (
        "colorpipe hdr swapchain present imgui loom windowed",
        "color::ResolveDisplayTarget + ColorComposite + imgui_loom",
        "modules/ColorPipe/ + modules/ImGuiModule/loom/",
        "Mandatory presentation path for all windowed apps (never OfficialVulkan onto swapchain).",
    ),
    (
        "input keyboard mouse touch trackpad glfw",
        "PlatformWindowSystem::SetInputAssembler + ImGuiModule::FeedInput",
        "modules/InputSystem/ + modules/ImGuiModule/",
        "Single-ingress input (InstallInputCallbacks = false); never poll ImGui::GetIO().",
    ),
)


def search_core(query: str) -> list[tuple[str, str, str]]:
    tokens = [t for t in re.split(r"\s+", query.lower().strip()) if t]
    hits: list[tuple[str, str, str]] = []
    for keywords, symbol, header, note in CORE_PRIMITIVES:
        blob = f"{keywords} {symbol} {header} {note}".lower()
        if all(tok in blob for tok in tokens):
            hits.append((symbol, header, note))
    return hits


def search_index_tables(query: str, root: pathlib.Path, limit: int) -> list[tuple[str, str]]:
    tokens = [t for t in re.split(r"\s+", query.lower().strip()) if t]
    index_files: list[pathlib.Path] = []
    fg = root / "docs" / "curator-field-guide.md"
    if fg.is_file():
        index_files.append(fg)

    for base_name in ("foundation", "modules", "applications", "scripts"):
        base = root / base_name
        if not base.is_dir():
            continue
        for hist in base.rglob("HISTORY.md"):
            index_files.append(hist)

    hits: list[tuple[str, str]] = []
    for path in sorted(index_files):
        rel = path.relative_to(root).as_posix()
        in_table = False
        for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
            if line.startswith("| ID |") or line.startswith("|---"):
                in_table = True
                continue
            if in_table:
                if not line.startswith("|"):
                    in_table = False
                    continue
                low = line.lower()
                if all(tok in low for tok in tokens):
                    hits.append((rel, line.strip()))
                    if len(hits) >= limit:
                        return hits
    return hits


def search_headers(query: str, root: pathlib.Path, limit: int) -> list[tuple[str, int, str]]:
    tokens = [t for t in re.split(r"\s+", query.lower().strip()) if t]
    decl_re = re.compile(r"^\s*(?:template\s*<.*>\s*)?(?:class|struct|enum\s+class|using|constexpr|inline|[A-Za-z0-9_:\s]+)?\b([A-Za-z_][A-Za-z0-9_]*)\b")
    search_roots = [root / "foundation" / "include"]
    modules_dir = root / "modules"
    if modules_dir.is_dir():
        for child in sorted(modules_dir.iterdir()):
            inc = child / "include"
            if inc.is_dir():
                search_roots.append(inc)
            for sub in ("types/include", "ui/include", "assets/include", "cc/include", "tools/include", "loom/include", "engine/include"):
                sub_inc = child / sub
                if sub_inc.is_dir():
                    search_roots.append(sub_inc)

    hits: list[tuple[str, int, str]] = []
    for sr in search_roots:
        for hdr in sorted(sr.rglob("*.hpp")):
            rel = hdr.relative_to(root).as_posix()
            if all(tok in rel.lower() for tok in tokens):
                hits.append((rel, 1, "<header path match>"))
                if len(hits) >= limit:
                    return hits
                continue
            text = hdr.read_text(encoding="utf-8", errors="replace")
            for idx, line in enumerate(text.splitlines(), start=1):
                stripped = line.strip()
                if not stripped or stripped.startswith("//") or stripped.startswith("*"):
                    continue
                if all(tok in stripped.lower() for tok in tokens) and decl_re.match(stripped):
                    if any(k in stripped for k in ("class ", "struct ", "enum ", "using ", "constexpr ", "(")):
                        hits.append((rel, idx, stripped[:110]))
                        if len(hits) >= limit:
                            return hits
                        break
    return hits


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Lookup DiamondDogs primitives, Field Guide cards, and headers.")
    parser.add_argument("query", nargs="*", help="Keyword(s) to search (e.g. 'batch', 'finite', 'quat').")
    parser.add_argument("--list-core", action="store_true", help="Print the full core primitives cheat sheet.")
    parser.add_argument("--limit", type=int, default=12, help="Max hits per section (default 12).")
    args = parser.parse_args(argv)

    if args.list_core or not args.query:
        print("=== DiamondDogs Core Primitives ===")
        for _, sym, hdr, note in CORE_PRIMITIVES:
            print(f"- {sym}  [{hdr}]\n  {note}")
        return 0

    query = " ".join(args.query)
    core_hits = search_core(query)
    index_hits = search_index_tables(query, REPO_ROOT, args.limit)
    hdr_hits = search_headers(query, REPO_ROOT, args.limit)

    if core_hits:
        print("=== Core Primitives ===")
        for sym, hdr, note in core_hits:
            print(f"- {sym}  [{hdr}]\n  {note}")

    if index_hits:
        print("\n=== Field Guide & HISTORY Quick Index ===")
        for rel, row in index_hits:
            print(f"- {rel}: {row}")

    if hdr_hits:
        print("\n=== Public Headers ===")
        for rel, line_no, snippet in hdr_hits:
            print(f"- {rel}:{line_no}  {snippet}")

    if not (core_hits or index_hits or hdr_hits):
        print(f"No matches for '{query}'. Try --list-core.")
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
