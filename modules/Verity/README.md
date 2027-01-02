# Verity

Verity (namespace `vy`) is the authored content store for DiamondDogs. Canonical asset files live on disk as
deterministic `.vy.json` files in git, large binary payloads live in a content-addressed BLAKE3 blob store, and a
rebuildable SQLite WAL index serves queries and diagnostics.

## Targets and Layout

| Target | Platforms | Links | Purpose |
|---|---|---|---|
| `verity_types` | Native, Emscripten | `foundation` | IDs, typed `Ref<T>` / `Link<T>`, `BlobRef`, `AssetHeader`, and `Describe<T>` specializations. |
| `verity` | Native only | `verity_types`, `foundation`, `blake3`, `sqlite3` | `TypeRegistry`, `BlobStore`, canonical JSON codec, schema migrations, validators, 3-way merge, `AssetIndex`, V1 concurrency (`Committer`, `Proposer`, `SnapshotStore`, `EpochReclaimer`), and V1 host persistence (`VerityHost`, `HostLock`, `SessionJournal`, `FileWriter`, `FileWatcher`, `IndexWriter`). |
| `verity_assets` | Native only | `verity`, `asset_types`, `world_types`, `graph_document`, `ocean_sea_state_types`, `planet_descriptor`, `foundation` | Registration helpers, validators, and legacy converters for built-in authored asset types (`noise.Graph`, `ocean.SeaState`, `planet.PlanetDescriptor`, `asset.Texture2D`, `asset.Material`, `asset.StaticMesh`, `world.Frame`, `world.Level`, `world.PlacedItem`). |
| `verity_cc` | Native only | `verity`, `asset_types`, `content_compiler`, `meshoptimizer`, `basisu_transcoder`, `foundation` | `SnapshotCookBuilder`, `CookRuleRegistry`, Stage 2–3 core asset cook rules and kinds (`BasisEncodeKind`, `Ktx2ValidateKind`, `FbxMeshExtractKind`, `MegapackMeshImportKind`, `MeshOptimizeKind`, `MeshBuildLodsKind`, `MeshBuildMeshletsKind`, `MeshPackKind`, `MaterialPackKind`), `CanonicalMesh`, `RuntimeMesh` (`DDMR` v1), and pimpl'd `Ktx2Transcoder`. Verified zero-RHI via `bootstrap_assert_no_rhi`. |
| `VerityBasisEncoder` | Native only | `basisu_encoder` (+ `stb_image`) | Standalone child-process texture decoder/encoder invoked by `BasisEncodeKind` for up to four `DDTX`, `PNG`, and `JPEG` inputs. Streams one image at a time, retains only used channels, downsamples R/G/B in linear light when `--srgb` is set (keeping A linear), upscales smaller inputs bilinearly, packs channels via `--pack=`, refuses 16-bit PNGs (`use Ktx2R16`), encodes `UASTC_LDR_4x4` KTX2, `XXXY` normal BC5 layout, and wrap/clamp mipmaps. |
| `VerityMeshImporter` | Native only | `ufbx_lib`, `verity_cc`, `foundation` | Standalone child-process FBX extractor invoked by `FbxMeshExtractKind`. Extracts level-0 geometry into right-handed `+Y`-up metre `DDMC` (`Mesh/Canonical`) with `geom_to_world` tangents, per-slot `node->materials` fallback, and clean OOM exit handling. |
| `verity_ui` | Native only | `verity`, `content_compiler`, `editor_ui`, `foundation` | Cached ImGui `AssetBrowserPanel` over `AssetIndex` with optional `SyncHost` refresh, `CookHealthPanel` for broken child-process kinds, and `VerityProposalSink` bridge. |
| `verity_tools` | Native only | `verity`, `agent_tools`, `foundation` | Agent tool registration exposing live `VerityHost` read/propose/undo/query commands over `ToolServer`. |
| `VerityCli` | Native only | `verity_assets`, `verity`, `verity_tools`, `agent_tools` | Command-line tool for offline workflows and live `vy host <dir> --tool-port=<port>` serving. |

`verity_types` has no SQLite, BLAKE3, JSON, RHI, or ImGui dependency. `verity` has no RHI or ImGui dependency.

## On-Disk Format and Merge

- **File names:** `<slug>.<short6>.<short_type>.vy.json`. `SanitizeSlug` normalizes free-form names into lowercase
  hyphen-separated slugs. `short6` is the first 6 lowercase hex characters of `AssetId`.
- **Canonical JSON:** Top-level keys appear in fixed order (`vy`, `type`, `schema`, `id`, `name`, `tags`, `prototype`,
  optional `in`, optional `sortKey`, `data`, optional `links`). Nested object keys are sorted lexicographically, floats
  use shortest round-trip formatting (`std::to_chars`), indentation is 4 spaces, and files end with a trailing newline.
  Variant payloads use the `$type` discriminator aligned with `foundation::content::JsonSink` and
  `foundation::content::JsonDecode`.
- **References:** `vy::Ref<T>` represents a build input (`{"ref": {"id", "path", "object"}}`). `vy::Link<T>` is a
  navigation-only reference (`{"link": {"id", "path"}}`). `ContainsLink<T>()` detects `vy::Link` fields at compile
  time. `Describe<vy::AssetId>` has `NotABuildInput = true`, so content compiler kinds refuse `AssetId`, `Ref` and `Link`
  in `Params`: ingestion must turn a `Ref` into an input. `Describe<vy::Ref<T>>` and `Describe<vy::Link<T>>` encode the target
  type name so swapping target types changes `foundation::reflect::SchemaHash<T>()`.
- **Blobs:** Immutable payloads are stored under `<blobs_root>/<hex[0..2]>/<hex[2..4]>/<hex>.bin`, keyed by BLAKE3.
  Writes are atomic via `foundation::io::ReplaceBinaryFile`. Reads verify both byte size and digest.
- **Migrations:** Types register pure JSON-to-JSON migration steps `1 -> 2 -> ... -> SchemaVersion` with
  `SchemaHash<T>()` computed from reflection metadata at registration time. Older files migrate in memory. Newer files
  open read-only with a warning.
- **Three-way merge:** `MergeAssetJson` merges JSON objects by key (including `data.objects` by `ObjectId`), merges
  `tags` as a sorted set, reports field-level conflicts with exact paths, and always emits valid canonical JSON.

## V1 Concurrency and Committer

- **Lock-free snapshots:** `SnapshotStore` publishes immutable `Snapshot` roots backed by `foundation::DenseHashMap`.
  Readers pin an epoch with `SnapshotHandle` via `EpochReclaimer` (expandable 64-slot blocks) with no mutexes and no
  `std::shared_ptr`.
- **Proposal lifecycle:** `ProposalMachine` enforces legal state transitions at compile time (`StateSubmitted`,
  `StateApplied`, `StateStale`, `StateCommitted`, `StateInvalid`).
- **Single-writer reactor:** `Committer` serializes all mutations on one thread fed by `mwsrQueue`. It checks
  Kung-Robinson read sets, applies copy-on-write ops via `ApplyAndValidateProposal`, runs typed and incremental
  `ValidateSnapshotDelta` validators, records per-proposer undo/redo stacks, publishes the next snapshot, and notifies
  the commit listener.
- **Optimistic proposer:** `Proposer::Commit` retries up to `k_MaxProposerStaleRetries` (3) times on `Stale` before
  returning the conflict to the caller.
- **STM waiting:** `Committer::WaitForChange` blocks a caller until any watched `(AssetId, ObjectId)` changes, or
  returns revision `0` on shutdown. `RegisterAsyncWaiter` provides non-blocking notification.

## V1 Host and Persistence

`vy::VerityHost` coordinates live project state over `<project_root>` with zero mutexes:

- **Host lock:** `HostLock` takes an OS exclusive lock on `<project>/.vy/vy.lock`. If another host holds the lock,
  `Open` returns `HostAlreadyLocked` unless `HostOptions::AllowReadOnlyFallback` is set.
- **Session journal:** `SessionJournal` appends each committed proposal as a BLAKE3-verified image-only JSON Lines
  record under `<project>/.vy/journal/*.vyj` and flushes it before `Committer::Submit` returns. On reopen, `VerityHost`
  replays committed records over stale disk files (quarantining records whose pre/post-image hashes disagree with disk)
  and truncates the journal after a clean close.
- **Debounced atomic writer:** `FileWriter` coalesces dirty assets across `WriteDebounceMs` and writes canonical
  `.vy.json` files atomically, acknowledging each written revision back to `VerityHost` for echo suppression.
- **External file watcher:** `FileWatcher` watches `<project>/assets` via `ReadDirectoryChangesW`, suppresses echoes
  from `FileWriter`, and submits clean outside edits as `ProposerKind::Disk`. Conflicting or invalid external writes
  leave the snapshot intact and invoke the conflict callback.
- **Batched SQLite index:** `IndexWriter` coalesces asset updates and deletes into single-transaction
  `AssetIndex::ApplyBatch` commits on `.vy/index.sqlite` in WAL mode (`synchronous=NORMAL`, `foreign_keys=ON`,
  `busy_timeout=5000`).

## V2 ContentCompiler Integration (`verity_cc`)

`verity_cc` bridges immutable Verity snapshots to content-addressed `ContentCompiler` (`cc`) recipes with zero RHI
dependencies:

- **Prototype flattening (`PrototypeFlatten`):** `FlattenAsset` walks an asset's prototype chain from root to child and
  merges `data` JSON into canonical form with collected `Ref` and `BlobRef` edges (honoring optional `PreviewOverlay`
  edits). `PrepareAssetForCook` strips all `Ref`, `Link`, `BlobRef`, `AssetId`, header identities, and recursive
  `NonCook` fields so asset renames, moves, link edits, and clones preserve identical recipe keys.
- **Snapshot cook lowering (`SnapshotCookBuilder` & `CookRuleRegistry`):** `SnapshotCookBuilder` lowers a pinned
  `Snapshot` (plus optional `PreviewOverlay`) and its transitive dependencies into a `cc::AuthoredGraph`, emitting
  deduplicated `cc.Asset` nodes, `cc.Source` nodes for `BlobRef` edges, and `cc.Tool` nodes for external encoders. It
  performs recursive `Ref<T>` lowering with cycle, expected-type, and per-type `CookRefPolicy` (`FailParent` or
  `RecordFailedRef`) handling. `CookRuleRegistry` maps Verity asset type names to post-lowering `CookRuleFn` callbacks.
- **Core asset cook rules (`AssetCookRules`):** `RegisterCoreAssetKinds` and `RegisterCoreAssetCookRules` lower
  `asset.Texture2D`, `asset.Material`, and `asset.StaticMesh` via reflected `DecodeJsonErased` with strict parity
  against `AssetTypes.hpp`. `asset.StaticMesh` uses `CookRefPolicy::RecordFailedRef` so a broken material or texture
  never aborts geometry cooking; `BuildMeshMaterialBindingTable` and `ResolveMeshPartMaterials` match cooked mesh parts
  by `SlotName` and assign a visible fallback with warnings when a material is missing or failed.
  `CookMaterialRule` matches texture channels by name against `SurfaceOrd` (`AO`, `Roughness`, `Displacement`,
  `Cavity`, defaults `1.0, 1.0, 0.5, 1.0`) and `SurfaceOrm` (`AO`, `Roughness`, `Metalness`, unused, defaults
  `1.0, 1.0, 1.0, 1.0`), choosing `SurfaceOrm` when any texture supplies `Metalness` and `SurfaceOrd` otherwise.
  It ignores custom (unrecognized) channel names with a warning, validates slot semantics (`RoughnessMap`,
  `MetalnessMap`, `AoMap`, `NormalMap`) and RGB-lane `ColorSpace`, keeps `HeightMap` as its own 16-bit binding,
  allows one texture asset to be referenced in multiple material slots without duplicate-channel errors, rejects
  duplicate surface channel providers from different textures/lanes, and rejects repacking non-PNG/JPEG sources
  (`"repacking needs a PNG or JPEG source"`). A single linear texture whose channels match the chosen layout
  exactly in order passes through without adding a packing node; otherwise a `vy.BasisTextureEncode` node packs
  from source blobs and is recorded on `LoweredAsset::DerivedOutputs`. Standalone per-texture encode nodes
  created during `SnapshotCookBuilder` ref lowering still exist in the graph even when a texture is only used for
  packing.
- **Stage 2–3 cook kinds (all `StoreUse::Disk`, reflected `ParamsSchema`, pinned library versions, and `RamBytes()`):**
  - `vy.BasisTextureEncode` (`BasisEncodeKind`, child process `VerityBasisEncoder`): accepts required `Source` (A) and
    optional `SourceB`/`SourceC`/`SourceD` (B/C/D) inputs (`DDTX`, `PNG`, or `JPEG`), routes output channels through
    `PackR`/`PackG`/`PackB`/`PackA` (`ChannelPick`: `Input` A/B/C/D/`Constant`, `Channel` R/G/B/A, `Invert`,
    `Constant` in `[0, 1]`), refuses unwired picks and unused wired inputs before launching the tool, flips OpenGL
    normal Y via `PackG.Invert = true`, refuses 16-bit PNGs, performs IEC 61966-2-1 linear-light downsampling for R/G/B
    when `--srgb` is set (keeping A linear), and encodes `UASTC_LDR_4x4` KTX2 (`Texture/Ktx2`).
    CLI flags: `--input-format=ddtx|png|jpeg`, `--input-b=<path>:<fmt>`, `--input-c=<path>:<fmt>`,
    `--input-d=<path>:<fmt>`, and `--pack=<r>,<g>,<b>,<a>` (entries `[!]A.R` or `=<0..1>`, e.g.
    `--pack=A.R,B.R,!C.G,=1.0`).
  - `vy.Ktx2Validate` (`Ktx2ValidateKind`, v5): validates pre-encoded `Ktx2Uastc` / `Ktx2R16` / `Ktx2R16BytePlanes`
    headers, dimensions against `MaxResolution`, mip counts, and normal-Y policy (`IsNormal` derived from
    `Normal.X`/`Normal.Y` in `asset::TextureChannels`, refusing `OpenGlPositiveY` normal maps and accepting
    `DirectXNegativeY`). Forwards `Ktx2Uastc`/`Ktx2R16` `CpuBytes` zero-copy, and normalizes `Ktx2R16BytePlanes`
    into plain uncompressed interleaved R16 KTX2 (`supercompression = 0`, rebuilt level index) so runtime decoding
    never needs to know about byte-plane sources.
  - `vy.FbxMeshExtract` (`FbxMeshExtractKind`, child process `VerityMeshImporter`): extracts FBX level-0 meshes into
    canonical `DDMC` (`Mesh/Canonical`), flipping `Uv0.y` to `1 - v` and negating imported `Tangent.w`.
  - `vy.MegapackMeshImport` (`MegapackMeshImportKind`, worker-offloaded): reads `megapack` `.mesh` v3 archival masters
    (world-space baked vertices, 128-tri leaf clusters) into `DDMC`, flipping `Uv0.y` to `1 - v` and negating imported
    `Tangent.w`.
  - `vy.MeshOptimize`, `vy.MeshBuildLods`, `vy.MeshBuildMeshlets` (`MeshCookKinds`, worker-offloaded): prune degenerate
    and position-remapped debris triangles, run `meshoptimizer` cache/overdraw/fetch optimization, whole-mesh LOD
    simplification with cumulative metre error, and meshlet clustering (`<= 64` verts, `<= 124` tris) into `DDMK`
    (`Mesh/Cooked`).
  - `vy.MeshPack` (`MeshPackKind`, worker-offloaded): packs `DDMK` (`Mesh/Cooked`) into 16-byte-aligned `DDMR` v1
    (`Mesh/Runtime`) according to `MeshDrawPath` (`Meshlets`, `Indexed`, `Both`). Uses one mesh-wide snapped `Origin`
    and power-of-two `Step` (falling back to the mesh-wide `Full` vertex layout when `Step > MaxPositionStep` or any
    part UV box exceeds `8.0f`), per-part 16-bit (`<= 65,536` vertices) vs 32-bit indices and meshlet vertex
    references, 32-byte meshlet records recomputed on decoded positions with `meshopt_computeMeshletBounds`, and
    6-bit packed meshlet triangles (`v0 | (v1 << 6) | (v2 << 12)`). In `CookStaticMeshRule`, `CoreAssetCookTools::DrawPath`
    skips `vy.MeshBuildMeshlets` for `Indexed`, errors naming `BuildClusters` when `BuildClusters == false` for
    `Meshlets` or `Both`, and records the packed node as `DerivedOutputs["RuntimeMesh"]`.
  - `vy.MaterialPack` (`MaterialPackKind`, v4): packs reflected non-`Ref` material scalars, `MaterialClass`
    (`StandardOpaque`, `StandardMask`, `FoliageOpaque`, `FoliageMask`, `UnlitOpaque`, `UnlitMask` derived strictly
    from `ShadingModel` and `AlphaMode`), `SurfaceLayout` (`SurfaceOrd` or `SurfaceOrm`), and ref-derived
    `BoundTexturesMask` into `DDMT` (`Material/Cooked`) without adding texture input edges. Two-sided is cull state
    (not a class), and missing textures bind a 1×1 default at runtime (not a class). `Invalid` shading model or alpha
    mode values are rejected via `cc::FailRun`.
- **Binary payload formats (built on `foundation::content::BinaryWriter` / `BinaryReader`):**
  - `DDTX` (`Image/Rgba8`): 16-byte header (`magic`, `width`, `height`, `reserved`) + tightly packed RGBA8 pixels.
  - `DDMC` (`Mesh/Canonical`): 64-byte header + per-part records + bulk `CanonicalVertex` (48 B) + `uint32_t` indices.
    Cooked UVs use `V = 0` at the top of the image. Cooked normal maps are green-down (DirectX). The bitangent is
    `cross(Normal, Tangent.xyz) * Tangent.w` and points down the image (`+V`).
  - `DDMK` (`Mesh/Cooked`): 76-byte header + per-part LOD records + bulk `CanonicalVertex`, indices, `CookedMeshlet`
    (60 B), `MeshletVertices`, and `MeshletTriangles`.
  - `DDMR` (`Mesh/Runtime`, version 1): 64-byte fixed header + 11 × 16-byte section table entries (240 B total),
    followed by 16-byte-aligned zero-padded sections (`Parts`, `Lods`, `Meshlets`, `Positions`, `Attributes`,
    `Indices16`, `Indices32`, `MeshletVertices16`, `MeshletVertices32`, `MeshletTriangles`, tool-only `Names`).
    Quantized vertices are 20 B (`uint16x4` position + 12 B attributes: octahedral `int16x2` normal, `uint16` tangent
    with angle in bits `0..14` and handedness sign in bit `15` where `0 = +1, 1 = -1` measured against Duff et al.
    2017 basis built from the decoded normal with integer hemisphere sign `32767 - abs(nx) - abs(ny) >= 0`, spare
    `uint16`, per-part `uint16x2` UV). Full-layout fallback is 28 B (`float3` position + 16 B attributes with
    `float2` UV). Meshlet records are 32 B (`Center`, `Radius`, `ConeAxis`, `ConeCutoff`, `VertexOffset`,
    `FirstTriangle`, `VertexCount`, `TriangleCount`, `PartIndex`).
  - `DDMT` (`Material/Cooked`, version 3): 88-byte fixed record (`magic`, `version`, packed enum/bool flags,
    `BoundTexturesMask`, and 18 scalar/vector floats). Flag bit layout: `ShadingModel` in bits `0..7`, `AlphaMode` in
    bits `8..15`, `MaterialSurfaceLayout` in bits `16..23`, `DoubleSided` in bit `24`, and `MaterialClass` in bits
    `25..31`. `ReadCookedMaterial` rejects mismatched or `Invalid` classes.
- **Runtime KTX2 transcoding (`Ktx2Transcoder`):** Pimpl-isolated `basisu_transcoder` + raw/Zstd R16 KTX2 decoder
  (including `DecodeR16BytePlanesKtx2` for high-byte then low-byte plane layouts, verified on BARKBOX
  `vdyoajo_height.ktx2` 4096×2048 13-mip Zstd: level-0 mean neighbor diff `highThenLow=88.15` vs
  `interleavedLE=147.86`, `lowThenHigh=20310.71`) producing `BC7_SRGB`, `BC7_UNORM`, `BC5_UNORM`, `RGBA8`, or
  `R16_UNORM` mip chains with zero Basis headers in public includes.

## SQLite Index and Queries

`AssetIndex` forward-declares `sqlite3` in its public header and does not include `<sqlite3.h>`.

`Rebuild(project_root, registry)` drops and rebuilds all tables (`assets`, `refs`, `tags`, `names` FTS5 trigram,
`blobs`, `blob_owners`, `prototypes`, `problems`) inside one `BEGIN IMMEDIATE ... COMMIT` transaction. Malformed files
and duplicate `AssetId`s are recorded in `problems`; duplicated IDs are excluded from `assets`.

- `Search(text_query, required_tags)` uses FTS5 trigram matching (joined on `rowid` synced to `assets.rowid`) with
  escaped phrases for queries of 3 or more characters, a case-insensitive `LIKE` fallback for shorter queries, and
  exact intersection across `required_tags`.
- `WhatUses(target, include_links)` and `WhatNeeds(source, include_links)` run cycle-safe breadth-first traversal
  using a single prepared one-step SQLite statement joined with `assets` and a `DenseHashMap` visited set over `refs`
  and `prototypes`.
- `OrphanBlobs()` lists blobs on disk with no row in `blob_owners`.

## CLI Commands

`VerityCli` (`vy`) exposes offline workflows and a live tool host:

- `init <dir>`: creates `vy.project.json`, `.gitattributes`, `assets/`, `blobs/`, and `.vy/`.
- `check [dir]`: parses, migrates, and validates project assets and prints diagnostics.
- `merge <base> <ours> <theirs> [output]`: runs `MergeAssetJson` for git's `merge=vy` driver.
- `rebuild [dir]`: recreates `.vy/index.sqlite` from disk and reports indexed assets, orphan blobs, and problems.
- `adopt <source_file> --project <dir> [--path <logical_path>]`: wraps a legacy file as a `.vy.json` asset with a new ID.
- `query <dir> search <text> [--tag <tag>...] | uses <uuid> [--links] | needs <uuid> [--links] | orphans | problems`:
  queries `.vy/index.sqlite` and prints deterministic lines.
- `host <dir> --tool-port=<port>`: opens `VerityHost` and serves `verity_tools` over loopback JSON-RPC.

## UI and Agent Tools

- **Asset browser:** `vy::ui::AssetBrowserPanel` (`verity_ui`) wraps `AssetIndex` in a cached ImGui panel. It
  re-queries SQLite only on `Refresh`, filter changes, selection changes, or `SyncHost` revision advances. It provides
  text/type/tag filters, a clickable problem-count toggle, a grid of asset tiles with read-only marks, and a dependency drawer
  beside it (`What uses this` and `What this needs`) with an `Include links` toggle and click-to-jump navigation.
- **Cook health panel:** `vy::ui::CookHealthPanel` (`verity_ui`) surfaces `cc::Executor::BrokenKinds()` in a compact
  ImGui attention banner with per-kind `Reset` and `Reset All` buttons backed by `cc::Executor::ResetBrokenKind()`.
- **Proposal sink:** `vy::ui::VerityProposalSink` bridges inspector edits to `VerityHost` while keeping interactive
  `Preview` edits ephemeral and submitting `Commit` edits through `Proposer`.
- **Agent tools:** `verity_tools` registers live `VerityHost` commands on `agent::ToolRegistry` for reading, querying,
  proposing, and undoing changes.

## Tests

- `verity_tests`: IDs, UUID v4 generation, `ContainsLink`, qualified `Ref`/`Link` schema hashes, `TypeRegistry`,
  `BlobStore`, canonical JSON codec, migrations, validators, 3-way merge, `AssetIndex`, `ProposalMachine`,
  `EpochReclaimer`, `ProposalApply`, `Committer`, host persistence, `VerityHost`, `verity_tools`, prototype flattening
  (`test_prototype_flatten`), snapshot cook lowering (`test_snapshot_cook`), the §15 V1 acceptance suite
  (`test_verity_v1_acceptance.cpp`: 16 seeds × 600 random proposals against a direct oracle, 3-proposer concurrent
  contention, and real `ChildProcess` crash kills with journal replay against `verity_crash_worker`), the V2
  acceptance suite (`test_verity_v2_acceptance`, using test-only `verity_crash_tool` for broken-kind quarantine), and
  Stage 2–3 mesh/texture/material cook, hardening, parity, and disk-cache suites (`test_core_assets`,
  `test_mesh_and_texture_extract`, `test_mesh_cook_hardening`, `test_asset_cook_pipeline`,
  `test_asset_cook_parity_and_cache`).
- `verity_ui_tests`: `AssetBrowserPanel` filtering, dependency queries, link toggle, problem reporting, `SyncHost`
  updates, `CookHealthPanel` healthy and broken child-process recovery flows (`test_cook_health_panel`),
  `VerityProposalSink` preview vs commit behavior, and headless ImGui rendering across multiple frames.
