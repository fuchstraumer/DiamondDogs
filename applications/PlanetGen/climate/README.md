# planet_climate

Pure-CPU C++23 spherical climate library (`no RHI, no Vulkan`) for PlanetGen.

## Pipeline Overview

- **M1 (`SphereMeshFV`, `SphereSolver`, `Insolation`)**: Nested HEALPix finite-volume mesh with cotangent Laplace-Beltrami operator, AVX2 float32 Galerkin multigrid preconditioned double-precision BiCGStab solver (verifies true relative residual), and exact daily-mean insolation harmonics (`S0`, `S1`, `S2`) including eccentricity and tidal lock.
- **M2 (`AtmosphereWinds`, `OceanCirculation`, `SeasonalEbm`)**:
  - Under-relaxed Picard seasonal harmonic EBM (`k = 0, 1, 2`) with differentiated ice-free ocean (`0.24`), land (`0.30`), and ice (`0.58`) albedos.
  - Frictional-geostrophic monthly surface winds driven by ITCZ-centered zonal pressure template (2500 km longitude smoothing) and thermal lows.
  - Barotropic Stommel ocean circulation with island constants, Ekman transport, and energy-conserving upwelling redistribution.
- **M3 (`MoistureLfpm`)**: 12-month flux-form two-component LFPM (`W_v`, `W_c`) on HEALPix with antisymmetric chord-projected upwind fluxes, symmetric cotangent eddy moisture diffusion (`D_q = 8e5 m^2/s` for vapour, `0.25 * D_q` for cloud water), Arrhenius `beta(T_m)`, bulk ocean evaporation `E(SST_m)`, and land recycling `eps(H, T_m)`. Exports physical `m/yr` fields with no percentile clipping, plus `flood_rain_share`, Walsh-Lawler `seasonality_index`, and Thornthwaite `aridity_index`.
- **M4 (`TileDownscale`, `BiomeCohesion`, `ClimateKinds`)**:
  - Fine-tile downscaling in native tile coordinates (no per-tile wind rotation or scalar normalization seams) supporting both `LfpmNative` (2-component LFPM with Eq. 31 long-range inflow, `epsilon = 0`) and `GeoDsHighPass` (high-passed directional exposure), followed by smooth Gaussian scale-separated rescaling (Eq. 6.1).
  - Post-physics deterministic k-centroid biome cohesion in `(T, log AI)` space with land water-budget preservation and uncompressed micro-facies flags (`ColdCoastFlag`, `PlayaFlag`, `RainAnomalyLog`).
  - `ContentCompiler` kinds: `planet.ClimateSphere` and `planet.ClimateTile`.

## Key CLI Flags (`PlanetClimate`)

- `--run=dir --frame=N` or `--elev-bin=file --ocean-bin=file` or `--scene=aquaplanet|two_island`
- `--out=dir --order=6`
- `--s0=1360 --greenhouse-a=203.3 --water-scale=1.0 --obliquity=23.45 --ecc=0.0 --rot-mult=1.0`
- `--tidal-lock --ice-cold --dry-d`
- `--biome-k=0..5 --biome-gamma=0.0..1.0`
- `--tile-mode=lfpm|geods --tile-center=lat,lon --tile-size-km=768 --tile-grid=256`
