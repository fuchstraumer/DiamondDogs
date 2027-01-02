# Assets (`asset_types`)

Zero-RHI authored asset schemas (namespace `asset`) for textures, PBR materials, and static meshes.
Every type is described with `foundation::reflect::Describe<T>` and checked against `schemas.lock.json`
during `asset_types_tests` `POST_BUILD` and CTest runs.

## Authored Types

| Type | Verity Type Name | Short Type | Prototypes | Role |
|---|---|---|---|---|
| `asset::Texture2D` | `asset.Texture2D` | `tex` | No | Source image blob (`PNG`, `JPEG`, `EXR`, or pre-packed `KTX2`), color space, channel layout, normal Y sign, addressing, and height bounds. |
| `asset::Material` | `asset.Material` | `mat` | Yes | Surface shading model (`Standard`, `Foliage`, `Unlit`), scalar PBR factors, and optional `vy::Ref<asset::Texture2D>` bindings. Verity prototypes form Unreal-style material instance chains. |
| `asset::StaticMesh` | `asset.StaticMesh` | `mesh` | No | Source mesh blob (`FBX`, `OBJ`, or `megapack` `.mesh` v3), node filter, unit scale, cleanup/cluster cook knobs, and default `vy::Ref<asset::Material>` slots. |

## Pipeline Boundary

`asset_types` holds Stage 1 authored intent only: no GPU handles, vertex buffer formats, or descriptor
indices. `world_types` depends on `asset_types` so `world::StaticMeshPayload` references
`asset::StaticMesh` and optional `asset::Material` overrides through typed `vy::Ref<T>` fields.
