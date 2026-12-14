# PlanetView

The planet viewer. Planet data goes in, render output comes out. Today the data is a PlanetGen continuum capture.
Later the content compiler supplies it, and only the import changes. The plan is in the terrain plan (decisions D1
to D12).

**State: T1 (LOD and culling).** One windowed Loom graph: the Hillaire atmosphere, the SceneDeferred GBuffer with the
terrain as its only producer, the lighting classes, a star cube map, TAA, auto exposure and the ColorPipe composite.
The terrain is a CPU quadtree LOD with crack masks, culled by the horizon on the CPU and by the frustum in a task
stage. The terrain plan section 12 has the T0 design; "Terrain LOD" below has T1.

## Run

```
PlanetView --capture=<capture dir> --time-my=<t> [--sky=<cube.ktx>] [--frames=N] [--screenshot-frame=N] [--validation=off] [--camera=<lat>,<lon>,<distance km>,<heading>,<tilt>] [--gpu-timings] [--overlay=rivers|basins|depressions]
```

- `--capture`: a PlanetContinuumSphere output folder with `raw_frames.json` and `T_frames.f32`
  (PlanetContinuumSphere `--dump-raw-window=A,B`).
- `--time-my`: the simulation time. PlanetView uses the nearest raw frame (the earlier one on a tie) and prints which
  one. A time outside the capture fails, and the message lists the frame times.
- `--sky`: the star background, a BC6H cube map that `megapack cube` writes (see "Sky"). Without it, space is black.
- `--frames=N`: exit after N submitted frames. `--screenshot-frame=N`: write frame N to `captures/planetview_<N>.png`.
- `--validation=off`: no Vulkan validation layers.

Controls: left drag moves over the surface, right drag turns and tilts, the wheel zooms. The panel has the height
scale, the sun position, exposure compensation, the sky scale, the star scale, the LOD threshold in pixels, a "show
LOD levels" tint, and the LOD counts of the last frame.

`--camera` sets the start pose in degrees: the target point (latitude to +Z, longitude from +X towards +Y), the
distance from the target to the eye in km, the heading clockwise from north, and the tilt from straight down. With
tilt 0 the distance is the altitude. The panel shows the current pose as a `--camera=` line, so a view found by hand
can be copied into a profile or screenshot command. Without the option the app starts at 18.2, 16.7, 2.5 radii.

## Frame (`src/PlanetGraph.*`, `src/TerrainLoom.*`, `src/PlanetCamera.*`)

- The render frame is the local tangent frame at sea level below the camera (+Y up). The atmosphere and SceneDeferred
  work in it unchanged. The camera and the patch centres are in double on the CPU; the GPU gets positions relative to
  the view frame origin.
- The terrain is one task and mesh draw (`PlanetTerrain.slang`) into the shared GBuffer: the patches that the LOD
  selects, each as 4 meshlets of 8 x 8 quads. Colour comes from height and slope.
- Above 100 km the eye is outside the atmosphere, and the Hillaire LUTs assume a camera inside it. The app then turns
  off the sky, the aerial perspective and the sky SH ambient.

## Sky (`src/PlanetSky.*`, `PlanetStars.slang`)

A stand-in until the procedural space sky: a cube map made from an HDRI, behind the planet.

- **Cook:** `megapack cube <equirect.exr> <out.ktx>` (the Megascans packer). It resamples the equirect image to six
  faces (4 x 4 supersamples per texel, so stars do not alias), builds a full mip chain (2 x 2 box), encodes BC6H
  unsigned with basis_universal, and writes KTX1 through gli. The face size is a quarter of the source width (16K in,
  4096 faces out: 134 MB). It prints the BC6H error of level 0.
- **Pass:** `Planet.Stars` runs after the SceneDeferred lighting and before TAA. It adds the cube to the sky-class
  pixels of the scene color. The cube is fixed in the planet frame. Inside the atmosphere the stars get the
  transmittance to space. The mip level matches one pixel's angle at the screen centre.
- **Loom:** the cube is an imported image with its own cube view. Loom lets an imported cube through, and still
  refuses a declared one.
- **Exposure:** the stars fill most of the screen. Auto exposure clamps space to `k_MinLogLum` (-3), so the planet
  sets the exposure. At -8 the average follows the star field: the stars stay as bright and the planet overexposes.
  The star scale (default 0.05) sets how bright the stars are against that exposure.
- **Check (2026-12-12):** NightSkyHDRI013 at 16K: BC6H level 0 RMS log2 error 0.015; 0.84% of bright texels
  (luminance above 0.1) are more than 10% off, at star edges. The source has no one-pixel spikes (no pixel above the
  99.9th percentile is 4 times its neighbours), so no pre-filter is used.
## Capture import (`src/CaptureImport.*`)

- `raw_frames.json`: the HEALPix order, the cell count, one entry per frame (time, sea level), and the elevation law.
- `T_frames.f32`: crustal thickness T in km, one float per nested cell, frames in the order of the index.
- Elevation in metres above the frame's sea level: land (T > `land_eps_km`) stands at
  `(T - t0_km) * elev_per_t`, the rest at `ocean_floor_km`, minus `sea_level_km`. This is the same law as the
  PlanetGen atlas and `continuum_slice.py`.
- PlanetContinuumSphere writes the law into `raw_frames.json` from 2026-12-10. Older captures have no law block;
  PlanetView then uses `k_ContinuumV1ElevationLaw` (T0 36 km, densities 2800 and 3300 kg/m^3, ocean floor -4 km,
  land above 0.5 km of T) and prints a note.

**Check:** on `s6_o8_500my_raw76_86` at 81 My (frame 4, 80.93 My), the import gives -4878.8 to 2030.2 m, mean
-2667.12 m, 17.99% land; numpy with the slice law gives the same numbers.

- **Ocean bathymetry (captures from 2026-12-12 on).** When `raw_frames.json` names `ocean_elev_file` (with
  `ocean_blend_km`), the import reads that file too: one absolute ocean elevation per cell and frame (km), with age
  subsidence and trenches, defined where T is at most the blend thickness. The elevation is then a smoothstep blend:
  `u = clamp(T / blend, 0, 1)`, `s = u * u * (3 - 2u)`, `airy = (T - t0) * elev_per_t`,
  `seamount = ocean + T * elev_per_t`, `elevation = lerp(seamount, airy, s)`, minus the sea level. At T = 0 it is the
  bathymetry; at T at or above the blend it is Airy isostasy; value and slope are continuous. Captures without the file
  keep the flat `ocean_floor_km`. The sea is still drawn as a sphere at sea level; the depth shows in the water colour
  (shelf, ridge and trench tones over 0 to 8 km).
- **Elastic flexure (captures from 2026-12-12 on, `--flexure-te` > 0).** When `raw_frames.json` names
  `flexure_offset_file` (with `flexure_te_km` and `flexure_gain`), the import adds that file's offset (km per cell
  and frame, gain already applied) to the elevation above. A capture run with Te 0 writes the file with zeros. Te and
  gain are read for display only.

## Drainage classification (`src/Drainage.*`; erosion plan E0.5)

After the import, `ClassifyDrainage` finds where water goes on the whole planet, on the HEALPix cells of the height
field. It changes no height. Ocean cells are the cells below sea level (an enclosed basin below sea level counts as
ocean).

- **Priority-flood** (Barnes, Lehman and Mulla 2014) from the coastal land cells: each land cell gets a filled level,
  the lowest height that water must rise to on a path to the ocean. Equal levels pop first in, first out, so flow
  crosses a flat toward its outlet. The pop order is a topological order: a cell's receiver always pops before it.
- **Receiver:** steepest descent on the filled surface (diagonal neighbours count sqrt(2) further); on a flat,
  a filled depression included, the flood parent. Both go to a cell that popped earlier, so no path has a cycle.
- **Drainage area:** each cell gives its total to its receiver, in reverse pop order. The HEALPix cells have equal
  area. **Outlet:** the last land cell on the path, which labels the basin.
- **Closed depressions:** the cells with a filled level above their elevation, joined by neighbours at the same
  level. Each records its spill level, spill cell (the first cell on the path out), cell count and depth. They are
  recorded, not filled: precipitation later decides which become lakes, terminal basins or breached channels.
- **No ocean:** the planet drains to its lowest cell.

The program prints one line: the cost (about 30 ms at order 7 on the CPU), the outlets, the five largest basins
and the depressions. Tests: every land cell reaches the ocean, the area at the outlets equals the land area, a
planted pit becomes one depression with the right spill, and a planet with no ocean drains to one cell.

**Overlay** (`--overlay=rivers|basins|depressions`, or the panel): a second face texture, `Planet.Terrain.Drainage`
(RGBA32F, the same apron layout as the heights): log10 of the area, a basin hue from the outlet index, the pond depth,
and log10 of the whole basin's area. Basins smaller than the river threshold (mostly one-cell coastal basins, where a
coastal cell drains straight to the sea) are grey, so only real basins get a hue. Rivers sample it bilinearly above a threshold (`river threshold`, log10 km^2, default 5);
basins and depressions read the cell's texel with no filter, so labels do not blend.

Both face textures go to the graph with their creation futures on the first `Supply`, so the first submit that reads
them waits for the upload's transfer ticket. `ReferenceResource` carries no ticket.

## Terrain LOD (`src/TerrainLod.*`, `src/TerrainLoom.*`, `PlanetTerrain.slang`)

T1 of the terrain plan (section 4). The parts:

- **Nodes.** A node at level L is the HEALPix pixel (face, x, y) at order L, so the 12 faces are the 12 roots and the
  nested index gives the parent, the children and the neighbours (`geo::HealpixNeighbors8`). Each node draws as one
  patch of 16 x 16 quads.
- **Height ranges.** At start, `TerrainLod` builds a min and max pyramid per face from the height field. At the data
  order, a cell's range covers its 3 x 3 texels, because a bilinear sample in the cell mixes them. A node finer than
  the data uses the range of the cell it lies in.
- **Split test.** The error of one quad is the node's drawn height range / 16 plus the sag of a flat quad on the
  sphere (length^2 / 8R). Divide by the distance from the eye to the node's bound sphere, multiply by viewport height
  / (2 tan(fov / 2)), and split when the result is above the "LOD pixels" threshold (default 2). A node that is behind
  the horizon or out of the frustum does not split. The deepest level is the data order - 2 (4 vertices per data
  cell); past that, the bilinear heights give nothing new. T3's detail tiles will move this limit.
- **Horizon.** Drawn heights never go below sea level, so the sea sphere is the occluder. A node is hidden when the
  angle from the eye to its centre is more than S = E + P + A: E the eye's horizon angle, P the horizon angle of the
  node's highest point, A the node's angular radius. The test uses only cosines and sines: cos E = R / d,
  cos P = R / (R + h), sin A = bound radius / R, then cos S and sin S from the angle-sum formulas. sin S < 0 means
  S > pi, and nothing hides the node; otherwise it is hidden when cos(angle) < cos S. It runs on the CPU in double.
  The first version used acos, which in float has about 3e-4 rad of resolution near 1, the size of the horizon angle
  near the ground.
- **Restricted tree.** The tree is restricted when the edge neighbours of every split node exist, that is when each
  neighbour's parent is split. The balance pass walks the split nodes from the finest level up. Where a neighbour's
  parent is not split, it splits it (and any ancestor that is not split yet); that node is one level up, so the loop
  checks it when it gets there. One pass, and only split nodes are visited. Then leaves that share an edge differ by
  at most one level. (The first version re-tested every leaf until nothing changed, and split more than it had to.)
- **Batches of 4 (SIMD).** The split test and the leaf bounds run on 4 nodes at once in `math::DoubleVector3x4` (AVX2
  on this build). The children of one node arrive together, so a batch is mostly 4 siblings. The 9 sample directions
  per node come from `geo::HealpixFaceToDirection4`, the frustum test is `math::DoubleFrustumSoA` with 5 planes, and
  the patch records go out through `StoreRelativeFloat4` (subtract in double, round once).
- **Bookkeeping.** The split nodes are in `LodNodeSet`, an open-addressing set with linear probing and Fibonacci
  hashing, kept at or below half full; `Clear` keeps its memory, so a selection allocates nothing once it has grown.
  Nodes carry their nested index down the tree (child k = 4 x parent + k), so no leaf re-derives it.
- **Cracks.** Each drawn patch gets 4 bits: the -x, +x, -y and +y neighbours that are one level coarser (the neighbour
  exists only when its parent was split). On such an edge, the mesh stage moves each odd vertex to the midpoint of the
  two even vertices beside it, which are also vertices of the coarser patch. Normals are averaged the same way.
- **Task stage.** The CPU uploads one record per drawn patch: the centre and the bound sphere relative to the view
  frame origin (double, then float), and the node with its crack bits. `PlanetTerrainTS` takes 32 patches per group,
  keeps those whose bound sphere touches the 5 frustum planes (no far plane), and launches 4 meshlets each. The draw
  launches a fixed 512 groups (16384 patches, `k_TerrainMaxPatches`); a group past the patch count launches nothing.
  If a selection has more patches, the rest are cut and the panel says so.
- **Face-edge apron.** Each face layer of the height texture is (side + 2) texels square: the face pixels, and a
  one-texel border copied from the neighbouring faces through `HealpixNeighbors8`. At the 8 face corners where only 3
  faces meet, the diagonal does not exist, and the corner texel is the mean of the two edge neighbours. The shader maps
  face coordinates into the texels inside the border, so at a face edge the bilinear weights take half from each face:
  both faces get the same height there, and the mesh has no step. The normal's central differences step one cell into
  the border, and the face map continues past the edge. Before the apron, each face clamped its own texture, and the
  shading broke along a straight line at every face edge.
- **GPU cost (`--gpu-timings`, 2026-12-12, RTX, 1600 x 900, s41 ribbon o7, 2 px, mean of about 535 frames).** The
  terrain task and mesh draw: 0.031 ms from orbit (2.5 radii), 0.061 ms at the tilted 666 km view (33 patches). The
  whole frame: 0.145 ms and 0.187 ms. `--gpu-timings` prints each pass's mean after a 60-frame warm-up; it reads
  Loom's pass timestamps.
- **Meshlet size (D12): not measured yet.** At these patch counts (tens of patches) the terrain draw is under 0.1 ms,
  and a 7 x 7 against 8 x 8 difference would be noise. Measure it when a view draws thousands of patches (o9 and up,
  or T3 amplification).
- **Not yet.** There is no geomorph, so a split pops (T4). Normal-cone culling is T4. The selection runs every frame on
  the main thread; its cost is on the panel only as counts, not as time.
- **CPU cost (uProf, RelWithDebInfo, 600 km tilted view, height scale 1, 2 px).** The first version: 0.148 ms per frame
  in `TerrainLod::Select`, 0.162 ms for the whole terrain update; most of it was neighbour and hash-set bookkeeping,
  not math. After the balance rework and the 4-wide batches: 0.024 ms and 0.036 ms (63 leaves, 8 balance splits). The
  watch groups `planetview.terrain_lod`, `planetview.terrain_update` and `planetgeo.healpix` follow it
  (`scripts/profiler`).

## Tests

`planet_view_tests`: option parsing, frame pick (nearest, tie, outside), the law block and its fallback, the import
against hand values, and a frame file of the wrong size. The optional flags (`--frames`, `--validation`,
`--screenshot-frame`, `--sky`) and their errors. `TerrainLod`: the leaves tile the sphere exactly (the area sums to 12
faces), edge neighbours differ by at most one level and the crack bits name the coarser neighbour, a near eye
reaches the deepest level, a far eye stays at level 1 or less, the horizon hides the far side, and an off-screen
region does not split.
