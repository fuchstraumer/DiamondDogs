# DEM Baseline Scripts

These scripts download Copernicus DEM tiles, resample them to PlanetErosionPatch grids, render hypsometric-tinted images, and compute topographic and drainage metrics.

## Scripts

- `fetch_dem.py`: Downloads public Copernicus GLO-90 (default) or GLO-30 GeoTIFF tiles from AWS Open Data S3. No credentials are required. Mosaics the tiles onto a local WGS84 metric tangent plane centered on `--lat` and `--lon`, applies anti-aliased resampling, and writes:
  - `level_0/height_m.npy` (`128x128` at `1000 m/px`, `128 km`)
  - `level_1/height_m.npy` (`512x512` at `250 m/px`, `128 km`)
  - `level_2/height_m.npy` (`512x512` at `125 m/px`, `64 km`)
  - `meta.json`
- `tint_dem.py`: Renders hypsometric-tinted PNGs with the PlanetGen tint colormap, `1..99.5` percentile stretch, and soft slope shading `clip(1 - 0.35 * |grad|, 0.55, 1)`.
- `measure_dem.py`: Computes elevation percentiles, relief, hypsometric integral, slope percentiles, Laplacian curvature stats, band-passed RMS relief (`250-500 m`, `1-4 km`, `4-16 km`, `16-64 km`), and D8 drainage hierarchy stats (`theta`, `tau`, drainage density, valley spacing, Strahler order). Works on both real DEMs and PlanetErosionPatch `height_m.npy` files.

## Dependencies

Use Python 3.13 with `numpy`, `scipy`, `pillow`, `matplotlib`, `tifffile`, `imagecodecs`, and `fastscapelib`.

## Examples

Fetch a region:

```powershell
py -3.13 applications\PlanetGen\scripts\dem_baseline\fetch_dem.py `
  --name nz_southern_alps --lat -43.6 --lon 170.1 `
  --out-dir build\planetgen_captures\2026-12-19\dem_baselines
```

Render a contact sheet:

```powershell
py -3.13 applications\PlanetGen\scripts\dem_baseline\tint_dem.py sheet `
  --out build\planetgen_captures\2026-12-19\dem_baselines\dem_baselines_sheet.png `
  build\planetgen_captures\2026-12-19\dem_baselines\nz_southern_alps `
  build\planetgen_captures\2026-12-19\dem_baselines\north_cascades
```

Measure regions:

```powershell
py -3.13 applications\PlanetGen\scripts\dem_baseline\measure_dem.py `
  --json-out build\planetgen_captures\2026-12-19\dem_baselines\baseline_metrics.json `
  --md-out build\planetgen_captures\2026-12-19\dem_baselines\baseline_metrics.md `
  build\planetgen_captures\2026-12-19\dem_baselines\nz_southern_alps `
  build\planetgen_captures\2026-12-19\dem_baselines\north_cascades
```
