# planet_climate

Pure-CPU C++23 spherical climate library (`no RHI, no Vulkan`) for PlanetGen, paired with the GPU Loom runner in `applications/PlanetGen/climate_gpu/` and `assets/shaders/compute/PlanetClimate/`. The CPU library serves as both the headless test target and the exact reference oracle (`--backend=cpu`, `--verify-cpu`).

## Pipeline Overview

- **Foundation (`ClimateConstants`, `SphereMeshFV`, `Insolation`, `SphereSolver`)**:
  - `ClimateConstants` layers temperature-aware air density, scale height, moist-adiabatic lapse rate, `Shields2013` Table 2 albedos, and 7 non-dimensional diagnostics (`Rt`, `Sc`, `G`, `Lambda`, `k`, `t_wave/t_rad`, `tau_rad/P_orb`) on top of `planet::MakePlanetConstants`.
  - Nested HEALPix finite-volume mesh with exact polygon outward normals, cotangent Laplace-Beltrami operator, and AVX2 float32 Galerkin multigrid preconditioned double-precision BiCGStab solver (`ScalarLinearSystem` and `Block2LinearSystem`).
  - Exact daily-mean insolation harmonics (`S0`, `S1`, `S2`) parameterized by `YearDays`, `ObliquityDeg`, `Eccentricity`, and `SpinMode` (`Free`, `LockedToStar`, `LockedToPlanet`).
- **M2 — Energy, Winds, and Ocean (`AnalyticRadiation`, `AtmosphereWinds`, `OceanCirculation`, `SeasonalEbm`)**:
  - **Radiation and clouds (`AnalyticRadiation`)**: 24-band `KollJeevanjeeLutsko2023` clear-sky spectral OLR with a smooth `C1` cold/inversion floor, `Shields2013` Table 2 F/G/K/M broadband albedos with high-CO2 near-IR snow masking, per-cell bare-rock clear-sky albedo from continuum rock families (or neutral `0.24` crustal fallback), `Bhatnagar2026` Eq. 3 sea-ice thickness albedo, coupled M2 → M3 → M2 biosphere feedback (`--biosphere=none|lichen|vascular`, star-adapted `Kiang2007` canopy albedo or `--plant-albedo`, canopy snow-masking only where forest grows), `YangCowanAbbot2013`/`KomacekAbbot2019` dynamical clouds, and geoengineering hooks (`CO2Bar`, `CH4Bar`, `StratosphericAerosolTau`, `MarineSulfateAlbedoDelta`, `ExtraGreenhouseWPerM2`).
  - **Winds (`AtmosphereWinds`)**: Supercritical Hadley extent (`HeldHou1980` / `Held2000` / `HillBordoniMitchell2019`) with single conservative ring angular-momentum flux divergence (`M_tot(±pi/2) = 0`, exact zero global torque), `KollAbbot2016` Carnot wind cap on `LockedToStar`, and collapsed 1-scalar spherical damped Matsuno–Gill stationary waves reusing `SphereSolver` (one shared multigrid setup across 12 months).
  - **Ocean (`OceanCirculation`)**: `Bhatnagar2026` 2-layer dynamical slab ocean (`T_s`, `T_d`, damped Ekman + equatorial Sverdrup + vector-clamped GM eddy flux, conservative finite-volume upwelling `W`, convective adjustment) plus `Cullum2014` `Omega^(-1/3)` basin MOC scaling. Requires zero ocean linear solves.
  - **Seasonal EBM (`SeasonalEbm`)**: Under-relaxed Newton–Picard harmonic EBM (`k = 0, 1, 2`) with moist diffusivity scaling and `ConservationLedger` diagnostics (`NetTorque`, `HeatImbalanceWM2`, `WaterBalanceRelErr`).
- **M3 — Energy-Limited Hydrology (`MoistureLfpm`)**:
  - 12-month flux-form two-component LFPM (`W_v`, `W_c`) on HEALPix with monthly Eady baroclinic storm tracks (`--storm-track`), `OGormanSchneider2008` + `JeevanjeeRomps2018` monthly radiative-energetic precipitation budget `P_budget,m`, and global scalar evaporation normalization (`int E dA = int P dA = P_budget,m`).
  - Exports physical `m/yr` fields, `cloud_frac_mean`, `olr_mean_w_m2`, `deep_temp_c`, `ocean_heat_flux_w_m2`, `flood_rain_share`, Walsh–Lawler `seasonality_index`, and Thornthwaite `aridity_index`.
- **M4 — Downscaling & Biome Cohesion (`TileDownscale`, `BiomeCohesion`, `ClimateKinds`)**:
  - Native-coordinate fine-tile downscaling (`LfpmNative` and `GeoDsHighPass`), post-physics deterministic k-centroid biome cohesion (`--biome-k`, `--biome-gamma`), and `ContentCompiler` kinds (`planet.ClimateSphere`, `planet.ClimateTile`).
- **GPU Execution & Fidelity Tiers (`planet_climate_gpu`)**:
  - Runs the full M2 + M3 pipeline in one unified Loom graph (`ClimateSphere.slang`, 81 entrypoints, Option A double-float precision, canonical ALU L0 HEALPix 8-neighbors, zero `shaderFloat64`).
  - `--fidelity=fast|standard` toggles runtime cost on the same graph (`Fast` runs `k = 0, 1`, 3 Picard passes, and 1 annual wind/ocean/LFPM pass broadcast to 12 months; `Standard` runs full 12-month physics; `Deep` returns `ClimateError::NotImplemented`).

## Heat transport must not add or remove heat

The temperature equation moves heat with `u . grad(T)`, which conserves heat only where the advecting flow is divergence-free:

- **Wind:** `ComputeHeatWind` keeps the divergence-free zonal-mean wind verbatim and projects only the non-zonal anomaly onto geostrophic flow.
- **Ocean:** `Bhatnagar2026` 2-layer flux divergence `F_o` uses conservative finite-volume face fluxes with zero flux across coastal edges, so global mean `F_o` is zero to floating-point rounding.
- **Verification:** `ConservationLedger::HeatImbalanceWM2` and `NetTorque` are logged on every run and checked across spins and obliquities in `planet_climate_tests` (`V1`–`V9`).

## Key CLI Flags (`PlanetClimate`)

- **Input:** `--run=dir --frame=N` (auto-loads `"planet"` from `raw_frames.json` when `--descriptor` is omitted), `--elev-bin=file --ocean-bin=file`, or `--scene=aquaplanet|two_island`; `--descriptor=world.json`
- **Output & Grid:** `--out=dir --order=6`
- **Backend & Fidelity:** `--backend=gpu|cpu` (default `gpu`), `--fidelity=fast|standard` (default `standard`), `--validation=full|none`, `--gpu-cycle=v|w`, `--verify-cpu`, `--verbose-solver`
- **Orbit, Spin & Planet:** `--s0=1360 --year-days=365.25 --obliquity=23.45 --ecc=0.0 --rot-mult=1.0 --mass-earths=1.0 --spin=free|locked-star|locked-planet --star-temp=5770`
- **Atmosphere & Geoengineering:** `--molar-mass=28.97 --co2-bar=4e-4 --ch4-bar=0 --aerosol-tau=0 --marine-sulfate-delta=0 --extra-greenhouse=0 --greenhouse-a=203.3 --land-albedo=0.24 --biosphere=none|lichen|vascular --plant-albedo=<0.04..0.50>`
- **Hydrology & Art Dials:** `--water-scale=1.0 --rain-reach=1.0 --land-recycling=0.65 --recycle-elev-km=4.5 --storm-track=1.0 --biome-k=0..5 --biome-gamma=0.0..1.0`
- **Fine Tile:** `--tile-mode=lfpm|geods --tile-center=lat,lon --tile-size-km=768 --tile-grid=256`
