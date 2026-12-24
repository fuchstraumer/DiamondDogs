# planet_climate

Pure-CPU C++23 spherical climate library (`no RHI, no Vulkan`) for PlanetGen.

## Pipeline Overview

- **M1 (`SphereMeshFV`, `SphereSolver`, `Insolation`)**: Nested HEALPix finite-volume mesh with cotangent Laplace-Beltrami operator, AVX2 float32 Galerkin multigrid preconditioned double-precision BiCGStab solver (verifies true relative residual), and exact daily-mean insolation harmonics (`S0`, `S1`, `S2`) including eccentricity and tidal lock.
- **M2 (`AtmosphereWinds`, `OceanCirculation`, `SeasonalEbm`)**:
  - Under-relaxed Picard seasonal harmonic EBM (`k = 0, 1, 2`) with differentiated ice-free ocean (`0.257`), land (`0.30`, `--land-albedo`), and ice (`0.58`) albedos. The ice value follows the color of the star (`--star-temp`): ice is dark in infrared light. See "Heat transport must not add or remove heat".
  - Frictional-geostrophic monthly surface winds driven by ITCZ-centered zonal pressure template (2500 km longitude smoothing) and thermal lows.
  - Barotropic Stommel ocean circulation with island constants, Ekman transport, and energy-conserving upwelling redistribution.
- **M3 (`MoistureLfpm`)**: 12-month flux-form two-component LFPM (`W_v`, `W_c`) on HEALPix with antisymmetric chord-projected upwind fluxes, symmetric cotangent eddy moisture diffusion (`D_q = 8e5 m^2/s` for vapour, `0.25 * D_q` for cloud water), Arrhenius `beta(T_m)`, bulk ocean evaporation `E(SST_m)`, and land recycling `eps(H, T_m)`. Exports physical `m/yr` fields with no percentile clipping, plus `flood_rain_share`, Walsh-Lawler `seasonality_index`, and Thornthwaite `aridity_index`.
- **M4 (`TileDownscale`, `BiomeCohesion`, `ClimateKinds`)**:
  - Fine-tile downscaling in native tile coordinates (no per-tile wind rotation or scalar normalization seams) supporting both `LfpmNative` (2-component LFPM with Eq. 31 long-range inflow, `epsilon = 0`) and `GeoDsHighPass` (high-passed directional exposure), followed by smooth Gaussian scale-separated rescaling (Eq. 6.1).
  - Post-physics deterministic k-centroid biome cohesion in `(T, log AI)` space with land water-budget preservation and uncompressed micro-facies flags (`ColdCoastFlag`, `PlayaFlag`, `RainAnomalyLog`).
  - `ContentCompiler` kinds: `planet.ClimateSphere` and `planet.ClimateTile`.

## Heat transport must not add or remove heat

The temperature equation moves heat with `u . grad(T)`. That form conserves heat only where the flow does not converge.

- **Wind:** only the part along the pressure contours carries heat (`ComputeHeatWind`). The part down the pressure gradient converges at the surface and returns aloft, and the diffusivity already includes its transport.
- **Ocean:** only the gyres carry heat. The Ekman drift returns at depth, and `BuildUpwellingRhs` has its exchange with the deep water, with a sum of zero.
- **Test:** `TransportConservesHeatAtEverySpin` limits the imbalance to 2 W/m2 (it is 0.7 or less). With the whole surface wind and the Ekman drift, a world with a day of 11.5 days lost about 33 W/m2 and was 18 K too cold.
- **Sea albedo:** the old value 0.24 was fitted with that loss. With 0.257, Earth has a mean of 14.1 C and tropics of 24.0 C (before: 13.6 C and 22.4 C).

Not modelled: clouds that follow the spin or the star, land albedo that follows plants and sand, and a year with another length than that of Earth.

## Key CLI Flags (`PlanetClimate`)

- `--run=dir --frame=N` or `--elev-bin=file --ocean-bin=file` or `--scene=aquaplanet|two_island`
- `--out=dir --order=6`
- `--s0=1360 --greenhouse-a=203.3 --water-scale=1.0 --obliquity=23.45 --ecc=0.0 --rot-mult=1.0`
- `--land-albedo=0.30 --star-temp=5770`
- `--tidal-lock --ice-cold --dry-d`
- `--biome-k=0..5 --biome-gamma=0.0..1.0`
- `--tile-mode=lfpm|geods --tile-center=lat,lon --tile-size-km=768 --tile-grid=256`
