# PlanetView

The planet viewer. Planet data goes in, render output comes out. Today the data is a PlanetGen continuum capture.
Later the content compiler supplies it, and only the import changes. The plan is in the terrain plan (decisions D1
to D12).

**State: T0.** One windowed Loom graph: the Hillaire atmosphere, the SceneDeferred GBuffer with the terrain as its
only producer, the lighting classes, a star cube map, TAA, auto exposure and the ColorPipe composite. The terrain plan
section 12 has the T0 design.

## Run

```
PlanetView --capture=<capture dir> --time-my=<t> [--sky=<cube.ktx>] [--frames=N] [--screenshot-frame=N] [--validation=off]
```

- `--capture`: a PlanetContinuumSphere output folder with `raw_frames.json` and `T_frames.f32`
  (PlanetContinuumSphere `--dump-raw-window=A,B`).
- `--time-my`: the simulation time. PlanetView uses the nearest raw frame (the earlier one on a tie) and prints which
  one. A time outside the capture fails, and the message lists the frame times.
- `--sky`: the star background, a BC6H cube map that `megapack cube` writes (see "Sky"). Without it, space is black.
- `--frames=N`: exit after N submitted frames. `--screenshot-frame=N`: write frame N to `captures/planetview_<N>.png`.
- `--validation=off`: no Vulkan validation layers.

Controls: left drag moves over the surface, right drag turns and tilts, the wheel zooms. The panel has the height
scale, the sun position, exposure compensation, the sky scale and the star scale.

## Frame (`src/PlanetGraph.*`, `src/TerrainLoom.*`, `src/PlanetCamera.*`)

- The render frame is the local tangent frame at sea level below the camera (+Y up). The atmosphere and SceneDeferred
  work in it unchanged. The camera and the patch centres are in double on the CPU; the GPU gets positions relative to
  the view frame origin.
- The terrain is one mesh draw (`PlanetTerrain.slang`, no task stage) into the shared GBuffer: every HEALPix pixel of
  order 4 as 4 meshlets of 8 x 8 quads. Colour comes from height and slope.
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

## Tests

`planet_view_tests`: option parsing, frame pick (nearest, tie, outside), the law block and its fallback, the import
against hand values, and a frame file of the wrong size.
