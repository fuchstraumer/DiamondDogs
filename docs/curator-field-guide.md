# Codebase Curator: Field Guide & Pattern Index

Living engineering index for `d:\DiamondDogs` — recurring GPU/C++/architecture traps we have caught, DiamondDogs-native containers and idioms that solved them, and verification habits that kept reviews sharp. Read the **Quick Index** first, then pull only the cards relevant to the module under review.

---

## Quick Index

| ID | Category | Signal / Smell | Fix / DiamondDogs Idiom |
|---|---|---|---|
| CFG-GPU-01 | GPU | App graph timeline appended *after* `GpuBatch::AppendPendingValues` | Put app timelines **first**; `ResourceContext::Tick` silently drops past `k_MaxConsumerTimelines` (4) |
| CFG-GPU-02 | GPU | `PendingValue()` passed to `ResourceContext::Tick` when graph stops submitting | Use `LastSubmit().Value` on idle/shutdown/minimized paths so retirements do not stall |
| CFG-GPU-03 | GPU | Cross-graph `rhi::GpuWait` semaphore destroyed on program eviction | Register reader via `GpuBatch::AddReader` / symmetric `RemoveReader`; re-check pending supplies |
| CFG-GPU-04 | GPU | `loom::Graph::Supply` wait passed from `FutureState::Created` without `Submitted` | Require `Completion().Submitted` (or `Complete`), else Loom drops the wait and races upload |
| CFG-GPU-05 | GPU | Mixed CPU+GPU edits trigger redundant `GpuProgram` builds or mis-home recipes | Project GPU-only shape (`ExtractGpuShape`); re-home open programs over closed LRU entries |
| CFG-GPU-06 | GPU | `imgui_loom::Renderer` `app_image_count` drifts from `DrawPassInfo::AppImages` | Share `constexpr` count and assert imported `TextureKey` boundary in `Renderer::Attach()` |
| CFG-GPU-07 | GPU | `LiveGraph::refuse()` clears roots on `isNewContent` without unbinding `GraphBinder` | Call `binder->Open(empty, empty)` on `isNewContent` refusal so old `GpuProgramHold` releases |
| CFG-GPU-08 | GPU | New windowed app uses `ImGuiRenderer::OfficialVulkan` directly onto swapchain | Always present via `ColorPipe` (`ColorComposite`) + `imgui_loom` + `loom::SwapchainFrameTarget` + `color::ResolveDisplayTarget` so HDR/colorspace/`--paper-white` work automatically |
| CFG-CPP-01 | C++ | `std::shared_ptr` in single-threaded engine, document, or GPU handle code | Flat `std::vector<T>` + invertible delta log, or non-allocating counted RAII handle (`GpuProgramHold`) |
| CFG-CPP-02 | C++ | Per-frame `std::vector`/`std::string` heap churn in hot UI or retiring lists | `foundation::SmallVector<T, N>` (intrinsics at `-O3` for ≤ 64 B); erase via `ranges::remove_if` |
| CFG-CPP-03 | C++ | `std::map` / `std::unordered_map` on `NodeId` or handle keys | `foundation::DenseHashMap<K, V>` (dense array + 8-byte Robin Hood buckets); `iter = map.erase(iter)` |
| CFG-CPP-04 | C++ | Associative map keyed by dense sequential `1..N` ID (`cc::KindId`) | Flat `std::vector<T>` indexed by `id.Value - 1` |
| CFG-CPP-05 | C++ | Parallel hand-maintained type lists (`RegisterAll` vs. `WithGridArea`) | Single `KindList<...>` + `if constexpr (requires(P& p) { p.Grid; })` |
| CFG-CPP-06 | C++ | `.value()` on `std::expected`, `throw`/`try-catch`, or `<vulkan_core.h>` in headers | Assert + `*result`; return error/result enums; forward-declare across module boundaries |
| CFG-CPP-07 | C++ | Multi-pass string splitting / `ParamsBox` copy-rebox in UI & repair callbacks | Single-pass `std::string` (SSO), `string_view::find` ranking, in-place `ParamsBox::MutableData()` |
| CFG-CPP-08 | C++ | FNV-1a for schema/content hashes, or untagged `Describe<Ref<T>>` | Use constexpr BLAKE3 (`foundation::reflect::SchemaHash`/`SchemaDigest`, depth 16, `UpdateByte` fast path); qualify wrapper names (`vy.Ref<T>`) |
| CFG-ARCH-01 | Arch | App enables `InstallInputCallbacks = true` or polls `ImGui::GetIO()` directly | Wire `PlatformWindowSystem::SetInputAssembler` + `ImGuiModule::FeedInput` (handles `Text` too) |
| CFG-ARCH-02 | Arch | Stale UI panel after insert, or `BeginStep`/`Undo` collisions across widgets | Separate `Sync()` before panel draw; call `ParameterEdits::Finish()` before every external mutation |
| CFG-ARCH-03 | Arch | Unsigned int drags flicker negative, or `Slider` clamps typed values below `Range` | Split visual bounds (`Min`/`Max`) from hard clamp (`ClampMin`/`ClampMax`) in `LitDragParams` |
| CFG-ARCH-04 | Arch | Shared `EditorUi` widget drops metadata or assumes app-specific fields | Handle picture-less `MessageBounds`, clamp `SetView` zoom, forward full metadata in `DrawFloatTuple` |
| CFG-ARCH-05 | Arch | `applications/` compiles files from `tests/integration_tests/fixtures/` | Respect `foundation → modules → applications → tests`; keep app boot in app or `BootstrapVulkan` |
| CFG-ARCH-06 | Arch | Per-frame $O(N \cdot W + N \cdot S)$ canvas scans or > 80-line multi-variant handlers | Reused `DenseHashMap` + 64-bit pin masks + sorted `selection`; split handlers (< 25 complexity) |
| CFG-ARCH-07 | Arch | Interleaved `AddImage` inside ImGui node loop ($2N+1$ draw calls) | 3-pass batching over frustum-culled `visibleNodes` (chrome → all `AddImage` → overlays = 3 calls) |
| CFG-ARCH-08 | Arch | Stepped `sqlite3_stmt*` across frames or per-frame SQLite queries in UI | Finalize RAII `Statement`s before `COMMIT`/`ROLLBACK` (never return cursors); cache UI index queries and re-query only on `Refresh`/filter/selection change |
| CFG-ARCH-09 | Concurrency | Unpinned `root->Epoch` deref, `mwsrQueue` stop race, or non-POD `SpscRing` items | Pin atomic `globalEpoch` before `currentRoot` (`seq_cst`); drain `activeSubmitters` before `Shutdown`; send PODs over `SpscRing` + copy-on-write `DenseHashMap` snapshots |
| CFG-ARCH-10 | Persistence | WAL open busy, partial-flush replay drift, watcher resurrection, Win32 LockFileEx read fail | Set busy_timeout before WAL; log ARIES post-images; pre-announce FileWrittenAck + tombstone deletes; lock 1-byte high sentinel (0x7FFFFFFF:0); hide OS #ifdefs in foundation/ pimpls |
| CFG-ARCH-11 | Verity/CC | Variant JSON drift, fuzzy-flush false quarantine, per-file git watcher races, MSVC `_Find_vectorized` on 16 B IDs | Use `$type` variants; validate replay against full causal state set (`Absent` included); batch outside edits after `.git/index.lock` + quiet window; put `PreviewOverlay` & recursive `NonCook` inside `FlattenAsset`/`PrepareAssetForCook`; avoid `std::find` on 16 B structs; link `basisu_encoder` with `EXCLUDE_FROM_ALL` + `-clang:-msse4.1` |
| CFG-ARCH-12 | Editor/UI | Idle `Draw()` calls `FlattenAsset`/`Decode`/sort/`ToUuidString()`; $O(N)$ side-table scan inside Outliner loop; CPU 3D `ImDrawList` hacks; `--frames=N` mistaken for behavioral verification | Cache panels on `(id, CommitRevision, overlay.Generation())`; use `PushID(rowIndex)` + stack buffers; index side tables in `DenseHashMap` ($O(1)$); precompute gizmo ring trig tables; use `CurrentTheme()`; draw 3D via Loom + Slang + `ColorPipe`; verify interactions with headless tests |
| CFG-DOC-01 | Docs | Module READMEs grow into chronological lab diaries or rigid STE-ese returns | Split `README.md` vs. `HISTORY.md` (1:1 parity); guard `.github/copilot-instructions.md` & handbooks |
| CFG-TEST-01 | Verify | Plausible-looking bug claim or silent test gap | Verify against live headers/impl first; check exit 0 + 0 validation hits (`DISABLE_VULKAN_OBS_CAPTURE=1`) |

---

## GPU, Loom & `ResourceContext` Invariants

### [CFG-GPU-01] `ResourceContext::Tick` Silent Truncation at `k_MaxConsumerTimelines` (4)
- **Where seen:** `applications/NoiseLab/src/main.cpp` (`LabApp::tickResources`), `modules/RhiResources/src/ResourceContext.cpp`.
- **Trap:** `TickMessage::Points` holds at most `k_MaxConsumerTimelines = 4` entries and silently drops everything past index 3. `GpuBatch::AppendPendingValues` pushes up to `1 + k_MaxClosedPrograms = 9` program timelines, so appending an application graph's timeline *after* it drops the app timeline after 4 topology edits—causing `ResourceContext` to retire `cc` images against a stale pending value while previews are still reading them.
- **Rule:** Always place application graph timelines **first** in the `ConsumerTimelineValue` vector passed to `ResourceContext::Tick()`.

### [CFG-GPU-02] `PendingValue()` vs. `LastSubmit().Value` on Non-Submitting Paths
- **Where seen:** `GpuBatch::AppendPendingValues`, `LabApp::Stop()`.
- **Trap:** `loom::Graph::PendingValue()` returns `LastSignaled + 1`. Passing it to `ResourceContext::Tick()` when the graph is idle, minimized, or shutting down stalls resource retirement forever because `LastSignaled + 1` will never be signaled.
- **Rule:** Pass `PendingValue()` only while the loop is actively submitting that graph; pass `LastSubmit().Value` in shutdown drain or idle graphs.

### [CFG-GPU-03] Cross-Graph `rhi::GpuWait` Semaphore Lifetime & Reader Eviction
- **Where seen:** `GpuBatch::RemoveClosedPrograms`, `PreviewAtlas`, `ContentGpuTest` Scenario 17.
- **Trap:** `LoomGraph::Supply(..., supplier_wait)` requires the wait semaphore to stay alive until the consumer's first submit referencing it completes on the GPU. Destroying a closed `GpuProgram` when only `GpuBatch::IsQuiet()` is true can destroy a `VkSemaphore` still referenced by an in-flight reader submit (`VUID-vkDestroySemaphore-semaphore-05149`) or a deferred `OnTrigger` pass. Also do **not** clear `FactsOf::Ready` early on CPU completion alone when both graphs keep `GENERAL` layout—Loom emits no layout-transition barrier, so the wait is the GPU dependency.
- **Rule:** Register external reader graphs with `GpuBatch::AddReader` / symmetric `RemoveReader`, re-check `FactsOf::Ready` on pending `OnTrigger` lanes after each `GpuBatch::Tick()`, and re-supply a filler handle in `AfterTick()`.

### [CFG-GPU-04] Transfer Ticket Must Be `Submitted` Before Passing to Loom
- **Where seen:** `modules/ImGuiModule/loom/src/ImGuiLoomRenderer.cpp` (`Renderer::BeforeTick`).
- **Trap:** A `ResourceFuture` in `FutureState::Created` may have a ticket before the transfer thread actually submits it (`Completion().Submitted == false`). Loom ignores unsubmitted waits, causing `SYNC-HAZARD-WRITE-RACING-WRITE`.
- **Rule:** Gate `graph.Supply(..., future.Completion())` on `state == Complete || (state == Created && future.Completion().Submitted)`.

### [CFG-GPU-05] Mixed CPU/GPU Graph Shape Projection & Homeless-Recipe Re-Homing
- **Where seen:** `modules/ContentCompiler/gpu/src/GpuBatch.cpp` (`ExtractGpuShape`, `RemoveProgram`).
- **Trap:** Including CPU nodes in a GPU program's shape triggers redundant Loom compiles on pure-CPU edits. When evicting a program that shares a recipe, a single-pass search can re-home the recipe onto a closed LRU program instead of an active open one.
- **Rule:** Project only GPU nodes and GPU→GPU edges for `GpuProgram` shape equality, and re-home shared recipes in two passes (closed LRU fallback first, then open/permanent programs overwriting).

### [CFG-GPU-06] Shared Count Parity for `ImGuiLoomRenderer::AppImages`
- **Where seen:** `modules/ImGuiModule/loom/src/ImGuiLoomRenderer.cpp`, `applications/NoiseLab/src/LabGraph.hpp`.
- **Trap:** `AddDrawPass` takes `span<ResourceKey>` while `Renderer` takes `int32_t app_image_count`. A mismatch lets ImGui allocate a slot that was never imported, causing Loom to silently drop `Supply`.
- **Rule:** Share one `constexpr int32_t` count between graph declaration and renderer construction, and assert in `Renderer::Attach()` that `TextureKey(ownTextureCount - 1)` is imported and `TextureKey(ownTextureCount)` is not.

---

## DiamondDogs Containers, Ownership & C++23 Idioms

### [CFG-CPP-01] No `std::shared_ptr` in Single-Threaded Engine / Document / Handle Code
- **Where seen:** `modules/GraphDocument/GraphDocument`, `modules/ContentCompiler/gpu/GpuProgramHold`.
- **Idiom:** The author strongly avoids `std::shared_ptr` for single-threaded ownership. Prefer contiguous `std::vector<T>` + invertible `std::variant` delta logs (`GraphDocument`) or lightweight non-allocating RAII handles storing `(Owner*, Id)` + an integer count asserted to 0 in `~Owner()` (`RecipeHold`, `GpuProgramHold`).

### [CFG-CPP-02] `foundation::SmallVector<T, N>` for Bounded Hot Allocations
- **Where seen:** `UiControls::DrawLitDrag` (`SmallVector<char, 8>`), `SearchMenu` (`SmallVector<int32_t, 32>`, `SmallVector<char, 128>`), `Inspector` (`DrawEnum`, `DrawPowerOfTwoTag`), `NodeCanvas` (pin masks), `GpuBatch` (`RetiringProgram::Uses`).
- **Idiom:** Inline payloads ≤ 64 bytes compile to pure intrinsics on `-O3` (assembly-audited). Use `SmallVector` over `std::vector`/`std::string` on every per-frame UI path and small bounded list. Note: `SmallVector` does not have a `std::erase_if` overload—use `std::ranges::remove_if` + `.erase(removed.begin(), removed.end())`.

### [CFG-CPP-03] `foundation::DenseHashMap<K, V, Hasher>` Over `std::map` / `std::unordered_map`
- **Where seen:** `applications/NoiseLab/src/PreviewAtlas`, `modules/EditorUi/src/NodeCanvas`.
- **Idiom:** `DenseHashMap` packs entries densely (`SmallVector<value_type, 0>`) with 8-byte Robin Hood buckets and built-in Fibonacci multiply-shift mixing (so identity integer hashers like `id.Value` mix cleanly). All operations are `noexcept`. Note: `erase(iterator)` swaps with back and returns the next valid iterator, so erase loops write `iter = map.erase(iter)`.

### [CFG-CPP-04] Flat `std::vector<T>` for Dense Sequential `1..N` IDs
- **Where seen:** `DocumentCanvas::kindNames`, `InspectorPanel::defaults`.
- **Idiom:** `cc::KindId` values are sequential `1..registry.Count()` and immutable after `Freeze()`. Index a pre-sized `std::vector<T>` by `kind.Value - 1u` (with Debug bounds assert) for $O(1)$ cache-contiguous lookup and zero tree-node allocations.

### [CFG-CPP-05] Single-Source-of-Truth Type Lists
- **Where seen:** `modules/NoiseGraph/src/NoiseKinds.cpp` (`NoiseKindList`).
- **Idiom:** Never duplicate a list of concrete kind/param structs across registration and helper functions. Put all kinds in one `KindList<...>` alias and dispatch via `if constexpr (requires(P& p) { p.Grid; })`.

### [CFG-CPP-06] No Exceptions & Minimal Public Headers
- **Where seen:** `RhiSystem`, `PlatformSystem`, `StarterGraph.cpp`.
- **Idiom:** Never call `.value()` on `std::expected` (throws `std::bad_expected_access`)—assert `has_value()` and dereference `*result`. Replace `throw`/`try-catch` with subsystem error/result enums. Strip `<vulkan/vulkan_core.h>` and third-party headers from public headers; forward-declare across module boundaries.

### [CFG-CPP-07] Zero-Waste String & `ParamsBox` Manipulation
- **Where seen:** `UiText::LabelFromName`, `SearchMenu::RankOf`, `PointLists::PlaceNewPoint`.
- **Idiom:** Build formatted UI labels in a single pass directly into one `std::string` (hitting SSO). Do substring/word-start checks on `std::string_view` without concatenating temporary strings. When repairing a copied `cc::ParamsBox`, mutate `edited.MutableData()` in place rather than copying the inner struct and re-boxing.

### [CFG-CPP-08] Constexpr BLAKE3 Schema Hashes & Qualified Wrapper Names
- **Where seen:** `foundation/include/reflect/SchemaHash.hpp`, `modules/Verity/types/include/verity/VerityRefs.hpp`.
- **Trap:** Using FNV-1a for schema/content hashes weakens collision resistance across builds and tools, and giving `Describe<vy::Ref<T>>` / `Describe<vy::Link<T>>` an untagged `"vy.Ref"` name makes `Ref<TypeA>` and `Ref<TypeB>` collide to the exact same `SchemaHash`.
- **Idiom:** Use constexpr BLAKE3 (`foundation::reflect::SchemaHash`/`SchemaDigest`, `k_Blake3MaxDepth = 16`, `UpdateByte` fast path writing into the block buffer). Build qualified `consteval` `std::array<char, N>` names (`"vy.Ref<...>"`, `"vy.Link<...>"`) so changing a target asset type changes the hash.

---

## Architecture, UI & Input Invariants

### [CFG-ARCH-01] Single-Ingress Input (`InputSystem` + `ImGuiModule::FeedInput`)
- **Where seen:** `OceanFft`, `PlanetView`, `NoiseLab`.
- **Rule:** Apps bind `PlatformWindowSystem::SetInputAssembler(&assembler)` (RAII guard), set `ImGuiModuleCreateInfo::InstallInputCallbacks = false`, and feed `assembler.FinishFrame()` into `ImGuiModule::FeedInput()` every frame. `FeedInput` handles mouse, keys, modifiers, wheel, touch, and `InputEventKind::Text` (`AddInputCharacter`). Never poll `ImGuiIO` directly for app/camera input.

### [CFG-ARCH-02] Editor/Runtime Boundary, Sync-Before-Draw & Undo-Step Discipline
- **Where seen:** `GraphDocument`, `LiveGraph`, `NoiseLab` (`LabApp`, `DocumentCanvas`, `ParameterEdits`).
- **Rules:**
  - Keep editor state in `GraphDocument` and project once via `ExtractRuntimePart` ("The One Simple Trick").
  - Sync cached canvas node descriptions (`DocumentCanvas::Sync()`) *before* drawing `InspectorPanel` so newly inserted nodes and updated diagnostics appear on the same frame (never 1 frame stale or blank).
  - Enforce one open undo step: call `ParameterEdits::Finish()` before every non-Inspector edit (`DocumentCanvas::Push`, `insertNode`, `--edits`, `--add`, `Stop()`) and null-guard optional callbacks (`if (repair != nullptr)`).
  - Always invoke `binder->Open(...)` even when `RuntimePart` is empty so GPU programs release when all nodes are deleted or incomplete.

### [CFG-ARCH-03] Separate Visual Slider Range from Hard Clamp Bounds
- **Where seen:** `UiControls::LitDragParams`, `Inspector::DrawIntRow` / `DrawFloatRow`.
- **Trap:** Passing a visual slider's `[Min, Max]` as `ImGui::DragScalar`'s clamp locks typed values to the slider range, while passing `Min = nullptr` on unsigned integers lets ImGui render negative numbers for a frame before post-draw clamping.
- **Rule:** Keep visual fill/thumb bounds (`Min`/`Max`/`HasBounds`) distinct from `DragScalar` hard limits (`ClampMin`/`ClampMax`/`HasClamp`), and always guard `std::llround` behind `if (clamped)`.

### [CFG-ARCH-04] Reusable `EditorUi` Widgets Must Stay Domain-Agnostic
- **Where seen:** `NodeCanvas`, `CanvasGeometry`, `Inspector::DrawFloatTuple`.
- **Checks:** Ensure widgets degrade cleanly when optional features are absent (`NodeCanvas` drawing `MessageBounds` without `Picture`), clamp untrusted setters (`NodeCanvas::SetView` clamping `Zoom` to prevent `Dots()` infinite loop), and forward full field metadata (`Logarithmic`, `Unit`, `Tint`, `Label`, reset menu) in composite drawers.

### [CFG-ARCH-05] Module Dependency Direction
- **Where seen:** `applications/NoiseLab/CMakeLists.txt`.
- **Rule:** Dependencies flow strictly `foundation → modules → applications → tests`. Never compile files out of `tests/integration_tests/fixtures/` into an application target.

### [CFG-ARCH-06] Frame-Rate Canvas Scaling & Cognitive Complexity
- **Where seen:** `NodeCanvas`, `OceanFft`, `PlanetView`, `ImGuiModule`.
- **Rule:** Avoid $O(N \cdot W + N \cdot S)$ per-frame scans in graph views (index nodes once in `DenseHashMap`, precompute pin-connection bitmasks in one $O(W)$ pass, keep `selection` sorted for binary search). Split multi-branch handlers (`continueDrag`, `FeedInput`, `RunFrames`) into focused helpers so clang-tidy cognitive complexity stays `< 25`.

### [CFG-ARCH-07] ImGui Draw-Call Batching, Culling & 1.93 API Gotchas
- **Where seen:** `modules/EditorUi/src/NodeCanvas.cpp`, `tests/unit_tests/editor_ui/test_node_canvas.cpp`.
- **Trap:** Drawing each node's font-atlas chrome and `list->AddImage(atlasTexture)` in one loop breaks ImGui's batch twice per node ($2N + 1$ draw calls). Also, ImGui 1.93 renamed `ImDrawFlags_RoundCornersTop` → `ImDrawFlags_RoundTop` (with `IMGUI_DISABLE_OBSOLETE_FUNCTIONS`), and headless tests assert if you call `ImDrawCmd::GetTexID()` on an un-uploaded font-atlas `ImTextureData*`.
- **Rule:** Frustum-cull into a reused `SmallVector<size_t, 64> visibleNodes`, then emit Pass 0 (all font-atlas chrome/wires/cards), Pass 1 (all `AddImage` thumbnails in 1 atlas draw call), Pass 2 (overlays/HUD) — constant 3 draw calls for any graph size. Cap Bezier/circle segments explicitly, and check `cmd.TexRef._TexData == nullptr && cmd.TexRef._TexID == id` in headless draw-command tests.

### [CFG-ARCH-08] SQLite Statement Lifetime & Cached UI Queries
- **Where seen:** `modules/Verity/src/AssetIndex.cpp` (`PopulateIndexTables`), `modules/Verity/ui/src/AssetBrowserPanel.cpp`.
- **Trap:** Leaving a stepped `sqlite3_stmt*` alive across `COMMIT`/`ROLLBACK` (or returning cursors across frames) risks SQLite busy/lock errors and WAL checkpoint starvation. Calling `index.FindById()` or allocating `ToUuidString()` inside `Draw()` hits SQLite and the heap every frame when idle.
- **Rule:** Extract write loops into a helper function whose RAII `Statement` locals finalize strictly before `COMMIT` or `ROLLBACK`. Cache query results (`selectedAsset`, `selectedTagsLine`, `visibleAssets`, `selectedUses`, `selectedNeeds`) in UI panels and re-query only on `Refresh`, filter changes, or selection changes.

### [CFG-ARCH-09] Lock-Free Epoch Reclamation, Reactor Shutdown & POD Ring Handoffs
- **Where seen:** `modules/Verity/src/{Snapshot,Committer,FileWriter,FileWatcher,IndexWriter}.cpp`.
- **Traps:**
  - Dereferencing `root->Epoch` before pinning a reader slot in `EpochReclaimer` causes a use-after-free if the committer publishes and deletes `root` while the reader is preempted.
  - Pushing onto `mwsrQueue` concurrently with `Stop()` can hang a caller forever if its message lands behind `Shutdown`.
  - `foundation::SpscRing` requires `std::is_trivially_copyable_v<T>`; assuming `DenseHashMap` copy rehashes misses that it does two raw `memcpy`s (`entries` + flat bucket array).
- **Rules:** Pin an atomic `globalEpoch` integer (`seq_cst`) before loading `currentRoot` (`seq_cst`). Track `activeSubmitters` with an atomic counter and drain it to 0 after clearing `running` before enqueuing `Shutdown`. Pass tiny trivially-copyable PODs (`FileWriteRequest`, `FileWrittenAck`, `IndexWriteRequest`) over `SpscRing` while reader threads pull immutable `DenseHashMap`-backed snapshots through epoch slots.

### [CFG-ARCH-10] Crash-Safe Persistence, FileWatcher Echoes & Win32 Mandatory Locks
- **Where seen:** `modules/Verity/src/{AssetIndex,SessionJournal,VerityHost,FileWriter,FileWatcher}.cpp`, `foundation/src/io/FileLockWin32.cpp`.
- **Traps:**
  - Issuing `PRAGMA busy_timeout` *after* `PRAGMA journal_mode = WAL` lets concurrent open calls hit `SQLITE_BUSY` with a 0 ms timeout.
  - Replaying logical ops over partially flushed disk files drifts after crashes, and moving an asset on replay leaves the old path orphaned if only new paths are tracked.
  - Emitting `FileWrittenAck` *after* `ReplaceTextFile` (or erasing `knownById` on delete) lets delayed `ReadDirectoryChangesW` notifications resurrect deleted assets.
  - Win32 `LockFileEx` over `[0, MAXDWORD]` is a mandatory lock, so external readers (e.g. `ReadTextFile`) fail to read the lock file's PID payload while held.
  - Scattering `#ifdef _WIN32` and OS headers across module `.cpp` files duplicates platform logic and leaks OS dependencies.
- **Rules:** Set `PRAGMA busy_timeout` before `PRAGMA journal_mode = WAL`. Write ARIES-style idempotent post-images (`PostAssets` + `DeletedAssets`) in the journal and delete prior `oldRelPath != relPath` files during replay materialization. Pre-announce `FileWrittenAck` before `ReplaceTextFile` and tombstone deleted IDs while preserving `LastHash`. Lock a 1-byte high sentinel (`OffsetHigh = 0x7FFFFFFFu, Offset = 0`) on Win32 so advisory semantics stay intact and payloads remain readable. Wrap OS primitives behind zero-mutex pimpl headers in `foundation/`.

### [CFG-ARCH-11] Verity V2→CC Seam, Fuzzy-Checkpoint Quarantine & Git-Safe Watcher
- **Where seen:** `modules/Verity/src/{AssetFile,PrototypeFlatten,VerityHost,FileWatcher}.cpp`, `modules/Verity/cc/{CMakeLists.txt,src/SnapshotCook.cpp,src/BasisEncodeKind.cpp,tools/VerityBasisEncoder.cpp}`.
- **Traps:**
  - Encoding variants as `{"type","value"}` breaks strict `foundation::content::JsonDecode` inside `cc::DecodeAsset`.
  - Special-casing scrub overlays in `SnapshotCook` (or stripping `NonCook` only at top level) misses base-prototype edits or leaves nested `x`/`y` layout fields in recipe keys.
  - Sequential record-by-record pre-image validation in `VerityHost::Open` falsely quarantines valid crash journals when debounced `FileWriter` flushed an intermediate or later coalesced revision before the crash.
  - Per-file `ReadDirectoryChangesW` proposals race cross-referencing files during `git checkout`, `git merge`, or multi-lock `git rebase` cycles.
  - `std::ranges::find` / `std::find` on `std::vector<vy::AssetId>` triggers MSVC STL 14.52 `_Find_vectorized` `static_assert(false, "unexpected size")` on 16-byte structs.
  - Building the `basisu` CLI target writes into `third_party/basis_universal/bin`, and `clang-cl` fails `cppspmd_sse.h` without SSE4.1 enabled on `basisu_encoder`.
- **Rules:** Use `foundation`'s `$type` variant form (flat object for structs, `{"$type","value"}` for enums/other). Layer `vy::PreviewOverlay` and recursive `FieldMetadata::NonCook` / `NonCookObjectFields` directly inside `FlattenAsset` and `PrepareAssetForCook`. Record explicit `Absent` (`Existed = false`) pre-states and validate each journal-touched asset against the full causal set of states committed in that segment (`pre`, intermediate `post`/`delete`, final `post`/`delete`), quarantining only genuine branch-switch mismatches into `.vy/journal/quarantine`. Wait out `.git/index.lock` (resolving worktree `gitdir:` files) plus a quiet window (`WatcherQuietWindowMs`), then submit external adds/edits/deletes as one atomic `ProposerKind::Disk` proposal. Use `std::ranges::any_of` or loops instead of `std::find` on 16-byte IDs. Guard `add_subdirectory(.../basis_universal ... EXCLUDE_FROM_ALL)` with `BASISU_EXAMPLES OFF` and add `-clang:-msse4.1` on `basisu_encoder` for `MSVC AND Clang`.

### [CFG-GPU-07] Releasing `GraphBinder` on Refused Generation Swaps
- **Where seen:** `modules/GraphDocument/src/LiveGraph.cpp` (`LiveGraph::refuse`).
- **Trap:** Clearing `roots` and `open` on `isNewContent` refusal without notifying `binder` leaves the previous document's `GpuProgramHold` open in `GpuBatch` until the next valid edit.
- **Rule:** On `isNewContent` refusal, invoke `binder->Open(cc::AuthoredGraph{}, cc::IngestResult{})` so `GpuGraphBinder` releases the previous generation's GPU program immediately.

### [CFG-GPU-08] Mandatory `ColorPipe` + `imgui_loom` Presentation
- **Where seen:** `applications/Svarog/{SvarogGraph,main}.cpp`, `.github/copilot-instructions.md`.
- **Trap:** Bootstrapping a windowed app on `ImGuiRenderer::OfficialVulkan` directly onto the swapchain bypasses display colorspace detection, HDR transfer encoding, and `--paper-white`.
- **Rule:** Always resolve display targets via `color::ResolveDisplayTarget`, render UI into a persistent RGBA8 image with `imgui_loom::AddDrawPass` (`RunPolicy::OnTrigger`) + `imgui_loom::Renderer` (gated on `ReadyForFrame`), and composite onto `loom::SwapchainFrameTarget` via `ColorComposite` pinned from `DisplayTarget::Encoding`.

### [CFG-ARCH-12] Zero-Churn Editor Panels, Generation-Tracked Overlays & Real GPU Viewports
- **Where seen:** `applications/Svarog/`, `modules/Verity/ui/`, `modules/World/runtime/`.
- **Traps:**
  - Drawing 3D geometry via CPU painter-sorted `ImDrawList` triangles produces broken lighting/depth and duplicates math already in `foundation/include/math/`.
  - Calling `FlattenAsset`, `CreateValue`, `DecodeTypedDataErased`, `RefreshFromHost` sort/rebuild, `ToUuidString()`, or `std::format` inside `Draw()` burns heap allocations and CPU every idle frame at 120 FPS.
  - Linear-scanning `WorldLoweringSideTable::Entries` from an Outliner icon callback or `RebuildFromTables` makes per-frame draw / rebuild $O(N^2)$.
  - Manual `MarkOverlayDirty()` scatter-calls miss edits written by `AssetInspectorPanel` into `PreviewOverlay`, leaving the viewport stale during Details scrubs.
  - Hardcoding `MakeEditorTheme()` in shared panels (`CookHealthPanel`) ignores the active theme (`CurrentTheme()`).
  - Accepting `--frames=N` exit 0 as proof that picking, gizmos, or color widgets work hides broken interaction logic.
- **Rules:** Render 3D viewports through Loom + Slang + `ColorPipe` using `foundation/include/math/` SIMD types (`ToVector`, `Quaternion::Conjugate()`). Track `vy::PreviewOverlay::Generation()` monotonically so viewport and inspector caches invalidate automatically on any preview mutation. Cache decoded inspector values and outliner rows on `(id, CommitRevision, overlayGeneration)` and clear cache on commit so rejected edits snap back. Use `ImGui::PushID(rowIndex)` and stack buffers instead of per-frame `std::string` formatting, index side tables in `DenseHashMap` / flat arrays ($O(1)$), precompute gizmo ring `(cos, sin)` tables, use `dd::ui::CurrentTheme()`, and pair UI/viewport features with headless interaction tests.

---

## Documentation, Comments & Verification Habits

### [CFG-DOC-01] Preventing Doc Bloat & STE-ese Regressions
- **Split:** `README.md` is strictly present-tense current spec; `HISTORY.md` holds Quick Index + `[PREFIX-SUBSYS-NN]` cards with 1:1 parity.
- **Register:** If rigid STE-ese (*"a small picture of"*, *"goes away"*, *"hears of it"*, *"lets go of"*) creeps back across agent runs, audit `.github/copilot-instructions.md` (`## Writing style`), `CLAUDE.md`, and `docs/*-agent*.md` startup checklists—agents faithfully obey stale strict-STE directives.

### [CFG-TEST-01] Verify Every Claim Before Reporting
- **Live-header check:** Always check the actual header in-tree before calling a bug. Saved us from false alarms on ImGui 1.92.8's swapped `AddRect(..., thickness, flags)` signature, `GraphDocument::CheckWire` cycle soundness during rewiring, and `LaunchStage` consuming unrecognized CLI flags.
- **Pass criteria:** Build `ninja-clang-cl` Debug with 0 warnings; run tests from their own output folders with `DISABLE_VULKAN_OBS_CAPTURE=1`; require exit 0 and 0 `Validation Error`/`VUID_NAME` hits. On comment-only passes, verify via `git diff` that zero code lines changed.
