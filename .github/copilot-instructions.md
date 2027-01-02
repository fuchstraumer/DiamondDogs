# DiamondDogs - Agent Instructions

DiamondDogs is a C++23 Vulkan engine that the author uses for research. It is not a production engine. Its current
job is to host the noise graph and planet generator. `CLAUDE.md` has the build, the tests, and the module map.

Shaders are Slang. Lodestone (a sibling checkout at `../Lodestone`) cooks them to SPIR-V as a build step, and
`rhi::ShaderLibrary` reads them at runtime. Native Windows on Vulkan 1.3+ is the main target. `BootstrapWebGpu`
builds a WebGPU target through Emscripten.

Most rules in this file started as a copy of Lodestone's `.github/copilot-instructions.md` (2026-10-20). A file name
marked "(Lodestone)" is in that repository.

## Precedence

1. This file is the style source. `.clang-format` and `.clang-tidy` enforce part of it.
2. Where `.clang-format` output and this file disagree, this file wins. "clang-format" below lists the known cases.
3. Apply the rules to new code and to code that you edit. Do not reformat or rename in files that you do not
   otherwise touch.
4. Do not rewrite the author's own comments or legacy code to fit these rules unless she asks.

## Writing style (replies, docs, comments)

Follow Zinsser: simplicity, brevity, clarity, humanity. Write in **ASD-STE100 lite** — plain, direct engineering
English, not rigid Simplified Technical English:

- Keep sentences short and direct, usually in active voice. One topic per paragraph; prefer bullet lists and tables
  over dense walls of text.
- Use standard domain and engineering terminology directly (*preview thumbnail*, *eviction*, *serialization*,
  *content-addressed deduplication*, *deterministic*, *bit-exact*, *exhumation*, *interpolates*). Normal verb forms
  (including `-ing` forms and participles) and technical noun phrases are fine.
- Use concrete, literal verbs (*returns*, *disconnects*, *evicts*, *releases*, *notifies*, *validates*). Do not
  replace standard technical terms with faux-simple circumlocutions or storybook phrasing (*"a small picture of"*,
  *"goes away"*, *"hears of it"*, *"lets go of"*, *"takes back each read"*, *"as a text for the author"*).
- Start safety, lifetime, and performance rules with a clear command or condition.

```markdown
<!-- Avoid (rigid STE-ese): -->
A wire that is pulled off an input and dropped on empty canvas goes away. The application hears of it once, at the release.

<!-- Prefer (ASD-STE100 lite): -->
Pulling a wire off an input and dropping it on empty canvas disconnects it. NodeCanvas emits one request on mouse release.
```

Code comments have their own rules (see "Comments"). Inside code, those rules win over the list above.

## Formatting

### clang-format

`.clang-format` sets: LLVM base, 4-space indent, no tabs, 110 columns at most, Allman braces, left-aligned
pointers, template declarations on their own line, no bin-packing of arguments or parameters, and one argument per
line, aligned after the open parenthesis, when a call does not fit on one line.

- Run clang-format only on the lines that you change: `git clang-format`. Never run it on a whole file. Most files
  predate these settings, and a whole-file run rewrites thousands of lines.
- clang-format cannot do the cases below. Keep them by hand, and undo clang-format where it changes them:
  - The opening brace of a braced initializer goes on its own line (see "Braced initializers").
  - Sibling calls that share one shape stay wrapped the same way. When one call of a group needs one argument per
    line, wrap the short siblings the same way, even when they fit on one line.
  - The blank-line rules in "Spacing".

### Indentation

- The outermost level of a file is not indented: the body of the outermost namespace starts in column 0. Child
  namespaces (`detail`, an anonymous namespace) indent their body by 4 spaces. This is Google style, and it gives
  back 4 columns.
- Most older files indent the outermost namespace too. Do not reindent a file by hand. A whitespace-only reindent
  of the whole repository will happen as one commit.

### Braces and control flow

- Every brace goes on its own line. This includes functions, classes, namespaces, lambdas, and control blocks.
- Every `if`, `else`, `for`, and `while` body takes braces, even for one statement. Never write a single-line `if`.
- No body goes on one line: not a function, a lambda, a loop, or a block.

### Braced initializers

The opening brace goes on its own line. When the list does not fit on one line, put one element per line, with a
trailing comma:

```cpp
const std::array<const char*, 3> searchPaths
{
    sourceDirectory.c_str(),
    sharedDirectory.c_str(),
    cacheDirectory.c_str(),
};

params.MieParameters = math::Float4
{
    3.996e-3f * settings.MieScale,
    4.40e-3f * settings.MieScale,
    k_MieScaleHeightKm,
    settings.MieAnisotropy,
};
```

### Constructor initializers

The colon stays on the declaration line. Each initializer goes on its own line:

```cpp
Struct::Struct(int32_t _first, int32_t _second) :
    first{ _first },
    second{ _second }
{
}
```

### Switch statements

- Treat a switch as a table of function calls. If a case does more than return a value or call a function, move
  that logic into a function with a descriptive name. If a case needs braces to declare a variable, move it out.
- Each case puts its label on one line and each statement on its own line, the `break` or `return` included. Never
  write a case on one line (`case Kind::Text: return "Text";` is wrong). Put no blank line between cases.

```cpp
switch (event.Kind)
{
case InputEventKind::ButtonDown:
    applyButtonDown(event);
    break;
case InputEventKind::FocusLost:
    hasFocus = false;
    break;
default:
    break;
}
```

### Spacing

The author reads and audits every line, so code must not look dense. Whitespace is free.

- Put a blank line before each control block or brace block (`if`/`else`, `for`, `while`, `switch`, a scoped `{}`,
  a multi-line lambda). A variable that exists only to feed that block's test sits directly above it, with no blank
  line.
- Put a blank line after each closing `}`, before the next statement. This includes `continue`, `break`, and the
  final `return`.
- Separate chunks of straight-line code where the work changes step.
- Put no blank line right after `{` or right before `}`. `else` stays attached to its `if`.
- A comment line can take the place of a blank line.

### Vertical alignment

Prefer contiguous, vertically aligned blocks. Break eagerly: stay under 110 columns, and go tighter when that is
easy to do.

## Naming

| Kind | Case | Example |
|---|---|---|
| Types, enums, enum values, type aliases | PascalCase | `ResourceContext`, `Kind::Text` |
| Public functions and public members | PascalCase | `Declare()`, `.HistoryDepth` |
| Private and protected functions and members | camelCase | `applyButtonDown()`, `hasFocus` |
| Functions in an anonymous namespace | PascalCase | `FixedLut2D()` |
| Local variables | camelCase | `skyParams` |
| Parameters | snake_case; `_` prefix only in a constructor, where the name shadows a member | `create_info`, `_device` |
| Constant values | `k_` + PascalCase | `k_IfftSize`, `k_TimeoutNs` |
| Keys and names that identify something | PascalCase, no prefix | `TransmittanceLut`, `PassKey` |

- Never use the `m_` prefix.
- **A constructor parameter that would shadow a member takes a `_` prefix** (`device{ &_device }`). A single word is
  the same in `snake_case` and `camelCase`, so only the underscore tells the parameter from the member. No other
  parameter takes a `_`. In any other function a single-word parameter can have the same name as a member; write the
  member as `this->device` there. If a local or a lambda parameter would have the same name, give the parameter a
  second word (`recipe_id`).
- **`k_` or not.** `k_` marks a constant value: a number, size, count, flag, color, or a string used as data. Test:
  would the value be a magic number if written inline? If yes, it takes `k_`. A key or name that identifies something
  takes no prefix: `loom::ResourceKey`, `PassKey`, `ParamsKey`, `FrameTargetKey`, `AnchorKey`, `SequenceKey`, and the
  binding names of a generated host header. Group keys in a namespace when a file needs one. clang-tidy cannot see
  this split, so apply it by hand.
- **Local variables.** Use long names in repeated math: `deltaX`, not `dX`. Assign intermediate results to `const`
  locals in long math chains, almost like scalarized SSA code. Readable beats clever; save shortcuts for profiling
  results.

## Comments

Write as few comments as possible. Descriptive names are better than comments, which drift from the code. A
function name of 80 characters is better than a comment.

- No comments that label categories of code. The order of functions shows the grouping.
- Explanations go in the module `README.md`, not in code comments. Code keeps short "why" lines only.
- Do not point a comment at anything under `docs/`. That folder is not tracked, and its files move. State the fact.
- `todo` comments: use them only for real, greppable work items. `todo-ship` marks a fix needed before people who
  are not developers or friends use the code. `todo-perf` marks a sizeable performance gain.
- **Two registers.** A doc comment (`/** */`, `@brief`) uses full, capitalized sentences, and a function's brief
  starts with its action ("Returns..."). An inline `//` comment can be casual: a lowercase start, a fragment.
- **Use the domain's exact term:** "file path", "normalized", "deduplicate", "canonical".
- **Use literal verbs:** returns, contains, stores, lists, points to, is written to. In doc comments, do not use
  "names", "holds", "gives", "states", "carries", or "owns" (outside its C++ meaning) as metaphors. "names" is fine
  when something literally gets a name.
- **Tie the purpose to the code:** "This is used to...", "so that...", "we do X so that Y". Give a reason only where
  a reader would ask why.
- **No rhythm devices:** no echoed phrases, no three-part lists for cadence, no short closing sentence for effect, no
  colon that reveals a point.
- **Keep normal word order.** Speak about a category in the plural, or state the fact. Do not frame a thing by what
  it is not when a positive statement works.
- **Voice.** "we" and "I" are fine. The passive voice is fine when the actor is obvious.
- **Sardonic is allowed** when C++, a library, or a legacy interface forces something horrid. Still say what the
  constraint is, so the next reader knows what not to "fix". Do not use it on ordinary code.
- **History notes are allowed** when short and true ("the previous version was quadratic"). Update them when the code
  changes.

```cpp
// Before:
/** The disk file of every source the module read. The depfile names them, so a build re-cooks when one
 * changes. An embedded builtin is not on disk and is not in the list. */
// After:
/** Returns the file path of every input source the module read, excluding embedded builtins. We write
 * these to the depfile so that the build step re-cooks when any input source changes. */
```

## Files and headers

- **No implementations in headers.** Not getters, not setters, not one-line functions. Exceptions: templates and
  `constexpr` functions for compile-time evaluation, where the language forces it.
- **Anonymous namespace helpers.** Declare them at the top of the `.cpp` file. Define them at the bottom. Templates
  that cannot be defined elsewhere are the exception.
- **Definition order** follows declaration order.
- **Header guards.** Use both `#pragma once` and an `#ifndef`/`#define`/`#endif` guard. Do not remove either. The
  guard macro is screaming snake case from the path, and the `#endif` ends with `// !GUARD_NAME`.
- **Includes.** A header includes what it uses and nothing more. Keep standard-library includes minimal and sorted
  in their group. Prefer forward declarations across module boundaries.
- **Third-party types.** Hide them behind a pimpl when a header would otherwise force them on every consumer.
- Examples of good layout: `AtmosphereLoom.cpp` (DiamondDogs); `Future.hpp`, `InputManager.hpp` and `.cpp`,
  `Context.hpp` and `.cpp` (Lodestone).

## Language use

- **`auto`.** Use it only for iterators, lambdas, and complex nested types. `auto iter = map.find(key)` is fine.
  `auto value = vector.front()` is not.
- **No default arguments.** Use an explicit argument, an overload, or a named constant.
- **`constexpr`, `noexcept`.** Mark functions `constexpr` and `noexcept` where possible. Constructors and move
  operations are `noexcept` where possible.
- **`final`.** Mark a virtual class `final` when nothing derives from it.
- **Delegates.** Use foundation's delegate, not `std::function`.
- **Spans.** Use `std::span` for array parameters and for ranges passed between systems, not a pointer and a size.
- **Conversions.** Use `<charconv>` for string-to-number conversion. Use `<numbers>` for numeric constants.
- **Accessor chaining.** Do not index the return value of a call inline. Bind it to a named local first:

```cpp
std::span<MyStruct> values = Getter();
return SomeNewStruct{ .Field = values[index] };
```

- **Factor out duplication.** When more than 4 or 5 lines repeat, move them into a common function.
- **Sorted search.** Use `std::ranges::lower_bound` and `std::ranges::upper_bound` where they apply.
- **Output files.** Build the whole output in memory, then write it in one operation.

### Integer types

- Use signed types by default: `int32_t` for an index, a count, a loop counter, an offset, or any value in
  arithmetic. Use `int64_t` when the range needs it. Unsigned subtraction wraps, and mixed comparisons surprise.
- Four things stay unsigned: a hash, a bitmask, a field of a serialized record, and a byte size.
- Use `std::ssize` for a signed length. Cast a `size_t` from the standard library once, at the boundary.
- Name an index field or parameter for the table that it indexes. Do not wrap an index in a type unless a mix-up
  fails silently and the wrapper costs the caller nothing.

### Enums

- Use `enum class` with the smallest underlying type that fits.
- Every enum reserves `0` for `Invalid`, so a zeroed value is never a real one.
- A result or error enum: `Invalid = 0`, `Success = 1`, then the errors.
- A bitmask enum defines at least `|` and `&`.

### Errors

- **No exceptions.**
- **Validate at the ingestion surface. Trust inside.** Check every outside input (command line, file, socket,
  compiler API) once, where it enters. Inside that boundary, do not test it again.
- **Keep every validator. Delete every defensive check.** A validator compares two independently derived answers
  (`VerifyLibraryRoundTrip`, `--verify-deterministic`). Keep it. A defensive check tests again an invariant that the
  code already made. Delete it: if the invariant breaks, that is a defect.
- **First ask whether the function can fail.** If its inputs were validated, return `void` or the value.
- **Error enums.** The core RHI uses `RhiError`. Every other subsystem declares its own error enum and a
  `template<typename T> using XResult = std::expected<T, XError>;` alias, with `ToString(XError)` declared in the
  header and defined in the source file. Never borrow another subsystem's enum.
- **A function that returns no value returns the error enum itself**, not `XResult<void>`. Propagate with
  `return error;`, and wrap with `std::unexpected(error)` only at a boundary into `XResult<T>`.
- **Every function that returns an error enum or a result is `[[nodiscard]]`.**
- **Bubble errors up** to the caller. Do not log and return a default value.
- **To move a value out of `std::expected`**, write `std::move(*result)`, not `std::move(result.value())`.
- **An error message is user feedback.** Name the file, the entry point, and the value. A stage builds the record,
  and a sink formats it.
- **Logging.** In debug or native-only code, log with `std::println` where it helps debugging. Do not log for the
  sake of it.

### Threading and memory

- The code is thread-hardened: objects and functions are single-threaded inside, and modules talk through messages
  (the MWSR queue). Share memory by communicating.
- Prefer, in this order: an atomic, an ownership handoff (a release store), or a single-threaded coalesce step at the
  start or end of a frame. `rhi::GpuTimers` is the pattern.
- **Tell the author before you add any lock** (a mutex, `shared_mutex`, `condition_variable`). Explain why the
  options above do not work, and get her agreement first. Also tell her when you change code that has a lock.
- Avoid dynamic allocation. When you must allocate, reserve up front and do not keep the memory longer than needed.

### Ranges and views

Prefer `std::ranges` algorithms to the unconstrained `<algorithm>` overloads. Use a view pipeline when it states the
work more clearly than a loop. Use views for marshaling, reflection, and stage-to-stage transformation, not in
per-frame or per-instruction loops.

- Use a view when it removes a manual counter or index (`std::views::enumerate`). Prefer `std::ranges::to` to a
  manual fill loop.
- Write a loop when a pipeline needs more than three adaptors.
- Index adaptors (`transform`, `take`, `drop`, `stride`, `zip`, `iota`, `enumerate`, `elements`, `as_rvalue`) cost
  nothing after optimization. State-machine adaptors (`filter`, `join`, `split`, `take_while`, `drop_while`,
  `chunk_by`) drop the size: use one per pipeline, and put it last.
- `transform` runs its callable again on every dereference. Put `filter` before `transform` where you can. Where you
  cannot, use `tk::cache_latest` (Lodestone) and add a `todo-perf`.
- Pin the return type of a lambda that returns a container: `-> const std::vector<uint32_t>&`.
- Reserve before `insert_range`, `append_range`, or `ranges::to` on an unsized range.
- Build a `filter` pipeline once, and pass it by reference. Never call `ranges::distance` or `ranges::size` past a
  `filter`.
- Never adapt a `std::generator`. Never put `std::function` or a virtual call inside a `transform`.
- Parse text with `std::string_view::find`, not `lazy_split_view`.
- Do not return a raw pipeline from a function that a header declares. Declare a named functor and a type alias.
- Bind elements by reference: `for (auto&& [index, element] : std::views::enumerate(range))`.
- A view owns nothing. Never store one in a member, or return one that outlives its source.
- Gather rows from a global table through a `transform` over the index list. Return `const T&`, not `const T*`.

## DiamondDogs conventions

### Check `foundation/` before writing a helper

Before adding a container, math helper, OS wrapper, or validation loop, check `foundation/` (or run `python scripts/dev/engine_lookup.py <topic>`):

| Need | Use this DiamondDogs primitive | Header |
|---|---|---|
| Bounded stack-allocated vector | `foundation::SmallVector<T, N>` | `containers/SmallVector.hpp` |
| Dense hash map (no node allocs) | `foundation::DenseHashMap<K, V>` | `containers/DenseHashMap.hpp` |
| Callback / event (not `std::function`) | `foundation::Delegate` / `MulticastDelegate` | `utility/Delegate.hpp` |
| 3D/4D float SIMD & storage math | `math::Float3`/`Float4x4`, `math::Vector`/`Matrix`/`Quaternion` | `math/MathStorage.hpp`, `math/Math.hpp` |
| Planet/world double SIMD math | `math::Double3`, `math::DoubleVector`/`DoubleMatrix`/`DoubleVector3x4` | `math/MathDouble.hpp` |
| Array / SoA batch SIMD loops | `math::Batch<float, N>`, `math::Batch<int32_t, N>`, `math::Batch<double, 4>`, `StoredBatch` | `math/Batch.hpp`, `math/BatchDouble.hpp` |
| Reflected struct finiteness check | `constexpr foundation::reflect::AllFinite(value)` | `reflect/FiniteCheck.hpp` |
| Compile-time schema hash (BLAKE3) | `foundation::reflect::SchemaHash<T>()` / `SchemaDigest<T>()` | `reflect/SchemaHash.hpp` |
| Atomic text file write | `foundation::io::ReplaceTextFile` | `io/TextFile.hpp` |
| OS primitives (no `#ifdef` in modules) | `OsRandom`, `FileLock`, `AppendFile`, `WakeEvent`, `DirectoryWatcher`, `ChildProcess` | `foundation/include/{io,os,process,threading}/` |
| Windowed app presentation | `ColorPipe` (`ColorComposite`) + `imgui_loom` + `loom::SwapchainFrameTarget` | `ColorPipe`, `ImGuiModule/loom` |
| Single-ingress window input | `PlatformWindowSystem::SetInputAssembler` + `ImGuiModule::FeedInput` | `InputSystem`, `ImGuiModule` |

### Modules

- `foundation` is the engine's standard library: containers, threading, delegates, hashes, math, image formats.
- Modules are static libraries under `modules/`. Dependencies go foundation, then modules, then applications, then
  tests.
- `RhiResources` is the reference for message passing: calls become messages, a worker owns the state, and replies
  carry the result.
- Typed handles (`rhi::RhiHandle<Tag>`) keep graphics API types out of public headers.
- Platform code goes through PlatformSystem, not GLFW directly. ImGuiModule is the one exception.
- **Windowed presentation goes through `ColorPipe` + `imgui_loom` + `loom::Graph`.** Every windowed application resolves its display target via `color::ResolveDisplayTarget`, renders UI into a persistent RGBA8 image with `imgui_loom::AddDrawPass` / `imgui_loom::Renderer`, and composites onto `loom::SwapchainFrameTarget` with `ColorComposite` (`TONEMAPPER` + `ENCODE` pins from `DisplayTarget::Encoding`). Never ship a new windowed app using `ImGuiRenderer::OfficialVulkan` directly onto the swapchain: HDR, swapchain colorspace selection, and `--paper-white` must work automatically without individual passes thinking about them.

### CMake

- Use `add_custom_command` with `OUTPUT` and `DEPENDS`, not `add_custom_target`, so slow generators run only when
  their inputs change. Track external inputs (`vk.xml`). Use `VERBATIM`.
- `cmake -E copy` fails on an empty list. Guard a copy of `$<TARGET_RUNTIME_DLLS:...>`.
- `MSVC` is true for clang-cl too. Use `DIAMOND_DOGS_COMPILER_IS_CL` for what only cl.exe has (`/MP`, SVML).

### Math

- Row-major matrices, right-handed coordinates. Use the "RH" matrix functions.
- Slang: `transformed = mul(vec, mat)`, with the vector as a row vector.
- Depth is reverse-Z in the standard [0,1] range: the near plane is 1 and the far plane is 0. Clear depth to 0 and
  test with `Greater` or `GreaterOrEqual`. Perspective projections use an infinite far plane where they can. Do not
  use a [-1,1] depth range or `VK_EXT_depth_clip_control`.

#### SIMD Policy (Non-Negotiable)

Read `foundation/include/math/README.md` before writing math code. Do not debate whether SIMD is worth the effort,
do not defer to the auto-vectorizer, and **never write local scalar 3D vector/matrix/quaternion helpers** (`Dot3`,
`Cross3`, `Normalize3`, `QuatMul`, `Mat4Mul`) outside `foundation/include/math/`.

Use `foundation`'s portable types:
- **Storage (persist in structs/containers):** `math::Float2/3/4`, `Float3x3`, `Float4x3`, `Float4x4` (`math/MathStorage.hpp`); `math::Double2/3/4`, `Double3x3`, `Double4x4` (`math/MathDouble.hpp`).
- **Single-value 3D/4D SIMD:** `math::Vector`, `math::Matrix`, `math::Quaternion` (`math/Math.hpp`); `math::DoubleVector`, `math::DoubleMatrix`, `math::DoubleVector3x4` (`math/MathDouble.hpp`).
- **Batch array/SoA SIMD loops:** `math::Batch<float, N>`, `math::Batch<int32_t, N>`, `math::BatchMask<N>`, `math::StoredBatch<T, N>` (`math/Batch.hpp`, lane count `math::k_FloatLanes`) and `math::Batch<double, 4>` (`math/BatchDouble.hpp`, lane count `math::k_DoubleLanes`).
- Never write raw `_mm*` or `wasm_*` intrinsics outside `foundation/include/math/`.
- **Explicit operator precedence:** Parenthesize mixed arithmetic expressions (`(x * b) + a`, not `x * b + a`; enforced by `readability-math-missing-parentheses`).

1. **Zero-floor types:** Keep all matrix math (`Float4x4` -> `Matrix` / `DoubleMatrix`) and any `Float3` / `Float4`
   expression with `>= 2` chained ops in SIMD registers from load to final store.
2. **No scalar-SIMD ping-pong:** Never load into a SIMD register, run one op, store back to scalars, and reload in the
   same expression or loop. Extract scalars only at final boundaries (branches, UI, I/O).
3. **Vectorize loops unconditionally when:**
   - Data is contiguous/SoA and the trip count is not statically `< 4` (including short loops of `8–64` items), OR
   - Data is AoS and the body runs `>= 5` ALU ops per item (dot + FMA, normalize, cross, trig, matrix transform).
   Use `Gather` for indexed neighbor/stencil loops and `Select(mask, when_clear, when_set)` for branchless `if/else`.
4. **Missing primitives:** If a needed SIMD op is missing from `foundation/include/math/`, ask to add it there instead
   of falling back to scalar.
5. **Forbidden excuses:** Never skip SIMD citing "short loop", "compiler will auto-vectorize", or "runs once" on any
   path reachable from runtime settings, UI sliders, camera/LOD updates, or content/terrain regeneration.
6. **Valid exceptions (state the letter if skipping):**
   - **(a)** Cold startup or file-parse code with `< 50 us` impact.
   - **(b)** Data-dependent early-out (`> 75%` skipped) or complex divergent control flow that `Select` cannot express
     without refactoring unrelated callers.
   - **(c)** Statically known `N <` vector width with AoS packing overhead.

### Slang shaders

- Do not give a `.slang` file the name of one of its entry points.
- Lodestone owns permutation: axes are declared in the shader (`extern static const`), and policy is in a TOML file.
  Read Lodestone's `CLAUDE.md` before you add an axis. Do not add a `[SpecializationConstant]` axis by hand.
- `import moduleName;` for modules, `__include fileName;` for fragments of one module. Mark helpers `internal`.
- Prefer wave operations. Reduce within a wave first, then across waves. Use few barriers.
- Do not add `[ForceInline]` unless a measurement shows a problem, and put the reason in a comment. Exception: a
  function with a `Texture*` or `SamplerState` parameter needs it, or the cook fails with
  `ReflectionSamplerPairUnresolved`.
- Buffer device address and bindless are not designed yet. The author owns that design.

### Validation & Pre-Review Audit

A test passes only with exit code 0 and no validation message in its output. `CLAUDE.md` has the details. Never treat
a windowed `--frames=N` exit 0 alone as proof of UI, camera, or picking correctness: add headless behavioral tests.

Before reporting any C++ change ready for review, run `python scripts/dev/audit_diff.py` on the modified files and
include a 3-line verification receipt (oracle/planted-fault proof, `audit_diff.py` result with 0 include-cleaner
warnings, and where to look first).

## Legacy code

These older forms remain in the code. Do not copy them into new code. Do not fix them unless you edit that code.

- Outermost namespace bodies indented by 4 spaces.
- Enums that reserve `0` for `None` (`ImageAspectFlags::None`, `ComponentSwizzle::None`). Every new enum uses
  `Invalid = 0`.
