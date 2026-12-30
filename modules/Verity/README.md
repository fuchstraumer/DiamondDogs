# Verity

Verity (namespace `vy`) is the authored content store for DiamondDogs. Canonical asset files live on disk as
deterministic `.vy.json` files in git, large binary payloads live in a content-addressed BLAKE3 blob store, and a
rebuildable SQLite WAL index serves queries and diagnostics.

## Targets and Layout

| Target | Platforms | Links | Purpose |
|---|---|---|---|
| `verity_types` | Native, Emscripten | `foundation` | IDs, typed `Ref<T>` / `Link<T>`, `BlobRef`, `AssetHeader`, and `Describe<T>` specializations. |
| `verity` | Native only | `verity_types`, `foundation`, `blake3`, `sqlite3` | `TypeRegistry`, `BlobStore`, canonical JSON codec, schema migrations, validators, 3-way merge, and `AssetIndex`. |
| `verity_assets` | Native only | `verity`, `graph_document`, `ocean_sea_state_types`, `planet_descriptor`, `foundation` | Registration helpers and legacy converters for built-in authored asset types (`noise.Graph`, `ocean.SeaState`, `planet.PlanetDescriptor`). |
| `verity_ui` | Native only | `verity`, `editor_ui`, `foundation` | Cached ImGui `AssetBrowserPanel` over `AssetIndex`. |
| `VerityCli` | Native only | `verity_assets`, `verity` | Command-line tool for validation, three-way merge, and index rebuild. |

`verity_types` has no SQLite, BLAKE3, JSON, RHI, or ImGui dependency. `verity` has no RHI or ImGui dependency.

## On-Disk Format and Merge

- **File names:** `<slug>.<short6>.<short_type>.vy.json`. `SanitizeSlug` normalizes free-form names into lowercase
  hyphen-separated slugs. `short6` is the first 6 lowercase hex characters of `AssetId`.
- **Canonical JSON:** Top-level keys appear in fixed order (`vy`, `type`, `schema`, `id`, `name`, `tags`, `prototype`,
  optional `in`, optional `sortKey`, `data`, optional `links`). Nested object keys are sorted lexicographically, floats
  use shortest round-trip formatting (`std::to_chars`), indentation is 4 spaces, and files end with a trailing newline.
- **References:** `vy::Ref<T>` represents a build input (`{"ref": {"id", "path", "object"}}`). `vy::Link<T>` is a
  navigation-only reference (`{"link": {"id", "path"}}`). `ContainsLink<T>()` detects `vy::Link` fields at compile
  time so content compiler kinds can reject them. `Describe<vy::Ref<T>>` and `Describe<vy::Link<T>>` encode the target
  type name so swapping target types changes `foundation::reflect::SchemaHash<T>()`.
- **Blobs:** Immutable payloads are stored under `<blobs_root>/<hex[0..2]>/<hex[2..4]>/<hex>.bin`, keyed by BLAKE3.
  Writes are atomic via `foundation::io::ReplaceBinaryFile`. Reads verify both byte size and digest.
- **Migrations:** Types register pure JSON-to-JSON migration steps `1 -> 2 -> ... -> SchemaVersion` with a compile-time
  `SchemaHash<T>()` check. Older files migrate in memory. Newer files open read-only with a warning.
- **Three-way merge:** `MergeAssetJson` merges JSON objects by key (including `data.objects` by `ObjectId`), merges
  `tags` as a sorted set, reports field-level conflicts with exact paths, and always emits valid canonical JSON.

## SQLite Index and Queries

`vy::AssetIndex` opens `<project>/.vy/index.sqlite` in WAL mode (`synchronous=NORMAL`, `foreign_keys=ON`,
`busy_timeout=5000`). The public header forward-declares `sqlite3` and does not include `<sqlite3.h>`.

`Rebuild(project_root, registry)` drops and recreates all tables (`assets`, `refs`, `tags`, `names` FTS5 trigram,
`blobs`, `blob_owners`, `prototypes`, `problems`) inside one `BEGIN IMMEDIATE ... COMMIT` transaction. Malformed files
and duplicate `AssetId`s are recorded in `problems`; duplicated IDs are excluded from `assets` so neither copy wins.

- `Search(text_query, required_tags)` uses FTS5 trigram matching with escaped phrases for queries of 3 or more
  characters, a case-insensitive `LIKE` fallback for shorter queries, and exact intersection across `required_tags`.
- `WhatUses(target, include_links)` and `WhatNeeds(source, include_links)` run cycle-safe recursive CTEs over `refs`
  and `prototypes`.
- `OrphanBlobs()` lists blobs on disk with no row in `blob_owners`.

## CLI Commands

`VerityCli` (`vy`) exposes the V0 offline workflows:

- `init <dir>`: creates `vy.project.json`, `.gitattributes`, `assets/`, `blobs/`, and `.vy/`.
- `check [dir]`: parses, migrates, and validates project assets and prints diagnostics.
- `merge <base> <ours> <theirs> [output]`: runs `MergeAssetJson` for git's `merge=vy` driver.
- `rebuild [dir]`: recreates `.vy/index.sqlite` from disk and reports indexed assets, orphan blobs, and problems.
- `adopt <source_file> --project <dir> [--path <logical_path>]`: wraps a legacy file as a `.vy.json` asset with a new ID.
- `query <dir> search <text> [--tag <tag>...] | uses <uuid> [--links] | needs <uuid> [--links] | orphans | problems`:
  queries `.vy/index.sqlite` and prints deterministic lines.

## Asset Browser

`vy::ui::AssetBrowserPanel` (`verity_ui`) wraps `AssetIndex` in a cached ImGui panel. It re-queries SQLite only on
`Refresh`, filter changes, or selection changes. It provides text/type/tag filters, a clickable problem-count toggle,
an asset table with read-only badges, and a dependency drawer (`What uses this` and `What this needs`) with an
`Include links` toggle and click-to-jump navigation.

## Tests

- `verity_tests`: IDs, UUID v4 generation, `ContainsLink`, qualified `Ref`/`Link` schema hashes, `TypeRegistry`,
  `BlobStore`, canonical JSON codec, migrations, validators, 3-way merge, and `AssetIndex`.
- `verity_ui_tests`: `AssetBrowserPanel` filtering, dependency queries, link toggle, problem reporting, and headless
  ImGui rendering across multiple frames.
