# planet_climate

Host plumbing, I/O, archive, and M4 downscaling library (`no RHI, no Vulkan`) for PlanetGen, paired with the GPU Loom solver in `applications/PlanetGen/climate_gpu/` and `assets/shaders/compute/PlanetClimate/`. All global climate PDE solves (radiation, seasonal EBM, Hadley/Matsuno–Gill winds, 2-layer slab ocean, and 12-month LFPM hydrology) run exclusively on GPU via `ClimateGpuRunner`.

## Pipeline Overview

- **Host Plumbing (`ClimateConstants`, `SphereMeshFV`, `Insolation`, `ClimateArchive`, `ClimateIo`)**:
  - `ClimateConstants` layers temperature-aware air density, scale height, moist-adiabatic lapse rate, `Shields2013` Table 2 albedos, `RadiationParams`, `MatsunoGillParams`, coupled biosphere surface properties, and 7 non-dimensional diagnostics (`Rt`, `Sc`, `G`, `Lambda`, `k`, `t_wave/t_rad`, `tau_rad/P_orb`) on top of `planet::MakePlanetConstants`.
  - Nested HEALPix finite-volume mesh (`SphereMeshFV`) with exact polygon outward normals and cotangent Laplace-Beltrami operator, plus 1D per-ring insolation harmonics (`Insolation`) uploaded once to GPU.
  - `ClimateArchive` (`DDPCLM01`, memory-mapped via `foundation::io::MappedFile`) writes single-file `climate.pclm` + `climate_meta.json`.
- **GPU Global Climate (`planet_climate_gpu` + `ClimateSphere.slang`)**:
  - Runs the full M2 + M3 pipeline in one unified Loom graph (`92` entry points × 2 binding profiles `bda`/`bound`, Option A double-float precision, canonical ALU L0 HEALPix 8-neighbors, zero `shaderFloat64`).
  - **Radiation & Clouds (`ClimateRadiation.slang`)**: 24-band `KJL23` clear-sky spectral OLR with hydrostatic column elevation `(T_surf, p_s(z))` and `C1` cold floor, zenith-angle Briegleb (1986) Fresnel+Rayleigh ocean albedo anchored to `Shields2013` Table 2 at `60°` zenith, per-cell bare-rock albedo from continuum rock families (neutral `0.24` fallback), `Bhatnagar2026` Eq. 3 sea-ice albedo, coupled M2 → M3 → M2 biosphere feedback (`--biosphere=none|lichen|vascular`, star-adapted `Kiang2007` canopy albedo or `--plant-albedo`), `YCA13`/`KA19` dynamical clouds, and Fork #4 geoengineering hooks (`CO2Bar`, `CH4Bar`, `StratosphericAerosolTau`, `MarineSulfateAlbedoDelta`, `ExtraGreenhouseWPerM2`).
  - **Winds (`ClimateWinds.slang`)**: Supercritical Hadley extent with conservative ring angular-momentum flux divergence (`M_tot(±pi/2) = 0`), `--hadley-wind-scale` art dial (`1.0` physical), `KollAbbot2016` Carnot wind cap on `LockedToStar`, and collapsed 1-scalar spherical damped Matsuno–Gill stationary waves (1 shared multigrid setup across 12 months with monthly warm-start).
  - **Ocean (`ClimateOceanEbm.slang`)**: `Bhatnagar2026` 2-layer dynamical slab ocean (`T_s`, `T_d`, damped Ekman + equatorial Sverdrup + vector-clamped GM eddy flux, conservative finite-volume upwelling `W`, convective adjustment) + `Cullum2014` `Omega^(-1/3)` basin MOC scaling (`0` ocean linear solves), coupled to under-relaxed Newton–Picard harmonic EBM (`k = 0, 1, 2`).
  - **Hydrology (`ClimateMoisture.slang`)**: 12-month flux-form two-component LFPM (`W_v`, `W_c`) with Eady baroclinic storm tracks (`--storm-track`), Froude-limited orographic cliff saturation, `OS08` + `JR18` monthly radiative-energetic precipitation budget, and global scalar evaporation normalization (`int E dA = int P dA`).
  - **Fidelity Tiers**: `--fidelity=fast|standard` toggles runtime cost on the same graph (`Deep` returns `ClimateError::NotImplemented`).
- **M4 — Downscaling & Biome Cohesion (`TileDownscale`, `BiomeCohesion`, `ClimateKinds`)**:
  - Native-coordinate fine-tile downscaling (`LfpmNative` and `GeoDsHighPass`), post-physics deterministic k-centroid biome cohesion (`--biome-k`, `--biome-gamma`), and GPU-backed `ContentCompiler` kinds (`planet.ClimateSphere`, `planet.ClimateTile`).

## Key CLI Flags (`PlanetClimate`)

- **Input:** `--run=dir --frame=N` (auto-loads `"planet"` from `raw_frames.json` when `--descriptor` is omitted), `--elev-bin=file --ocean-bin=file`, or `--scene=aquaplanet|two_island`; `--descriptor=world.json`
- **Output & Grid:** `--out=dir --order=6`
- **GPU & Fidelity:** `--fidelity=fast|standard` (default `standard`), `--validation=full|none`, `--gpu-cycle=v|w`, `--gpu-profile=bda|bound` (default `bda`), `--verbose-solver`
- **Orbit, Spin & Planet:** `--s0=1360 --year-days=365.25 --obliquity=23.45 --ecc=0.0 --rot-mult=1.0 --mass-earths=1.0 --spin=free|locked-star|locked-planet --star-temp=5770`
- **Atmosphere & Geoengineering:** `--molar-mass=28.97 --co2-bar=4e-4 --ch4-bar=0 --aerosol-tau=0 --marine-sulfate-delta=0 --extra-greenhouse=0 --greenhouse-a=203.3 --land-albedo=0.24 --biosphere=none|lichen|vascular --plant-albedo=<0.04..0.50>`
- **Hydrology & Art Dials:** `--water-scale=1.0 --rain-reach=1.0 --land-recycling=0.65 --recycle-elev-km=4.5 --storm-track=1.0 --hadley-wind-scale=1.0 --biome-k=0..5 --biome-gamma=0.0..1.0`
- **Fine Tile:** `--tile-mode=lfpm|geods --tile-center=lat,lon --tile-size-km=768 --tile-grid=256`
