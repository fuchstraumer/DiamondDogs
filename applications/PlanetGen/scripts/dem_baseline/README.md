# DEM Baseline Scripts

These scripts download Copernicus DEM tiles, resample them to PlanetErosionPatch grids, render hypsometric-tinted images, and compute topographic and drainage metrics.

## Scripts

- `fetch_dem.py`: Downloads public Copernicus GLO-90 (default) or GLO-30 GeoTIFF tiles from AWS Open Data S3. No credentials are required. Mosaics the tiles onto a local WGS84 metric tangent plane centered on `--lat` and `--lon`, applies anti-aliased resampling, and writes:
  - `level_0/height_m.npy` (`128x128` at `1000 m/px`, `128 km`)
  - `level_1/height_m.npy` (`512x512` at `250 m/px`, `128 km`)
  - `level_2/height_m.npy` (`512x512` at `125 m/px`, `64 km`)
  - `meta.json`
- `tint_dem.py`: Renders hypsometric-tinted PNGs with the PlanetGen tint colormap, `1..99.5` percentile stretch, and soft slope shading `clip(1 - 0.35 * |grad|, 0.55, 1)`.
- `regions.json`: Catalog of 18 diverse real-Earth DEM regions grouped by tectonic and climatic setting (active glaciated orogens, active non-glaciated/semi-arid orogens, old/passive folded belts, granitic/fault-block/uplifted plateaus, volcanic & extensional, and coastal fjord & passive lowland).
- `fetch_catalog.py`: Reads `regions.json`, reuses cached Copernicus GLO-90 tiles and previously fetched regions, downloads any missing regions via `fetch_dem.fetch_region`, verifies all `level_{0,1,2}/height_m.npy` grids (finite, expected shapes, non-ocean relief), and renders L1 and L2 contact sheets.
- `measure_dem.py`: Computes elevation percentiles, relief, hypsometric integral and 11-point hypsometric curve, slope percentiles plus 1-degree `slope_mode_deg` / `slope_gt_35_frac` / `slope_gt_40_frac`, Laplacian curvature stats, band-passed RMS relief (`250-500 m`, `1-4 km`, `4-16 km`, `16-64 km`), 2D radially-averaged height power spectrum (24 log-spaced bins, `psd_beta`, `spectral_peak_wl_km`), and D8 drainage metrics:
  - Chi & slope-area analysis (`--theta-ref`, default `0.45`, `A_0 = 1e6 m^2`): `ksn_m_09`, `chi_r2`, `flint_concavity_theta`, `flint_ksn`.
  - 8-direction flow-direction histogram (`E, NE, N, NW, W, SW, S, SE`), `cardinal_frac`, `diagonal_frac`, `anisotropy_max_over_min`.
  - Hack's law (`hack_exponent`, `hack_coeff`) and 16-bin normalized drainage width function (`width_function_16`).
  - `area_exceedance_tau`, drainage density, valley spacing, and Strahler order.
  Works on both real DEMs and PlanetErosionPatch `height_m.npy` files.
- `test_measure_dem.py`: Analytic pass/fail unit tests (tilted plane, radial cone, steady-state `z = ksn * chi` channel profile, 4 km sine ridges PSD peak, Markdown table check) plus planted-bug self-checks.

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
  --json-out build\planetgen_captures\2026-12-20\dem_baselines\catalog_metrics.json `
  --md-out build\planetgen_captures\2026-12-20\dem_baselines\catalog_metrics.md `
  build\planetgen_captures\2026-12-20\dem_baselines\nz_southern_alps `
  build\planetgen_captures\2026-12-20\dem_baselines\north_cascades
```

Fetch the full 18-region catalog:

```powershell
py -3.13 applications\PlanetGen\scripts\dem_baseline\fetch_catalog.py
```

Run analytic unit tests for `measure_dem.py`:

```powershell
py -3.13 applications\PlanetGen\scripts\dem_baseline\test_measure_dem.py
```
