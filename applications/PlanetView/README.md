# PlanetView

The planet viewer. Planet data goes in, render output comes out. Today the data is a PlanetGen continuum capture.
Later the content compiler supplies it, and only the import changes. The plan is in the terrain plan (decisions D1
to D12).

**State: infrastructure only.** No GPU yet. Rendering waits until the shared render passes (GBuffer, depth prepass,
atmosphere, TAA) move into core modules, because the terrain is one geometry producer among them.

## Run

```
PlanetView --capture=<capture dir> --time-my=<t>
```

- `--capture`: a PlanetContinuumSphere output folder with `raw_frames.json` and `T_frames.f32`
  (PlanetContinuumSphere `--dump-raw-window=A,B`).
- `--time-my`: the simulation time. PlanetView uses the nearest raw frame (the earlier one on a tie) and prints which
  one. A time outside the capture fails, and the message lists the frame times.

It prints the frame, then the elevation range, mean and land fraction of the imported height field.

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
