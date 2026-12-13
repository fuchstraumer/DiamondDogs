# PlanetGen terrain: outline for a planet you can fly over

Status: first outline, 2026-12-10 (Opus). For the author to review. Nothing here is built.

Goal: a fly camera over a whole planet, from orbit down to the ground, with simple collision. Later: many bodies in
one solar system. The first use is to look at the L0 continuum output in 3D.

## 1. The systems

| # | System | Job | First version |
|---|---|---|---|
| S1 | Coordinates and precision | Keep sub-millimetre accuracy at planet and solar-system scale | double on the CPU, camera-relative float on the GPU |
| S2 | Surface domain | Map a patch address to points on the sphere | HEALPix nested quadtree, 12 root faces |
| S3 | LOD selection | Choose which patches to draw | CPU quadtree, screen-space error |
| S4 | Mesh generation | Make triangles for each patch | mesh shaders; one meshlet per patch tile, no vertex buffers |
| S5 | Cracks | Join patches at different levels | edge masks (neighbour level difference at most 1) |
| S6 | Height source | Give the height at any point and level | L0 raw frame + procedural detail (NoiseGraph) |
| S7 | Tile cache | Keep height and material tiles for visible patches | fixed pool of texture array layers + page table |
| S8 | Camera | Smooth flight that joins local frames | double state, speed from altitude, up vector blends to local vertical |
| S9 | Collision | Do not go through the terrain | height under the camera + a buffer, soft clamp |
| S10 | Shading | See the shape | normals from the height tile, slope and height colour, one sun |
| S11 | Multi-body | Many planets and moons | frame tree, floating origin, reference body switch |

Later systems, not in the first pass: atmosphere, water surface, vegetation, GPU-driven LOD (CBT), erosion tiles (E0
in `planetgen-gpu-erosion-plan.md`), streaming from disk.

## 2. S1: precision

The facts that set the design:

- float has a 24-bit mantissa. At Earth radius (6.4e6 m) one float step is about 0.5 m. At 1 AU (1.5e11 m) it is
  about 10 km. So world positions in float fail at both scales.
- Rule: **the GPU never sees a world position.** The CPU keeps positions in double (or int64 metres + float offset
  for solar-system distances). Each frame the CPU computes each patch origin relative to the camera, in double, and
  sends it as float. Vertex positions are float offsets from the patch origin. Near the camera both numbers are small,
  so precision is best where you look.
- Depth: reverse-Z with an infinite far plane (float32 depth). This gives near-uniform relative depth precision, so a
  near plane of 0.1 m and a planet 1e7 m away work in one pass. The near plane can also scale with altitude.

## 3. S2: which transform

Options:

| Option | Good | Bad |
|---|---|---|
| Cube sphere (with a tangent warp) | Simple, many references (Outerra, CDLOD papers), uniform quads | A second grid: the L0 data is HEALPix, so every tile needs a resample. Area ratio about 1.4 after the warp |
| HEALPix nested | **The same grid as the sim.** Nested index is a quadtree address already (parent = index >> 2). Equal area cells. 12 roots, all faces equal | The map has a derivative kink along \|z\| = 2/3 inside the polar faces; 8 base vertices have only 3 neighbour faces |
| Icosahedral | Most uniform | Triangular tiles; textures and quadtree addressing are harder; again a second grid |

**Recommendation: HEALPix nested.** Westerteiger, Gerndt and Hamann (2012), *Spherical Terrain Rendering using the
hierarchical HEALPix grid* (OASIcs 27, open access; listed in `applications/PlanetGen/doc_search_results.md` #4)
did this: 12-root quadtree LOD, a spherical error metric, and seam handling. The kink is less bad than it looks:

- Each vertex is `dir(x, y, face) * (R + h)`, and `dir` is always on the sphere. So the kink changes the **density** of
  vertices, not the shape of the surface. The surface stays smooth.
- Compute normals from heights in sphere space (finite differences of displaced positions), not from the face
  parametrization. Then the kink does not crease the shading.
- Texture lookups that interpolate in face space across the kink can swim (Fernique 2015, HiPS). Our tiles are
  sampled at vertices that lie on the same grid, so we avoid most of that. If it shows, subdivide patches that cross
  \|z\| = 2/3 once more.

Data at a vertex in face coordinates (x, y in [0,1], face f) maps to (z, phi) with the closed form in Calabretta and
Roukema (2007), so the mesh shader needs no tables.

## 4. S3 to S5: LOD, meshlets and cracks

- **Patch:** one quadtree node, a grid of 32 x 32 quads, drawn as 16 meshlets of 8 x 8 quads. 8 x 8 quads = 81
  vertices and 128 triangles, a little above the usual 64 / 126 limit; 7 x 7 quads (64 vertices, 98 triangles) fits
  every vendor's preferred size. Pick after a measure on her GPU.
- **Selection (CPU first):** split a node when its projected error is above a pixel threshold. Error = the node's
  height range plus its curvature sag, divided by distance, times the projection scale. Keep the neighbour level
  difference at most 1 (a restricted quadtree), so S5 stays simple.
- **Task shader:** per patch, cull by frustum, by the horizon (a sphere of radius R - max depth occludes), and by a
  normal cone. Emit the meshlets that pass.
- **Mesh shader:** each thread makes one vertex from (patch, x, y): face coordinates -> direction -> height from the
  tile -> position relative to the patch origin. No vertex or index buffers. Loom already draws with
  `DrawMeshTasks` and `DrawMeshTasksIndirectCount` (`LoomMeshTest`).
- **Cracks:** each patch gets a 4-bit mask of coarser neighbours. Edge vertices on that side snap to every second
  vertex. A geomorph (blend heights toward the coarser level near the split distance) removes popping; add it in
  the second pass.
- **Later (GPU-driven):** concurrent binary trees over the 12 HEALPix faces (Benyoub and Dupuy 2024, #3 in the same
  list) move selection to the GPU and remove the CPU quadtree. Do this when the CPU tree costs real time, not first.

## 5. S6 and S7: heights and tiles

- **Level 0 source:** an L0 raw frame (order 7 or 8, 50 km or 25 km cells). Bicubic sample in face space. This alone
  gives the "does the continent look right" view.
- **Detail:** procedural noise added below the L0 resolution, with amplitude by terrain class (craton, orogen, shelf,
  rift). NoiseGraph already runs on the GPU. Each tile is made once on the GPU when its node first appears, and is
  kept in the cache.
- **Cache:** a fixed texture array (for example 2048 layers of 66 x 66, with a one-texel apron for normals and
  bicubic sampling), a page table from node index to layer, least-recently-used eviction. Tiles are made in a budget
  per frame (for example 16), and a node draws with its parent's tile until its own is ready.
- **The author owns streaming, bindless and BDA design.** This plan only says what the terrain needs from them: a
  tile pool, a page table, and a way to make tiles on the GPU in the frame. She designs the mechanism.

## 6. S8 and S9: camera and collision

Space Engine-style behaviour, in concrete rules:

- **State:** position in double (body frame), orientation as a quaternion, velocity. Integrate in double.
- **Speed from altitude:** the target speed is `k * (altitude above terrain)`, clamped. At 100 m you move at tens of
  m/s; at 10 000 km, thousands of km/s. Input sets the target, a critically damped spring follows it. So control feels
  the same at every scale.
- **Local frame join:** the up vector blends from "free" (no preferred up, roll allowed) to the local vertical as
  altitude falls: `w = smoothstep(h_free, h_ground, altitude)`, for example h_free = 0.5 R, h_ground = 0.02 R. The
  orientation slerps toward the up-aligned orientation by `w` each frame, so the horizon levels by itself as you
  come down, and there is no jump. A key toggles "keep horizon level" off.
- **Reference body:** the camera stores its position relative to the body with the strongest pull (a sphere of
  influence test). On a switch, convert the position and velocity once in double, so nothing moves on screen.
- **Collision:** sample the height under the camera from the same height function (CPU copy of the L0 field + the
  same noise in C++, or a one-frame-late GPU readback of the tile under the camera). Keep `altitude >= h_terrain +
  buffer` (buffer 2 m, or the near-plane distance, whichever is larger) with a soft spring, not a hard stop. Also
  clamp the step: a step that would cross the terrain stops at the buffer.

## 7. Milestones

| Step | Result | Proves |
|---|---|---|
| T0 | New app (or PlanetGen mode): one L0 frame on a fixed order-4 HEALPix mesh, the fly camera, reverse-Z | precision rules, camera feel, "is it a planet" |
| T1 | CPU quadtree LOD + mesh-shader patches + crack masks | the meshlet pipeline, frame time |
| T2 | Collision and altitude-scaled speed, local frame blend | ground flight |
| T3 | Procedural detail tiles + tile cache | close-up detail |
| T4 | Geomorph, horizon culling, normal-cone culling | no popping, cost |
| T5 | Erosion tiles from E0/E1 | real valleys near the camera |
| T6 | CBT on the GPU | removes the CPU LOD cost |
| T7 | Several bodies, frame tree, floating origin | solar-system scale |

## 8. Decisions (grilling, 2026-12-10)

The author answered these. They override the text above where the two differ.

| # | Decision |
|---|---|
| D1 | A new application, `applications/PlanetView`, reads PlanetGen captures. It has a tight scope: planet data goes in, render output comes out. The data source changes as the content compiler grows; the renderer does not. |
| D2 | Heightfield only, **as a prototype**. Do not build it in deeply: no system outside the height source and the tile format may assume one height per point. |
| D3 | **Surface shape interface.** A body = a set of root quads + a map (root, u, v) -> base position + an "up" field. Sphere: 12 HEALPix roots, up = radial out. Later: spun cylinders (O'Neill habitats in asteroids) and ringworlds, with u periodic and up = toward the axis. LOD, tiles, camera vertical and collision use only this interface. Only the sphere is built now. Non-round asteroids (an arbitrary base mesh, as in the CBT paper) stay a sightline. |
| D4 | Range: double frame per body; int64 positions between bodies at T7. |
| D5 | Authoring/runtime split: runtime detail is made on the GPU from source data + seeded procedural layers, cached, never stored. Slow layers (erosion) are baked by the content compiler later. One cache for both. Tile key = (body, layer, layer version, seed, frame id, node). |
| D6 | Boot arguments `--capture=<dir>` and `--time-my=<t>` (nearest frame in `raw_frames.json`, printed; a bad time fails with the list). The height source sits behind an interface keyed by (body, frame id), so scrubbing and a live sim link plug in later. |
| D7 | Mesh shaders required on Vulkan. The patch vertex function is one Slang function with nothing mesh-specific in it. The WebGPU path (compute writes patch vertices, then an indirect classic draw) is deferred until Loom draws on WebGPU; define its data and invocation now. Loom paths conform on outputs. |
| D8 | T0 shows a plain sea-level sphere and a vertical exaggeration knob (default 1). Ocean joins soon: near field OceanFft (it already applies the curvature drop) in a camera-centred tangent frame; far field an analytic sphere; the terrain gives bathymetry and coast distance as a texture. The interface is settled with the OceanFft agent when the author starts that conversation. |
| D9 | The terrain is a geometry producer in the shared GBuffer contract. Core passes (GBuffer, depth prepass, Hillaire atmosphere, TAA) are moving into core modules soon. Until then, render code waits: first work is infrastructure only. |
| D10 | Camera through InputSystem with record and replay. **Two camera modes, swapped with a hotkey (2026-12-10):** the arcball (`modules/Camera`, `ArcballCamera` and `ArcballController`, from OceanFft; the author likes its feel and wants the fly camera to have the same flavour) for inspection around a point, and the Space Engine-style fly camera (WASD, mouse look, Q/E roll, wheel = speed multiplier, "level horizon"). The swap keeps the view: the arcball pivots on the point under the screen centre. Recorded flights are repeatable tests. |
| D11 | Collision height by GPU readback, one frame late. One height function. |
| D12 | Meshlet size (7 x 7 or 8 x 8 quads): measure at T1. Tile pool and page table: the author designs the streaming and bindless parts. |

## 9. First work: infrastructure only (before the core passes move)

| Step | Result | Test |
|---|---|---|
| I1 | `PlanetView` skeleton: boot, `--capture`, `--time-my`, frame pick | unit test on a fake `raw_frames.json` |
| I2 | C++ HEALPix math: nested index, (face, x, y) <-> direction (Calabretta and Roukema closed form), neighbours, parent and child | against healpy / astropy-healpix tables, every order 0 to 10 |
| I3 | Surface shape interface + the sphere implementation | round trip (root, u, v) -> position -> (root, u, v); up field |
| I4 | Capture import: raw frame -> body height field (thickness -> elevation with the sim's isostasy and sea level) | against the PlanetGen numbers for the same frame |
| I5 | The same HEALPix math in Slang, shared by mesh and compute | GPU vs C++ on random points |

**Progress (2026-12-10):**
- I1 to I4 are done. Code: `modules/PlanetGeo` (`planet_geo`, namespace `geo`), `applications/PlanetView`.
  `foundation/include/math/MathDouble.hpp` adds `Double3`. Tests: `planet_geo_tests` (9) and `planet_view_tests` (6).
  The READMEs have the details.
- PlanetContinuumSphere now writes its elevation law into `raw_frames.json`.
- I5 is done (2026-12-10): `assets/shaders/common/Geo/ddHealpix.slang` and `PlanetGeoGpuTest`. P1 is closed, see below.

**P1, GPU precision (closed 2026-12-10).** The author picked (c) with (a). The measurement then ruled out (a): a 4 x 4 bicubic grid has 266 m of error in a 39 km patch near the kink and kilometres in coarse patches. (b), the exact map as a difference from the patch reference, is exact at every level (5e-7 to 8e-7 of the patch width on the GPU), so it is the one path. The options as first written: float positions on the GPU are 0.5 m steps at Earth radius. So the mesh shader must not
compute an absolute direction and then subtract the patch origin. Options:
- (a) The CPU computes, in double, a few control points per patch, relative to the camera. The mesh shader interpolates
  the map inside the patch (bicubic). The error is small for small patches.
- (b) The mesh shader evaluates the map relative to the patch centre: the HEALPix map in float, but as a difference
  from the centre's face coordinates, with the centre position from the CPU.
- (c) Absolute float only for coarse patches, where 0.5 m is far below a pixel; (a) or (b) for near patches.

Recommendation: (c) with (a) for near patches. It is the usual answer (Proland, Outerra). The control points also
carry the kink at |z| = 2/3 exactly, because the CPU evaluates the real map.

## 10. Roadmap and estimates (2026-12-10)

A "session" is one Opus working session of the size of 2026-12-10. Estimates are rough; risks are named.

| Step | Result | Sessions | Needs from the author / others |
|---|---|---|---|
| I1-I5 | Infrastructure (done, staged) | - | review |
| T0 | Window, Loom graph on SceneDeferred + Atmosphere + Postprocess; fixed-level patch grid by mesh shader; L0 heights on the GPU (bilinear HEALPix sampling in Slang); sea sphere; arcball + first fly camera; reverse-Z | 2-3 | SceneDeferred must accept an outside geometry producer (check first; may need a small API change, hers to approve) |
| T1 | CPU quadtree LOD, crack masks, frustum + horizon culling | 2 | meshlet size measured here |
| T2 | Fly camera feel (speed from altitude, local-frame blend, hotkey swap), collision by readback, recorded-flight test | 1-2 | none |
| T3 | Procedural detail tiles (NoiseGraph) + a fixed tile pool | 2-3 | tile pool / page table: a simple fixed pool first; the real design is hers (streaming, bindless) |
| T3b | Ocean on the planet (near-field OceanFft, far sphere, bathymetry texture) | 1-2 | the OceanFft agent conversation |
| T4 | Geomorph, normal-cone culling, GPU timings | 1-2 | none |
| T5 | Erosion tiles | 2 after E0/E1 | GPU erosion plan decisions (`planetgen-gpu-erosion-plan.md`), E0/E1 itself 3-5 |
| T6 | CBT on the GPU | 3-4 | none |
| T7 | Several bodies, frame tree, floating origin | 2-3 | none |

Milestones: **first look at a planet in 3D** = T0 (2-3 sessions). **Fly to the ground with detail** = T0-T3
(7-10 sessions). **Ocean world** = + T3b. Largest risks: the SceneDeferred integration (T0), and tile memory without
the streaming design (T3).

## 11. Shared deferred scene (decisions G1-G8, grilling 2026-12-11, three rounds)

Why: on 2026-12-11 SceneDeferred was still the ocean pass under a new path (an ocean GBuffer of three RGBA16F targets,
a fake seabed image, one ocean lighting pass). D9 needs a material-neutral contract. Terrain, scatter, trees, clouds
and weather will all use it, so the author chose to generalize it now, before T0.

| # | Decision |
|---|---|
| G1 | The GBuffer is for opaque surfaces only. Water is a layer after opaque lighting. Clouds and weather are volumetric passes after water. `SeabedColor` and `SeabedDepth` go away. **Water writes depth** (depth test against the opaque depth, then write), **writes RT3 motion**, and sets the RT4 reactive flag where needed, so that the volumetrics, the aerial perspective and TAA see the water surface and not the seabed. Refraction and SSR read the opaque depth copy (G6). |
| G2 | Layout, 17 bytes per pixel of colour targets plus 4 for depth. **D32** reverse-Z. **RT0 `RGB10A2_UNORM`**: base colour in the ColorPipe scene working primaries, stored as `sqrt(colour)`. RT0.a holds lighting flags only, never data that tile classification or TAA needs. **RT1 `R32_UINT`**: octahedral normal, packSnorm2x16 (no blend; decals are compute or a class). **RT2 `RGBA8_UNORM`**: perceptual roughness, metalness, Custom0, Custom1. **RT3 `RG16Float`**: 2D motion. **RT4 `R8_UINT`**: class and flags (G7). |
| G3 | Emissive and baked indirect light go into **`SceneEmissive`** (RGBA16F), a raster attachment of the GBuffer pass that is cleared first (see G8 for why it is not scene colour). Cost: about 8 more bytes per opaque pixel. Watch it on WebGPU. A producer with no emission sets the colour write mask of that attachment to 0. Opaque overdraw writes 6 targets with no depth prepass: a **depth prepass (ZPP) is the next step** as soon as a producer beyond terrain and ocean exists. |
| G4 | Shading classes by tile classification, one indirect dispatch per class, no uber shader. **Tile size 8x8** (one wave64 or two wave32), because foliage, scatter, grass and clouds make class mixes denser than 16x16 handles well. Light lists are culled separately (clustered), not per classification tile. The size is a compile-time constant in the G7 header. |
| G5 | SceneDeferred declares the GBuffer images, the clears and two anchors, `GBufferOpen` and `OpaqueLit`. Each producer declares its own raster passes between them. Producers do not know each other. Later: WebGPU has no subpasses, so the Loom WebGPU backend must coalesce passes for tile-based GPUs. That is Loom backend work, not part of this port. |
| G6 | TAA: no Z velocity. History depth is the **full-resolution** previous depth after water (half-resolution Hi-Z makes halos at silhouettes). The test: compare `prevDepth(prevUV)` with the depth of `prevViewProj * currentWorldPos`, not the raw current depth. Also 3x3 closest-depth velocity dilation, YCoCg variance clipping, and the reactive flag (a 0-1 scalar can go in an RT2 custom channel later). Fast dynamic objects can still shimmer with no Z velocity. Accepted for now, because the scene has little dynamic geometry. The opaque depth copy (Hi-Z mip0, full resolution, made before water) is both the refraction source and the start of the Hi-Z chain. |
| G7 | RT4 = 5 bits class + 3 flags (reactive, receives decals, spare), in one shared Slang and C++ header. **Class 0 = sky, the cleared value**: classification skips it, and class != 0 means foreground. 31 classes are usable. |
| G8 | Lighting is compute, with LDS kept. WebGPU core allows read-write storage only on r32 formats, and `rgb10a2unorm` is never storage. So the lighting pass **samples** the GBuffer and `SceneEmissive`, and writes `SceneColor` (RGBA16F) as **write-only** storage. Write-only `rgba16float` is in WebGPU core. That is the same bandwidth as a read-modify-write, and one path for every backend. The water layer copies the lit colour it refracts once, at a resolution knob: half by default, full on desktop (sharper submerged shorelines). |

**RT0 sqrt encoding (G2).** 10-bit linear has about 20 codes below linear 0.02. sqrt has about 145 (sqrt(0.02) x 1023).
8-bit sRGB has about 39. At white, a sqrt step is 2/1023, about 0.2% in linear, so the error is about 0.1%. Decode is one
multiply. The author checks the darks on her OLED.

**Class range (G7).** A class is a lighting code path, not a material. The likely set: standard PBR, foliage,
subsurface (snow, ice, skin), clearcoat, cloth, hair, unlit, perhaps eye and impostor: 8 to 12. 31 is enough. Keep
quality tiers and feature toggles as flags or specialization constants, not classes.

### Port plan (Q5)

The work happens in this session, with no message to the OceanFft agent.

1. Add the shared GBuffer, `SceneEmissive`, the G7 header, the anchors, classification and the opaque lighting pass
   (standard PBR class) to SceneDeferred, next to the old code.
2. Move the ocean onto the water-layer path: depth and motion writes, the opaque depth copy, the refraction copy. With
   no opaque producer, the water sees the cleared target: the same as deep water today.
3. Delete the ocean GBuffer and the seabed images from SceneDeferred.
4. Prove OceanFft looks the same: `check_engine.py` and `capture_diff` before and after, at a held time. Report any
   difference with numbers.
5. Write the SceneDeferred README (it has none).

Then T0 plugs terrain in as the first opaque producer.

**Status 2026-12-11:** steps 1-5 done (uncommitted). Changes from the plan: no refraction copy (the water layer
samples SceneColor directly and writes its own target), RT4 is R8Unorm until Lodestone has R8Uint (request D2),
Hi-Z removed (it was a dead write). msvc proof: byte-identical HDR. clang-cl blocked on a Lodestone cook bug.

## 12. T0 design (2026-12-11, Opus; the author said "start T0 with height and slope colour")

T0 shows one L0 frame as a lit planet with an atmosphere. No LOD, no culling, no detail. The choices below are mine;
the author can change any of them.

| # | Choice | Why |
|---|---|---|
| T0-1 | **Render frame = the local tangent frame at sea level below the camera** (+Y up, planet centre at (0, -R, 0)). The CPU keeps the camera in double in the planet frame, and makes the rotation planet -> view frame each frame. | The Hillaire atmosphere and SceneDeferred take altitude = y and up = +Y. With this frame they need no change. Near the camera all numbers are small (S1). |
| T0-2 | **Patches:** the 3072 HEALPix order-4 pixels, each 16 x 16 quads, drawn as 4 meshlets of 8 x 8 quads (81 vertices, 128 triangles). One `DrawMeshTasks(12288, 1, 1)`, no task stage. | At an order-8 capture one vertex lands on each data cell. Culling and LOD are T1. |
| T0-3 | **Precision:** a per-frame buffer holds each patch centre relative to the camera (double on the CPU, then float). A vertex is `centre + R * HealpixFaceOffset(face, centre, delta) + h * dir`, then rotated into the view frame. | S1: the GPU never sees a world position. |
| T0-4 | **Heights:** the CPU re-lays the nested elevation field into a 12-layer R32F texture array (2^order squared per face). The shader samples it bilinear in face space. Face edges clamp, so a seam can show at the 12 face edges; T1 adds an apron. A push constant scales the height (exaggeration, default 1). | Hardware bilinear, no neighbour logic in the shader. |
| T0-5 | **Sea:** heights below 0 draw at 0 with a water colour (D8, the plain sea-level sphere). One draw. | The ocean on the planet is T3b. |
| T0-6 | **Normals:** finite differences of displaced positions (S2), each made with `HealpixFaceOffset`, so the kink at abs(z) = 2/3 does not crease the shading. | |
| T0-7 | **Material (class 1, standard):** base colour from height and slope (lowland green, upland brown, high rock grey, snow on high flat ground, steep slopes go to rock); roughness 0.9, metal 0, AO 1, emissive 0. Water: dark blue, roughness 0.3. | The author asked for height and slope colour. Megascans binning by lithology is later. |
| T0-8 | **Motion:** a per-frame matrix from this frame's view frame to the previous frame's clip space (made in double), and the ocean's Halton-8 jitter. | TAA needs RT3 (G1). |
| T0-9 | **Camera:** an orbit camera in double around the planet centre (latitude, longitude, distance, heading, tilt), with zoom scaled by altitude. Reverse-Z with an infinite far plane; near plane scales with altitude. The fly camera moves to T2. | Arcball (`modules/Camera`) is float and flat (max 20 km). |
| T0-10 | **Graph:** screen, Hillaire atmosphere, GBuffer clear, terrain draw, SceneDeferred lighting (`AfterProducers` = the terrain anchor), TAA and auto exposure, ColorPipe composite. No water layer. | |

Risk: the Hillaire sky view from far outside the atmosphere is untested; T0 shows whether it works from orbit.
