# World (`world_types`)

Zero-RHI authored world-file types and schema-checked runtime save state.

## Coordinate Convention

World space is right-handed in metres: `+X` right, `+Y` up, `-Z` forward. In a `FlatPlaneFrame`, up is `+Y`.

- `Frame::OriginFromRoot` stores double-precision metres from the world root.
- `PlacedItem::Position` stores double-precision metres relative to the owning `Level`'s `Frame`.
- `Rotation` fields store canonical unit quaternions as `std::array<float, 4>` (`x, y, z, w`, `w >= 0`). Storing
  quaternions as arrays makes Verity's 3-way merge treat each rotation as one atomic value instead of merging
  components.

## Asset Types

| Type | Short Type | Storage | Prototype | Purpose |
|---|---|---|---|---|
| `world.Frame` | `frame` | Leaf | No | Reference frame (`FrameShape`, `OriginFromRoot`, `Rotation`). |
| `world.Level` | `level` | Container | No | Level referencing a `Frame`, `StartPose`, and `TimeOfDayHours` (`[0, 24]`). |
| `world.PlacedItem` | `item` | Leaf | Yes | Placed item with frame-local `Position`, `Rotation`, `ItemPayload`, `Visible`, `Locked`. |

The owning `Level` of a `PlacedItem` lives in `AssetHeader::ContainerId` (`in`), and sibling ordering lives in
`AssetHeader::SortKey` (`sortKey`). Per-axis `Scale` lives on payloads (`PlaceholderBoxPayload`,
`StaticMeshPayload`), not on `PlacedItem`.

## Save State

`WorldSaveState` stores `LevelId`, `Pose`, and `TimeOfDayHours` with no entity handles. `SaveWorldState` writes JSON
atomically via `foundation::io::ReplaceTextFile` and stamps `foundation::reflect::SchemaHash<WorldSaveState>()` as
a 16-character hex string. `LoadWorldState` rejects any file whose schema hash differs with
`WorldSaveError::SchemaHashMismatch`.
