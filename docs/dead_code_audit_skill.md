# Whole-Codebase Dead Code & Rot Audit (Clang/LLVM)

## Configuration
Before starting, confirm or fill in these variables from the repository layout:
- **Target Scope:** `[TARGET_DIR]` (e.g., `applications/PlanetGen/climate/`)
- **Build Directory:** `[BUILD_DIR]` (e.g., `build/ninja-clang-cl`)
- **Production Target(s):** `[PROD_TARGET]` (executable or non-public library; **exclude test binaries**)
- **Target Static Libraries (if any):** `[TARGET_LIBS]` (static libs built from `[TARGET_DIR]` that must be force-loaded into Phase 1)
- **Test Directories:** `[TEST_DIRS]` (e.g., `tests/unit_tests/`)
- **Mode:** `[AUDIT_ONLY | DELETE_AND_VERIFY]` (default: `AUDIT_ONLY` first, then delete after approval)

---

## Objective
Hunt down and eliminate "sneaky" C/C++ code rot within `[TARGET_DIR]` that single-file IDE static analysis misses:
1. Unreferenced functions and globals with external linkage.
2. **Dead islands** (clusters of functions/classes that only call each other, unreachable from `main` or exported entry points).
3. **Test-only zombies** (production code that is only kept alive by stale unit tests).
4. Unused `virtual` overrides and over-exposed symbols that can be tightened to internal linkage.

Maximize safe deletions while keeping the production build and remaining valid tests green.

---

## Safety Guardrails
Before flagging or deleting any symbol, verify it is **not**:
- Part of a public shared-library API (`__attribute__((visibility("default")))`, `__declspec(dllexport)`, or exported via a version script/def file).
- Part of a static-library public API consumed by **sibling executables or upcoming pipeline stages** (for example, archive readers, serializers, or `ContentCompiler` / plugin registration kinds not linked into the audited CLI binary). Check every `CMakeLists.txt` consumer of `[TARGET_LIBS]` first.
- Invoked dynamically via `dlsym`, `dlopen`, RPC/plugin registration macros, or reflection tables.
- Required only on another platform/architecture/feature flag (`#ifdef _WIN32`, `#ifdef ENABLE_FOO`, etc.).

Never delete code without first confirming the build compiles cleanly and tests pass as a baseline.

---

## Execution Phases

### Phase 1: Linker Garbage Collection Audit (`lld-link` / `ld.lld`)
Use the linker's whole-program view to find unreachable functions, globals, and dead islands.

**Critical rule for static libraries:** When `[TARGET_DIR]` compiles into a static library (`.lib` / `.a`), the linker silently skips unreferenced `.obj` / `.o` archive members so they never appear in GC logs. Always force-load `[TARGET_LIBS]` with `/WHOLEARCHIVE:<lib>` (COFF) or `--whole-archive <lib> --no-whole-archive` (ELF).

#### Windows (`clang-cl` + `lld-link`, fast path — no temporary CMake build needed)
If `[BUILD_DIR]` already compiles Release objects with `/Gy` (function-level COMDATs):
1. Extract the exact link inputs for `[PROD_TARGET]` from `[BUILD_DIR]/CMakeFiles/impl-Release.ninja` (or `build.ninja`).
2. Run `lld-link` inside `vcvars64.bat` directly into a scratch output executable (never overwrite `[BUILD_DIR]`):
   ```bat
   lld-link /nologo /machine:x64 /INCREMENTAL:NO /subsystem:console ^
     /OPT:REF /OPT:NOICF /VERBOSE ^
     /OUT:<scratch>\audit_probe.exe ^
     <main_and_pch_objs> ^
     /WHOLEARCHIVE:<target_lib_1.lib> [/WHOLEARCHIVE:<target_lib_2.lib> ...] ^
     <remaining_link_libs> > <scratch>\lld_verbose.txt 2>&1
   ```
3. Parse `lld-link: Discarded <symbol>` lines matching `[TARGET_DIR]`'s namespace, filtering out string literals (`??_C@`), RTTI/vtables (`??_R`, `??_7`, `??_8`), float constants (`__real@`, `__xmm@`), and `std::` / template-glue instantiations.
4. Demangle MSVC `?` symbols with `undname.exe` (included in `vcvars64.bat`) or `llvm-undname`. Do **not** use `llvm-cxxfilt` on MSVC-mangled names.

#### Linux / ELF (`ld.lld`)
1. Configure a temporary audit build (do not overwrite the user's primary build directory) for `[PROD_TARGET]` with:
   - Compiler flags: `-ffunction-sections -fdata-sections -fvisibility=hidden`
   - Linker flags: `-fuse-ld=lld -Wl,--gc-sections -Wl,--print-gc-sections=dead_sections.txt` (wrapping `[TARGET_LIBS]` with `-Wl,--whole-archive ... -Wl,--no-whole-archive`)
   - *(macOS alternative: `-Wl,-dead_strip` and compare symbols)*
2. Demangle the output:
   ```bash
   llvm-cxxfilt < dead_sections.txt > dead_symbols_demangled.txt
   ```
3. Filter `dead_symbols_demangled.txt` to symbols defined inside `[TARGET_DIR]`, ignoring standard library, third-party, and compiler-generated thunk noise.
4. *(Optional Investigation)* If a suspicious symbol in `[TARGET_DIR]` did **not** get stripped, trace what keeps it alive with `-Wl,--why-live=<mangled_symbol_name>` (ELF) or `/VERBOSE:REF` (COFF).

---

### Phase 2: Inlined-Symbol Filter & Test-Only Zombie Hunt
For every discarded symbol found in Phase 1:
1. **Filter Release inlining false positives:** Under `/O2 /Ob3` or `-O2`, live functions that were inlined into their callers still emit out-of-line COMDATs that `/OPT:REF` discards. Always grep `[TARGET_DIR]` and sibling production targets for non-declaration call sites before flagging a symbol as dead. (If doing a dedicated audit build, compiling with `/Ob0` or `-fno-inline` eliminates this noise.)
2. **Search `[TEST_DIRS]` for references** to every remaining dead symbol.
3. Classify each verified hit:
   - **Dead Function / Dead Island:** `0` prod callers and `0` test callers -> safe to delete.
   - **Test-Only Zombie:** `0` prod callers and `>= 1` test callers -> check whether the test exercises a real internal invariant (e.g., an isolated stage harness) or stale dead code before deleting both.
   - **Public / Cross-System API:** `0` callers in `[PROD_TARGET]`, but intentionally exposed for sibling apps/pipelines -> **keep** and note in the report.

---

### Phase 3: Linkage Tightening & Local Dead Code (`clang-tidy`)
Expose hidden rot by forcing single-TU helpers into internal linkage so the compiler can diagnose them.

1. **Ninja Multi-Config & PCH prep (Windows / CMake):** Multi-config `compile_commands.json` contains 4 entries per file (`Debug`, `Release`, `RelWithDebInfo`, `Profile`), which makes `clang-tidy` run 4x per TU and fail on unbuilt configs' `/Yu` PCH files. Write a filtered `compile_commands.json` in a scratch directory containing only one `Release` entry per `.cpp` in `[TARGET_DIR]`, stripping `/Yu"..."`, `/Fp"..."`, and `/FI"...cmake_pch.hxx"`.
2. Run `clang-tidy` against `[TARGET_DIR]`:
   ```bash
   clang-tidy -p <filtered_compile_db_dir> \
     --extra-arg=-Wno-unknown-warning-option \
     -checks='-*,misc-use-internal-linkage,clang-analyzer-deadcode.DeadStores' \
     <target_cpp_files>
   ```
3. For any function or variable flagged by `misc-use-internal-linkage`, check if marking it `static` (or moving it to an anonymous namespace) triggers `-Wunused-function` or `-Wunreachable-code-aggressive`. If so, add it to the deletion list.

---

### Phase 4: Dead Virtual Methods (Optional — Full LTO + VFE)
If the project supports Full LTO and `[TARGET_DIR]` is heavy on inheritance/polymorphism:
1. Build `[PROD_TARGET]` with:
   ```bash
   -O2 -fno-inline -flto=full -fvisibility=hidden -fvirtual-function-elimination -fuse-ld=lld
   ```
2. Diff `llvm-nm --defined-only --demangle` between a non-VFE `-fno-inline` build and the VFE build to identify virtual methods stripped by LLVM's `GlobalDCE`.
3. Cross-check those virtual methods in `[TARGET_DIR]` to see if the entire method (or base interface) can be removed.

---

## Output & Deletion Protocol

### Step 1: Present the Hit List
Produce a concise Markdown table before making edits (unless `Mode` is `DELETE_AND_VERIFY`):

| File & Line | Symbol / Component | Category | Confidence | Notes / Test Impact |
| :--- | :--- | :--- | :--- | :--- |
| `src/foo.cpp:42` | `LegacyParser::reset()` | Dead Island | High | Also remove `LegacyParserTest.Reset` |

### Step 2: Execute Deletions in Small Batches
When deleting code:
1. Remove dead definitions, their declarations in headers, unused `#include`s left behind, and any approved Test-Only Zombie tests.
2. Rebuild `[PROD_TARGET]` and run the test suite (plus validation layers for GPU targets) after each logical batch.
3. If a build or test fails unexpectedly, revert that specific symbol and note why it was actually live.

### Step 3: Final Report
At the end of the run, output:
- The `git diff --shortstat` summary (celebrating the net lines removed).
- Any remaining suspicious symbols that need human verification (e.g., behind `#ifdef` flags, test-only harnesses, or cross-system APIs).
