# SceneDeferred

The shared opaque deferred scene, and the temporal passes after it. Every geometry producer (terrain, scatter, trees)
writes one GBuffer; SceneDeferred lights it by shading class; water and volumetric layers draw over the result; TAA and
auto exposure come last. The decisions behind this layout are G1 to G8 in the PlanetGen terrain plan (2026-12-11).

Two libraries share one cook (`scene_deferred_shaders`, bundle `SceneDeferred`):

| File | Holds |
|---|---|
| `include/SceneDeferredLoom.hpp` | `scene::SceneDeferredGraph`: the GBuffer, its clear, tile classification, the lighting classes, the opaque depth copy. |
| `include/SceneGBufferLayout.hpp` | The C++ mirror of `assets/shaders/shading/scene/SceneGBuffer.slang`: class IDs, flags, tile size, list sizes. Change both together. |
| `include/TemporalLoom.hpp` | `ocean::OceanTemporalGraph`: TAA and auto exposure (Slang module `SceneTemporal`). The C++ names still say Ocean; a rename is a follow-up. |

## Frame order

```
DeclareGBuffer:   Scene.GBuffer.Clear ─► anchor GBufferOpen
producers:        each opaque producer draws after GBufferOpen, and exposes its own anchor
DeclareLighting:  after GBufferOpen, the environment and every producer anchor:
                  Tiles.Reset ─► Tiles.Classify ─► Tiles.BuildArgs ─► Lighting.Sky ─► Lighting.Standard
                  ─► Lighting.OpaqueDepthCopy ─► anchor OpaqueLit
layers:           water (the Ocean module's OceanWaterGraph), later volumetrics, after OpaqueLit
temporal:         TAA, auto exposure
```

The application wires the producer anchors into `SceneLightingDeclaration::AfterProducers`. Producers do not know each
other, and SceneDeferred knows none of them by name.

## The GBuffer

17 bytes per pixel of colour targets, plus 4 for depth. All are frame images at the size of the extent target.

| Key | Format | Contents |
|---|---|---|
| `Scene.GBuffer.BaseColor` (RT0) | `R10G10B10A2Unorm` | `sqrt(base colour)` in the scene working primaries. `.a`: 2 bits of lighting flags, and nothing that classification or TAA reads. |
| `Scene.GBuffer.Normal` (RT1) | `R32Uint` | World normal, octahedral, two snorm16 values. Not blendable: a decal is a compute pass or a class. |
| `Scene.GBuffer.Material` (RT2) | `RGBA8Unorm` | Perceptual roughness, metalness, custom 0, custom 1. The standard class reads custom 0 as ambient occlusion. |
| `Scene.GBuffer.Motion` (RT3) | `RG16Float` | Screen motion in UV units, current minus previous. TAA reads it. |
| `Scene.GBuffer.Class` (RT4) | `R8Unorm` | 5 bits of class, 3 bits of flags (reactive, receives decals, spare). |
| `Scene.GBuffer.Emissive` | `RGBA16Float` | Emissive and baked indirect radiance. The standard lighting adds it. |
| `Scene.Depth` | `Depth32Float` | Reverse Z: 0 is the far plane and the cleared value. |

Why sqrt for the base colour: 10-bit linear has about 20 codes below linear 0.02; sqrt has about 145; 8-bit sRGB has
about 39. At white a sqrt step is about 0.2% of linear. sRGB would also tie the stored colour to Rec.709 primaries.

**RT4 is `R8Unorm`, not `R8Uint`,** because Lodestone's `TextureFormat` has no `R8Uint` yet (request D2 in `Lodestone/docs/diamonddogs-requests.md`). The shader stores
`code / 255` and decodes with `round(x * 255)`, which is exact. Move to `R8Uint` when Lodestone has it.

**Class 0 is the sky,** the cleared value. Class 1 is the standard class. A class with no lighting pass yet is lit as
the standard class. Keep quality tiers and feature toggles out of the class ID: use flags or specialization constants.

Every producer writes all six colour targets. A producer with no emission still writes zero to `Emissive`; Loom has no
colour write mask yet (a request for the author, since Loom is hers).

## Tile classification

`SceneTileClassifyCS` runs one group per 8x8 tile, ORs the classes of its pixels in group shared memory, and appends
the tile to one list per class present. `SceneTileArgsCS` turns each count into a 2D indirect dispatch of rows of 4096
groups, because WebGPU and the Vulkan minimum allow 65535 groups on one axis. Each list holds up to 524288 tiles (8K at
8x8). The lighting passes skip pixels of another class, so a mixed tile is lit once per class, each pass writing only
its own pixels.

## Lighting

- **Sky** (`SceneSkyCS`): the Hillaire sky view and sun disk, times the sky intensity scale; black (alpha 0) when the
  atmosphere is off. It is the formula the ocean lighting used for its sky pixels, unchanged, so OceanFft's sky is the
  same to the bit.
- **Standard** (`SceneStandardLightingCS`): GGX with height-correlated Smith visibility, Lambert diffuse, the sun from
  the atmosphere's `SunRadianceAp1`, the sky SH for diffuse and a rough specular, the emissive, then the aerial
  perspective. **No producer exercises it yet.** PlanetView terrain (T0) is the first, and its check comes with it.
- **Opaque depth copy** (`SceneOpaqueDepthCopyCS`): `R32Float`, full resolution. It is the water's refraction depth and
  the start of a later Hi-Z chain. TAA disocclusion should use the full-resolution history depth, not a half-size Hi-Z.

`SceneColor` (`Scene.Color`, RGBA16Float) is written with write-only storage only. WebGPU core allows read-write
storage only on r32 formats, so no pass reads and writes it in place; a water layer reads it and writes its own target.

## Water and later layers

The water is a layer, not a GBuffer class (`modules/Ocean`, `OceanWaterGraph`). It draws after `OpaqueLit`: it tests
against the scene depth, writes the depth and the motion, and keeps its own private GBuffer for its lighting. Its
lighting pass samples `SceneColor` and `OpaqueDepth` for refraction, and passes the opaque colour through where no
water was drawn. Refraction shows only opaque geometry: where the refracted ray finds the far plane, the water is deep.

## Not done yet

- TAA still has no history-depth disocclusion test, and no reactive-flag weighting (G6).
- No producer sets the reactive or decal flags.
- Emission bandwidth on WebGPU is not measured (G3). A depth prepass is the next step once a second opaque producer exists.
- The C++ namespace of the temporal graph is still `ocean`.
